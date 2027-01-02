#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <pty.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/pidfd.h>
#include <sys/wait.h>
#include <unistd.h>

#include "screen.h"
#include "paste.h"
#include "win.h"
#include "say.h"
#include "monotonic.h"
#include "wayland.h"
#include "proc.h"
#include "keys.h"
#include "keyboard.h"
#include "cluster.h"

static struct terminal term;
static int master = -1, child_fd = -1;
static pid_t child;
static char **command;
static int status;
static int cw, ch, pad, pixels;
static int font_size = font_pixels;
static bool repaint[2];
static struct {
	bool active;
	char query[query_limit + 1];
	int offset;
	uint64_t pushed;
} search;
static bool selecting;
static struct rows { int first, end; } dirty[2];

/* Never wait behind a program that has stopped reading. The queue is
 * released when empty, and a paste must fit whole, brackets included. */
static char *queue;
static size_t start, used, capacity;
enum { queue_limit = 17 * 1024 * 1024 };

static bool reserve(size_t extra) {
	if (extra > queue_limit - used) {
		return false;
	}
	if (start + used + extra <= capacity) {
		return true;
	}
	if (start) {
		memmove(queue, queue + start, used);
		start = 0;
	}
	if (used + extra > capacity) {
		size_t size = capacity ? capacity : 256;
		while (size < used + extra) {
			size *= 2;
		}
		if (size > queue_limit) {
			size = queue_limit;
		}
		char *more = realloc(queue, size);
		if (!more) {
			return false;
		}
		queue = more;
		capacity = size;
	}
	return true;
}

static void send_bytes(const char *bytes, size_t n, void *data) {
	if (!n) {
		return;
	}
	if (!used) {
		ssize_t sent = write(master, bytes, n);
		if (sent > 0) {
			bytes += sent;
			n -= sent;
		}
	}
	if (n && reserve(n)) {
		memcpy(queue + start + used, bytes, n);
		used += n;
		win_writable(master, true);
	}
}

static void ready(void) {
	if (used) {
		ssize_t n = write(master, queue + start, used);
		if (n > 0) {
			used -= n;
			start += n;
		}
		if (!used) {
			free(queue);
			queue = NULL;
			start = capacity = 0;
			win_writable(master, false);
		}
	}
	/* Give Wayland a turn even when a writer can fill the pty forever. */
	char buf[16384];
	for (int i = 0; i < 16; i++) {
		ssize_t n = read(master, buf, sizeof(buf));
		if (n > 0) {
			term_feed(&term, buf, n);
		} else {
			if (!n || (errno != EINTR && errno != EAGAIN)) {
				win_watch(master, NULL);
				if (child_fd < 0) {
					win_quit();
				}
			}
			break;
		}
	}
}

static void exited(void) {
	int code;
	if (waitpid(child, &code, WNOHANG) == child) {
		status = WIFEXITED(code) ? WEXITSTATUS(code) : 128 + WTERMSIG(code);
		child = 0;
		win_quit();
	}
}

static void synchronize(bool on) {
	win_hold(on);
	win_timer(on ? 1000 : 0);
	say("sync %s", on ? "on" : "off");
}

static void sync_timeout(void) {
	term.sync = false;
	synchronize(false);
}

static void launch(struct winsize *size) {
	child = forkpty(&master, NULL, NULL, size);
	if (!child) {
		signal(SIGPIPE, SIG_DFL);
		setenv("TERM", "xterm-256color", 1);
		setenv("COLORTERM", "truecolor", 1);
		if (command[0]) {
			execvp(command[0], command);
			perror(command[0]);
		} else {
			const char *shell = getenv("SHELL");
			if (!shell || !*shell) {
				struct passwd *pw = getpwuid(getuid());
				shell = pw && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
			}
			const char *base = strrchr(shell, '/');
			base = base ? base + 1 : shell;
			if (!strcmp(base, "fish")) {
				execlp(shell, shell, "-C", "function __tw_mark --on-event fish_prompt; "
					"printf '\\033]133;A\\007'; end", (char *)NULL);
			} else {
				if (!strcmp(base, "bash")) {
					setenv("PROMPT_COMMAND", "printf '\\033]133;A\\007'", 0);
				}
				execlp(shell, shell, (char *)NULL);
			}
			perror(shell);
		}
		_exit(127);
	}
	if (child < 0 || fcntl(master, F_SETFL, O_NONBLOCK) < 0) {
		perror("tw-term: pty");
		status = 1;
		win_quit();
		return;
	}
	child_fd = pidfd_open(child, 0);
	if (child_fd >= 0) {
		win_watch(child_fd, exited);
	}
	win_watch(master, ready);
	vterm_output_set_callback(term.vt, send_bytes, NULL);
}

static void damage(int first, int end) {
	if (first >= term.rows || end <= 0) {
		return;
	}
	for (int i = 0; i < 2; i++) {
		if (!dirty[i].end || first < dirty[i].first) {
			dirty[i].first = first;
		}
		if (dirty[i].end < end) {
			dirty[i].end = end;
		}
	}
	win_redraw();
}

static uint32_t colour(VTermColor c) {
	if (VTERM_COLOR_IS_DEFAULT_FG(&c)) {
		return foreground;
	}
	if (VTERM_COLOR_IS_DEFAULT_BG(&c)) {
		return background;
	}
	vterm_screen_convert_color_to_rgb(term.screen, &c);
	return c.rgb.red << 16 | c.rgb.green << 8 | c.rgb.blue;
}

static void draw_row(struct picture *p, int row) {
	static int fonts[4];
	int y = pad + row * ch;
	/* Clip fallback faces to this row, including on a partial repaint. */
	struct picture strip = *p;
	strip.pixels += (size_t)y * p->width;
	strip.height = ch;
	int baseline = font_ascent();
	/* A uniform row needs only one fill, then the visible glyphs.
	 * Cursor and selection overlays take the ordinary cell path. */
	if (term.anchor < 0 && !term.offset && (!term.visible || term.cursor.row != row)) {
		int len;
		VTermColor fg, bg;
		const char *text = vterm_screen_ascii(term.screen, row, &len, &fg, &bg);
		if (text) {
			uint32_t ink = colour(fg), paper = colour(bg);
			if (paper == background) {
				picture_fill(&strip, 0, 0, p->width, ch, paper);
			} else {
				int right = pad + term.cols * cw;
				picture_fill(&strip, 0, 0, pad, ch, background);
				picture_fill(&strip, pad, 0, right - pad, ch, paper);
				picture_fill(&strip, right, 0, p->width - right, ch, background);
			}
			for (int col = 0; col < len; col++) {
				if (text[col] != ' ') {
					glyph_draw(&strip, text[col], pad + col * cw, baseline, ink);
				}
			}
			return;
		}
	}
	picture_fill(&strip, 0, 0, p->width, ch, background);
	for (int col = 0; col < term.cols; col++) {
		VTermScreenCell cell = term_cell(&term, row, col);
		if (cell.chars[0] == UINT32_MAX) {
			continue;
		}
		int x = pad + col * cw, w = cw * cell.width;
		int i = term_top(&term) + row * term.cols + col;
		bool selected = term.anchor >= 0 &&
			((term.anchor < i + cell.width && i <= term.tip) ||
			 (term.tip < i + cell.width && i <= term.anchor));
		bool cursor = !search.active && !term.offset && term.visible && term.cursor.row == row && term.cursor.col == col;
		uint32_t fg = colour(cell.fg), bg = colour(cell.bg);
		if (cell.attrs.reverse) {
			uint32_t swap = fg;
			fg = bg;
			bg = swap;
		}
		if (selected || (cursor && term.shape == VTERM_PROP_CURSORSHAPE_BLOCK)) {
			bg = selected ? (search.active ? 0xe6c477 : 0x91b8e7) : foreground;
			fg = background;
		}
		if (bg != background) {
			picture_fill(&strip, x, 0, w, ch, bg);
		}
		if (!cell.attrs.conceal && cell.chars[0] && cell.chars[0] != ' ' &&
				!cluster_draw(&strip, x, w, baseline, pixels, &cell, fg)) {
			int style = cell.attrs.bold + 2 * cell.attrs.italic;
			if (style && !fonts[style]) {
				fonts[style] = font_add(style == 1 ? TERM_FONT ":bold" :
					style == 2 ? TERM_FONT ":italic" : TERM_FONT ":bold:italic");
			}
			font_use(fonts[style]);
			font_size_set(pixels);
			if (!cell.chars[1]) {
				glyph_draw(&strip, cell.chars[0], x, baseline, fg);
			} else {
				char text[4 * VTERM_MAX_CHARS_PER_CELL];
				size_t n = term_text(cell, text);
				text_draw(&strip, x, baseline, text, n, false, fg);
			}
		}
		if (cell.attrs.underline || (cursor && term.shape == VTERM_PROP_CURSORSHAPE_UNDERLINE)) {
			picture_fill(&strip, x, ch - 2, w, 1, fg);
		}
		if (cell.attrs.strike) {
			picture_fill(&strip, x, ch / 2, w, 1, fg);
		}
		if (cursor && term.shape == VTERM_PROP_CURSORSHAPE_BAR_LEFT) {
			picture_fill(&strip, x, 0, 2, ch, fg);
		}
	}
	font_use(0);
}

/* Keep the search prompt off the row containing the hit. It is drawn
 * over the grid, so opening it never resizes the running program. */
static void prompt(struct picture *p, int row) {
	bool missed = *search.query && term.anchor < 0;
	const char *label = missed ? "No match  " : "Find  ";
	int width = p->width - 2 * pad;
	if (width > 44 * cw) {
		width = 44 * cw;
	}
	int x = p->width - pad - width, y = pad + row * ch;
	picture_fill(p, x, y, width, ch, missed ? 0x713845 : 0x33475f);
	int pen = text_draw(p, x + cw, y + font_ascent(), label, strlen(label), false, 0xffffff);
	const char *visible = search.query;
	size_t n = strlen(visible);
	int room = (x + width - pen - cw) * 64;
	for (size_t i = n; i; ) {
		i = utf8_previous(search.query, i);
		const char *at = search.query + i;
		room -= text_advance(text_character(&at));
		if (room < 0) {
			visible = at;
			break;
		}
	}
	pen = text_draw(p, pen, y + font_ascent(), visible, strlen(visible), false, 0xffffff);
	picture_fill(p, pen + 1, y + 2, 2, ch - 4, 0xe6c477);
}

static void draw(struct picture *p, int slot, bool fresh, int *top, int *bottom) {
	font_use(0);
	int scaled_size = win_px(font_size);
	if (scaled_size != pixels) {
		say("font size %d", font_size);
		repaint[0] = repaint[1] = true;
		pixels = scaled_size;
	}
	font_size_set(pixels);
	pad = win_px(padding);
	cw = font_cell_width();
	ch = font_line_height();
	if (cw < 1 || ch < 1) {
		fprintf(stderr, "tw-term: no usable monospace font\n");
		status = 1;
		win_quit();
		return;
	}
	if (p->height < ch + 2 * pad || p->width < 2 * cw + 2 * pad) {
		picture_fill(p, 0, 0, p->width, p->height, background);
		return;
	}
	int cols = (p->width - 2 * pad) / cw, rows = (p->height - 2 * pad) / ch;
	if (rows != term.rows || cols != term.cols) {
		struct winsize size = {.ws_row = rows, .ws_col = cols,
			.ws_xpixel = cols * cw, .ws_ypixel = rows * ch};
		selecting = false;
		if (!term.vt) {
			font_defer_fallback(TERM_FONT);
			term_open(&term, rows, cols);
			term.damage = damage;
			term.title_changed = win_title;
			term.write = send_bytes;
			term.synchronize = synchronize;
			term.bell = term_bell;
			launch(&size);
		} else {
			/* Both buffers need a full repaint at the new grid size. */
			term.damage = NULL;
			term_resize(&term, rows, cols);
			if (search.active) {
				search.offset = 0;
				search.pushed = term.pushed;
				term_find(&term, search.query, true, false);
			}
			term.damage = damage;
			memset(dirty, 0, sizeof(dirty));
			ioctl(master, TIOCSWINSZ, &size);
		}
		say("grid %dx%d", cols, rows);
		fresh = true;
	}
	/* Damage belongs to each buffer until that buffer is drawn again. */
	struct rows range = {0, rows};
	if (slot >= 2 || fresh || repaint[slot] || !dirty[slot].end) {
		/* Each row fills its whole strip including both side margins. */
		picture_fill(p, 0, 0, p->width, pad, background);
		int below = pad + rows * ch;
		picture_fill(p, 0, below, p->width, p->height - below, background);
	} else {
		range = dirty[slot];
		if (range.end > rows) {
			range.end = rows;
		}
		*top = pad + range.first * ch;
		*bottom = pad + range.end * ch;
	}
	if (slot < 2) {
		dirty[slot] = (struct rows){0};
		repaint[slot] = false;
	}
	for (int row = range.first; row < range.end; row++) {
		/* An identical neighbour is already rasterized, including its background.
		 * Only the live grid has contiguous rows and no history lookup. */
		if (row > range.first && !term.offset && term.anchor < 0 &&
				(!term.visible || (term.cursor.row != row && term.cursor.row != row - 1)) &&
				vterm_screen_same_rows(term.screen, row - 1, row)) {
			size_t stride = (size_t)p->width * ch;
			uint32_t *dst = p->pixels + (size_t)(pad + row * ch) * p->width;
			memcpy(dst, dst - stride, stride * sizeof(*dst));
		} else {
			draw_row(p, row);
		}
	}
	if (search.active) {
		int first = term_top(&term) + (rows - 1) * cols;
		int row = term.anchor >= 0 && term.tip >= first ? 0 : rows - 1;
		if (row >= range.first && row < range.end) {
			prompt(p, row);
		}
	}
	say("rows %d %d", range.first, range.end);
}

static VTermModifier modifiers(unsigned mods) {
	return (mods & KEYS_SHIFT ? VTERM_MOD_SHIFT : 0) |
		(mods & KEYS_CTRL ? VTERM_MOD_CTRL : 0) | (mods & KEYS_ALT ? VTERM_MOD_ALT : 0);
}

static VTermKey special(xkb_keysym_t sym) {
	switch (sym) {
	case XKB_KEY_Return: case XKB_KEY_KP_Enter: return VTERM_KEY_ENTER;
	case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab: return VTERM_KEY_TAB;
	case XKB_KEY_BackSpace: return VTERM_KEY_BACKSPACE;
	case XKB_KEY_Escape: return VTERM_KEY_ESCAPE;
	case XKB_KEY_Up: return VTERM_KEY_UP;
	case XKB_KEY_Down: return VTERM_KEY_DOWN;
	case XKB_KEY_Left: return VTERM_KEY_LEFT;
	case XKB_KEY_Right: return VTERM_KEY_RIGHT;
	case XKB_KEY_Insert: return VTERM_KEY_INS;
	case XKB_KEY_Delete: return VTERM_KEY_DEL;
	case XKB_KEY_Home: return VTERM_KEY_HOME;
	case XKB_KEY_End: return VTERM_KEY_END;
	case XKB_KEY_Page_Up: return VTERM_KEY_PAGEUP;
	case XKB_KEY_Page_Down: return VTERM_KEY_PAGEDOWN;
	default:
		return sym >= XKB_KEY_F1 && sym <= XKB_KEY_F12 ?
			VTERM_KEY_FUNCTION(sym - XKB_KEY_F1 + 1) : VTERM_KEY_NONE;
	}
}

static void deselect(void) {
	if (term.anchor >= 0) {
		term.anchor = -1;
		selecting = false;
		damage(0, term.rows);
	}
}

static void find_end(bool restore) {
	search.active = false;
	term.anchor = -1;
	if (restore) {
		uint64_t offset = search.offset;
		if (offset) {
			offset += term.pushed - search.pushed;
		}
		term_scroll(&term, (offset > history_lines ? history_lines : (int)offset) - term.offset);
	}
	damage(0, term.rows);
}

static void find_key(xkb_keysym_t sym, const char *text, unsigned mods) {
	size_t n = strlen(search.query);
	bool older = true, again = false;
	if (sym == XKB_KEY_Escape || (mods == KEYS_CTRL && sym == XKB_KEY_g)) {
		find_end(true);
		return;
	} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter ||
			sym == XKB_KEY_Up || sym == XKB_KEY_Down ||
			(mods == KEYS_CTRL && (sym == XKB_KEY_r || sym == XKB_KEY_s))) {
		again = true;
		older = !(mods & KEYS_SHIFT) && sym != XKB_KEY_Down && sym != XKB_KEY_s;
	} else if (sym == XKB_KEY_BackSpace) {
		search.query[utf8_previous(search.query, n)] = 0;
	} else if (mods == KEYS_CTRL && sym == XKB_KEY_u) {
		search.query[0] = 0;
	} else if (mods == (KEYS_CTRL | KEYS_SHIFT) && sym == XKB_KEY_v) {
		size_t length;
		char *paste = win_text_get(&length);
		if (!paste) {
			return;
		}
		length = term_clean(paste, length);
		paste[length] = 0;
		paste[strcspn(paste, "\r\t")] = 0;
		utf8_copy(search.query + n, sizeof(search.query) - n, paste);
		free(paste);
	} else if (*text && !(mods & (KEYS_CTRL | KEYS_ALT))) {
		utf8_copy(search.query + n, sizeof(search.query) - n, text);
	} else {
		return;
	}
	bool hit = term_find(&term, search.query, older, again);
	say("find %s offset %d", hit ? "hit" : "miss", term.offset);
	damage(0, term.rows);
}

static void paste_text(bool primary) {
	size_t n;
	char *paste = primary ? primary_get(&n) : win_text_get(&n);
	if (!paste) {
		return;
	}
	n = term_clean(paste, n);
	if (n && reserve(n + 16)) {
		vterm_keyboard_start_paste(term.vt);
		send_bytes(paste, n, NULL);
		vterm_keyboard_end_paste(term.vt);
		if (!used) {
			free(queue);
			queue = NULL;
			capacity = 0;
		}
	}
	free(paste);
}

static void released(uint32_t code, unsigned mods) {
	term_release(&term, code, mods);
}

static void key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (!term.vt) {
		return;
	}
	if (mods == (KEYS_CTRL | KEYS_SHIFT) && sym == XKB_KEY_c) {
		if (term.anchor >= 0) {
			char *copy = term_copy(&term);
			if (copy) {
				win_text_set(copy);
				free(copy);
			}
		}
		return;
	}
	if (search.active) {
		find_key(sym, text, mods);
		return;
	}
	if (mods == (KEYS_CTRL | KEYS_SHIFT) && (sym == XKB_KEY_f || sym == XKB_KEY_r)) {
		search.active = true;
		search.offset = term.offset;
		search.pushed = term.pushed;
		search.query[0] = 0;
		term.anchor = -1;
		selecting = false;
		damage(0, term.rows);
		return;
	}
	if (mods == (KEYS_CTRL | KEYS_SHIFT) && sym == XKB_KEY_n) {
		if (!keys_repeated()) {
			char directory[64];
			snprintf(directory, sizeof(directory), "/proc/%ld/cwd", (long)child);
			const char *const args[] = {"/proc/self/exe", NULL};
			proc_spawn(args, &(struct proc_start){.directory = directory});
		}
		return;
	}
	if (mods == (KEYS_CTRL | KEYS_SHIFT) && (sym == XKB_KEY_z || sym == XKB_KEY_x ||
			sym == XKB_KEY_Up || sym == XKB_KEY_Down)) {
		deselect();
		term_prompt(&term, sym == XKB_KEY_z || sym == XKB_KEY_Up);
		say("prompt offset %d", term.offset);
		return;
	}
	if ((mods & ~KEYS_SHIFT) == KEYS_CTRL) {
		int size = font_size;
		switch (sym) {
		case XKB_KEY_plus: case XKB_KEY_equal: case XKB_KEY_KP_Add: size++; break;
		case XKB_KEY_minus: case XKB_KEY_KP_Subtract: size--; break;
		case XKB_KEY_0: case XKB_KEY_KP_0: size = font_pixels; break;
		default: size = -1; break;
		}
		if (size >= 0) {
			if (size != font_size && size >= 7 && size <= 48) {
				font_size = size;
				win_redraw();
			}
			return;
		}
	}
	if (mods == KEYS_SHIFT && (sym == XKB_KEY_Page_Up || sym == XKB_KEY_Page_Down)) {
		deselect();
		term_scroll(&term, sym == XKB_KEY_Page_Up ? term.rows : -term.rows);
		return;
	}
	bool primary = mods == KEYS_SHIFT && sym == XKB_KEY_Insert;
	if (primary || (mods == (KEYS_CTRL | KEYS_SHIFT) && sym == XKB_KEY_v)) {
		deselect();
		term_scroll(&term, -term.offset);
		paste_text(primary);
		return;
	}
	if (term_key(&term, sym, text, mods)) {
		deselect();
		term_scroll(&term, -term.offset);
		return;
	}
	VTermKey k = special(sym);
	uint32_t code = xkb_keysym_to_utf32(sym);
	if (!k && !*text && !code) {
		return;
	}
	deselect();
	term_scroll(&term, -term.offset);
	if (k) {
		vterm_keyboard_key(term.vt, k, modifiers(mods));
	} else if (mods & KEYS_CTRL) {
		if ((code >= 'a' && code <= 'z') || (code >= '@' && code <= '_') || code == ' ') {
			char control[] = {27, code & 31};
			send_bytes(control + !(mods & KEYS_ALT), mods & KEYS_ALT ? 2 : 1, NULL);
		} else if (code) {
			vterm_keyboard_unichar(term.vt, code, modifiers(mods));
		}
	} else {
		if (mods & KEYS_ALT) {
			send_bytes("\033", 1, NULL);
		}
		send_bytes(text, strlen(text), NULL);
	}
}

static int position(int x, int y) {
	int col = (win_px(x) - pad) / cw, row = (win_px(y) - pad) / ch;
	col = col < 0 ? 0 : col >= term.cols ? term.cols - 1 : col;
	row = row < 0 ? 0 : row >= term.rows ? term.rows - 1 : row;
	return row * term.cols + col;
}

static void motion(int x, int y, unsigned mods) {
	if (!term.vt || search.active || (x == -1 && y == -1)) {
		return;
	}
	int i = position(x, y);
	if (selecting && term.anchor >= 0 && term.tip != term_top(&term) + i) {
		int old = (term.tip - term_top(&term)) / term.cols;
		term.tip = term_top(&term) + i;
		int row = i / term.cols;
		if (old < 0 || old >= term.rows) {
			old = row;
		}
		damage(old < row ? old : row, (old > row ? old : row) + 1);
	} else if (!selecting && term.mouse && !(mods & KEYS_SHIFT)) {
		vterm_mouse_move(term.vt, i / term.cols, i % term.cols, modifiers(mods));
	}
}

static void left(void) {
	selecting = false;
}

static void button(int x, int y, uint32_t which, bool down, unsigned mods) {
	if (!term.vt) {
		return;
	}
	if (search.active) {
		if (down) {
			find_end(false);
		}
		return;
	}
	if (which == BTN_LEFT && (mods & KEYS_CTRL) && !selecting) {
		if (down) {
			char *url = term_url(&term, term_top(&term) + position(x, y));
			if (url) {
				const char *const args[] = {"xdg-open", url, NULL};
				proc_spawn(args, NULL);
				free(url);
			}
		}
		return;
	}
	if (term.mouse && !selecting && !(mods & KEYS_SHIFT)) {
		motion(x, y, mods);
		int b = which == BTN_LEFT ? 1 : which == BTN_MIDDLE ? 2 : which == BTN_RIGHT ? 3 : 0;
		if (b) {
			vterm_mouse_button(term.vt, b, down, modifiers(mods));
		}
	} else if (which == BTN_MIDDLE && down) {
		deselect();
		term_scroll(&term, -term.offset);
		paste_text(true);
	} else if (which == BTN_LEFT) {
		static long long previous;
		static int last, clicks;
		if (down) {
			long long now = now_ms();
			int i = term_top(&term) + position(x, y);
			clicks = i == last && now - previous <= 400 ? clicks % 3 + 1 : 1;
			last = i;
			previous = now;
			term_select(&term, i, clicks);
			damage(0, term.rows);
		} else if (selecting && clicks == 1 && term.anchor == term.tip) {
			/* Clicking to focus must not pin a running log in history. */
			deselect();
		} else if (selecting) {
			primary_set(term_copy(&term));
		}
		selecting = down;
	}
}

static void scroll(int x, int y, int delta, bool wheel, unsigned mods) {
	static long pixels_left;
	if (!term.vt) {
		return;
	}
	if (!wheel) {
		pixels_left += delta;
		delta = pixels_left / font_size;
		pixels_left %= font_size;
	}
	if (!delta) {
		return;
	}
	if (search.active) {
		find_key(delta < 0 ? XKB_KEY_Up : XKB_KEY_Down, "", 0);
		return;
	}
	deselect();
	if (term.mouse && !(mods & KEYS_SHIFT)) {
		motion(x, y, mods);
		for (int i = 0; i < 64 && (i < delta || -i > delta); i++) {
			vterm_mouse_button(term.vt, delta < 0 ? 4 : 5, true, modifiers(mods));
		}
	} else {
		int lines = delta < -history_lines ? -history_lines : delta > history_lines ? history_lines : delta;
		term_scroll(&term, -lines * (wheel ? 3 : 1));
	}
}

int main(int argc, char **argv) {
	struct win_app app = {
		.app_id = "tw-term", .title = "tw-term", .font = TERM_FONT,
		.width = 840, .height = 540, .draw_frame = draw, .key = key,
		.motion = motion, .left = left, .button = button, .scroll = scroll,
		.global = term_global, .timer = sync_timeout,
		.released = released, .keyboard_left = term_keys_clear,
	};
	int i = 1;
	for (; i < argc; i++) {
		if (!strcmp(argv[i], "-d")) {
			verbose = true;
		} else if (!strcmp(argv[i], "-a") && i + 1 < argc) {
			app.app_id = argv[++i];
		} else if (!strcmp(argv[i], "--working-directory") && i + 1 < argc) {
			if (chdir(argv[++i]) < 0) {
				perror(argv[i]);
				return 1;
			}
		} else if ((!strcmp(argv[i], "-e") || !strcmp(argv[i], "--")) && i + 1 < argc) {
			i++;
			break;
		} else {
			fprintf(stderr, "usage: tw-term [-d] [-a app-id] [--working-directory dir] [-e command ...]\n");
			return 2;
		}
	}
	command = argv + i;
	if (!win_connect(&app)) {
		win_disconnect();
		return 1;
	}
	term_devices();
	win_open();
	win_cursor(SEAT_CURSOR_TEXT);
	win_run();
	if (master >= 0) {
		close(master);
	}
	if (child_fd >= 0) {
		close(child_fd);
	}
	if (child > 0) {
		exited();
	}
	if (term.vt) {
		term_close(&term);
	}
	free(queue);
	term_devices_close();
	cluster_close();
	win_disconnect();
	return status;
}

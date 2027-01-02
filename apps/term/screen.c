#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "screen.h"
#include "utf8.h"

struct line {
	int cols;
	bool wraps, plain, prompt;
	unsigned char data[];
};

static void changed(struct terminal *t, int first, int end) {
	if (t->damage) {
		t->damage(first, end);
	}
}

static int damage(VTermRect rect, void *data) {
	struct terminal *t = data;
	changed(t, rect.start_row + t->offset, rect.end_row + t->offset);
	return 1;
}

static int cursor(VTermPos pos, VTermPos old, int visible, void *data) {
	struct terminal *t = data;
	t->cursor = pos;
	t->visible = visible;
	if (visible && !t->offset) {
		changed(t, old.row, old.row + 1);
		if (old.row != pos.row) {
			changed(t, pos.row, pos.row + 1);
		}
	}
	return 1;
}

static int property(VTermProp prop, VTermValue *value, void *data) {
	struct terminal *t = data;
	switch (prop) {
	case VTERM_PROP_ALTSCREEN:
		t->anchor = -1;
		t->alternate = value->boolean;
		t->offset = 0;
		changed(t, 0, t->rows);
		break;
	case VTERM_PROP_CURSORVISIBLE:
		t->visible = value->boolean;
		changed(t, t->cursor.row, t->cursor.row + 1);
		break;
	case VTERM_PROP_CURSORSHAPE:
		t->shape = value->number;
		changed(t, t->cursor.row, t->cursor.row + 1);
		break;
	case VTERM_PROP_MOUSE:
		t->mouse = value->number;
		break;
	case VTERM_PROP_TITLE: {
		VTermStringFragment s = value->string;
		if (s.initial) {
			t->used = 0;
			t->title_dirty = !t->title_sent;
		}
		size_t room = sizeof(t->title) - 1 - t->used;
		size_t n = s.len < room ? s.len : room;
		if (n) {
			t->title_dirty |= memcmp(t->title + t->used, s.str, n) != 0;
			memcpy(t->title + t->used, s.str, n);
			t->used += n;
		}
		if (s.final && t->title_changed && (t->title_dirty || t->title[t->used])) {
			t->title_sent = true;
			t->title[t->used] = 0;
			t->title_changed(t->title);
		}
		break;
	}
	default:
		return 0;
	}
	return 1;
}

/* Most shell output needs just one byte per cell. Preserve every cell
 * on rows with colour, attributes, wide or combining characters. */
static bool plain_row(const VTermScreenCell *cells, int cols) {
	for (int i = 0; i < cols; i++) {
		const VTermScreenCell *c = cells + i;
		VTermScreenCellAttrs a = c->attrs;
		if (c->chars[0] > 127 || (c->chars[0] && c->chars[1]) || c->width != 1 ||
				!VTERM_COLOR_IS_DEFAULT_FG(&c->fg) || !VTERM_COLOR_IS_DEFAULT_BG(&c->bg) ||
				a.bold || a.underline || a.italic || a.blink || a.reverse || a.conceal ||
				a.strike || a.font || a.dwl || a.dhl || a.small || a.baseline) {
			return false;
		}
	}
	return true;
}

static size_t line_size(int cols, bool plain) {
	return sizeof(struct line) + cols * (plain ? 1 : sizeof(VTermScreenCell));
}

static void discard(struct terminal *t, int index) {
	struct line *line = t->lines[index];
	t->bytes -= line_size(line->cols, line->plain);
	free(line);
	t->count--;
}

static int clear(void *data) {
	struct terminal *t = data;
	t->anchor = -1;
	while (t->count) {
		discard(t, (t->head + t->count - 1) % history_lines);
	}
	term_scroll(t, -t->offset);
	return 1;
}

static struct line *pack(int cols, const VTermScreenCell *cells, bool wraps, bool prompt) {
	while (cols && !cells[cols - 1].chars[0] && VTERM_COLOR_IS_DEFAULT_BG(&cells[cols - 1].bg)
			&& !cells[cols - 1].attrs.reverse && !cells[cols - 1].attrs.underline) {
		cols--;
	}
	bool plain = plain_row(cells, cols);
	size_t size = line_size(cols, plain);
	struct line *line = malloc(size);
	if (!line) {
		return NULL;
	}
	*line = (struct line){cols, wraps, plain, prompt};
	if (plain) {
		for (int i = 0; i < cols; i++) {
			line->data[i] = cells[i].chars[0];
		}
	} else {
		memcpy(line->data, cells, size - sizeof(*line));
	}
	return line;
}

static void append(struct terminal *t, struct line *line) {
	if (!line) {
		return;
	}
	size_t size = line_size(line->cols, line->plain);
	if (size > history_bytes) {
		free(line);
		return;
	}
	while (t->count == history_lines || t->bytes + size > history_bytes) {
		discard(t, t->head);
		t->head = (t->head + 1) % history_lines;
		if (t->anchor >= 0) {
			t->anchor -= t->cols;
			t->tip -= t->cols;
			if (t->anchor < 0 || t->tip < 0) {
				t->anchor = -1;
			}
		}
	}
	t->lines[(t->head + t->count++) % history_lines] = line;
	t->bytes += size;
}

static void save_line(int cols, const VTermScreenCell *cells, const unsigned char *ascii,
		int wraps, int prompt, void *data) {
	struct terminal *t = data;
	struct line *line;
	if (ascii) {
		line = malloc(line_size(cols, true));
		if (line) {
			*line = (struct line){cols, wraps, true, prompt};
			memcpy(line->data, ascii, cols);
		}
	} else {
		line = pack(cols, cells, wraps, prompt);
	}
	t->pushed++;
	append(t, line);
	if (t->offset || t->anchor >= 0) {
		if (t->offset < t->count) {
			t->offset++;
		} else {
			t->offset = t->count;
			changed(t, 0, t->rows);
		}
	}
}

static VTermScreenCell blank(struct terminal *t) {
	VTermScreenCell cell = {.width = 1};
	vterm_state_get_default_colors(vterm_obtain_state(t->vt), &cell.fg, &cell.bg);
	return cell;
}

static VTermScreenCell stored(struct line *line, int col, VTermScreenCell space) {
	if (col < line->cols) {
		if (line->plain) {
			space.chars[0] = line->data[col];
		} else {
			memcpy(&space, line->data + col * sizeof(space), sizeof(space));
		}
	}
	return space;
}

static int pop(int cols, VTermScreenCell *cells, void *data) {
	struct terminal *t = data;
	if (!t->remaining && !t->count) {
		return 0;
	}
	int index = (t->head + t->count - 1) % history_lines;
	struct line *line = t->remaining ? t->backfill[--t->remaining] : t->lines[index];
	VTermScreenCell space = blank(t);
	for (int i = 0; i < cols; i++) {
		cells[i] = line ? stored(line, i, space) : space;
	}
	if (t->backfill) {
		free(line);
		if (!t->remaining) {
			free(t->backfill);
			t->backfill = NULL;
		}
	} else {
		discard(t, index);
	}
	return 1;
}

static int reflow(int rows, int cols, const VTermLineInfo *old, VTermLineInfo *info,
	VTermPos *cursor_pos, int *pending, void *data);
static int csi(const char *leader, const long args[], int count, const char *inter,
	char command, void *data);

static int bell(void *data) {
	struct terminal *t = data;
	if (t->bell) {
		t->bell();
	}
	return 1;
}

void term_open(struct terminal *t, int rows, int cols) {
	static const VTermScreenCallbacks callbacks = {
		.damage = damage, .movecursor = cursor, .settermprop = property,
		.save_line = save_line, .reflow = reflow, .bell = bell,
		.sb_popline = pop, .sb_clear = clear,
	};
	t->anchor = -1;
	t->rows = rows;
	t->cols = cols;
	t->vt = vterm_new(rows, cols);
	vterm_set_utf8(t->vt, 1);
	t->screen = vterm_obtain_screen(t->vt);
	vterm_screen_enable_altscreen(t->screen, 1);
	static const VTermStateFallbacks fallback = {.csi = csi};
	vterm_screen_set_unrecognised_fallbacks(t->screen, &fallback, t);
	vterm_screen_set_callbacks(t->screen, &callbacks, t);
	vterm_screen_set_damage_merge(t->screen, VTERM_DAMAGE_SCREEN);
	vterm_screen_reset(t->screen, 1);
	for (int i = 0; i < 16; i++) {
		VTermColor colour;
		vterm_color_rgb(&colour, palette[i] >> 16, palette[i] >> 8, palette[i]);
		vterm_state_set_palette_color(vterm_obtain_state(t->vt), i, &colour);
	}
}

void term_close(struct terminal *t) {
	clear(t);
	vterm_free(t->vt);
}

void term_resize(struct terminal *t, int rows, int cols) {
	t->anchor = -1;
	vterm_set_size(t->vt, rows, cols);
	t->rows = rows;
	t->cols = cols;
	vterm_state_get_cursorpos(vterm_obtain_state(t->vt), &t->cursor);
	vterm_screen_flush_damage(t->screen);
	changed(t, 0, rows);
}

void term_feed(struct terminal *t, const char *bytes, size_t length) {
	vterm_input_write(t->vt, bytes, length);
	vterm_screen_flush_damage(t->screen);
}

void term_scroll(struct terminal *t, int lines) {
	long next = (long)t->offset + lines;
	int offset = next < 0 ? 0 : next > t->count ? t->count : (int)next;
	if (!t->alternate && offset != t->offset) {
		t->offset = offset;
		changed(t, 0, t->rows);
	}
}

VTermScreenCell term_cell(struct terminal *t, int row, int col) {
	row -= t->offset;
	if (row < 0) {
		struct line *line = t->lines[(t->head + t->count + row) % history_lines];
		return stored(line, col, blank(t));
	}
	VTermScreenCell cell = {0};
	vterm_screen_get_cell(t->screen, (VTermPos){row, col}, &cell);
	return cell;
}

size_t term_text(VTermScreenCell cell, char *out) {
	size_t n = 0;
	for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell.chars[i]; i++) {
		if (cell.chars[i] <= 0x10ffff) {
			n += utf8_encode(cell.chars[i], out + n);
		}
	}
	return n;
}

/* Rows below are numbered from the oldest line, even when out of view. */
static struct line *history(struct terminal *t, int row) {
	return t->lines[(t->head + row) % history_lines];
}

static bool wraps(struct terminal *t, int row) {
	if (row < t->count) {
		struct line *line = history(t, row);
		return line->wraps && line->cols <= t->cols;
	}
	int next = row - t->count + 1;
	return next < t->rows && vterm_state_get_lineinfo(vterm_obtain_state(t->vt), next)->continuation;
}

static VTermScreenCell at(struct terminal *t, int index) {
	return term_cell(t, index / t->cols - t->count + t->offset, index % t->cols);
}

static int group(uint32_t c) {
	if (!c || c == ' ') {
		return 0;
	}
	if (c >= 128 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			(c >= '0' && c <= '9') || c == '_') {
		return 1;
	}
	return 2;
}

void term_select(struct terminal *t, int index, int clicks) {
	int col = index % t->cols;
	int first = index - col, end = first + t->cols;
	if (col && at(t, index).chars[0] == UINT32_MAX) {
		index--;
	}
	t->anchor = t->tip = index;
	if (clicks == 2) {
		int kind = group(at(t, index).chars[0]);
		while (t->anchor > first && group(at(t, t->anchor - 1).chars[0]) == kind) {
			t->anchor--;
		}
		while (t->tip + 1 < end && group(at(t, t->tip + 1).chars[0]) == kind) {
			t->tip++;
		}
	} else if (clicks == 3) {
		t->anchor = first;
		t->tip = end - 1;
	}
}

char *term_copy(struct terminal *t) {
	if (t->anchor < 0) {
		return NULL;
	}
	int first = t->anchor < t->tip ? t->anchor : t->tip;
	int last = t->anchor < t->tip ? t->tip : t->anchor;
	if (first % t->cols && at(t, first).chars[0] == UINT32_MAX) {
		first--;
	}
	/* A row of ASCII costs one byte per column. Grow only for the
	 * characters actually selected, never a worst-case cluster per cell. */
	size_t n = 0, end = 0, room = 0;
	char *text = NULL;
	for (int i = first; i <= last; i++) {
		if (n + 4 * VTERM_MAX_CHARS_PER_CELL + 2 > room) {
			room = room ? room * 2 : 256;
			char *more = realloc(text, room);
			if (!more) {
				free(text);
				return NULL;
			}
			text = more;
		}
		VTermScreenCell cell = at(t, i);
		if (!cell.chars[0]) {
			text[n++] = ' ';
		} else {
			n += term_text(cell, text + n);
			end = n;
		}
		if (i < last && (i + 1) % t->cols == 0) {
			n = end;
			if (!wraps(t, i / t->cols)) {
				text[n++] = '\n';
				end = n;
			}
		}
	}
	text[end] = 0;
	return text;
}

static unsigned char fold(unsigned char c) {
	return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

/* Search the rows in place. The prefix table keeps repeated text linear.
 * Each of the last query-length bytes remembers its cell, so wide and
 * combining characters need no second pass to find the highlight. */
bool term_find(struct terminal *t, const char *query, bool older, bool again) {
	int from = again ? t->anchor : -1;
	t->anchor = -1;
	size_t length = strlen(query);
	if (!length || length > query_limit) {
		return false;
	}
	size_t prefix[query_limit] = {0};
	for (size_t i = 1, k = 0; i < length; i++) {
		while (k && fold(query[k]) != fold(query[i])) {
			k = prefix[k - 1];
		}
		if (fold(query[k]) == fold(query[i])) {
			k++;
		}
		prefix[i] = k;
	}
	int positions[query_limit], fallback = -1, last = -1;
	size_t used = 0, k = 0;
	for (int row = t->alternate ? t->count : 0; row < t->count + t->rows; row++) {
		int cols = t->cols;
		struct line *line = row < t->count ? history(t, row) : NULL;
		if (line && line->cols < cols) {
			cols = line->cols;
		}
		const unsigned char *plain = line && line->plain ? line->data : NULL;
		while (cols && !(plain ? plain[cols - 1] : at(t, row * t->cols + cols - 1).chars[0])) {
			cols--;
		}
		for (int col = 0; col < cols; col++) {
			int index = row * t->cols + col;
			char bytes[4 * VTERM_MAX_CHARS_PER_CELL];
			size_t n = 1;
			if (plain) {
				bytes[0] = plain[col] ? plain[col] : ' ';
			} else {
				VTermScreenCell cell = at(t, index);
				bytes[0] = ' ';
				if (cell.chars[0]) {
					n = term_text(cell, bytes);
				}
			}
			for (size_t j = 0; j < n; j++) {
				positions[used++ % length] = index;
				while (k && fold(query[k]) != fold(bytes[j])) {
					k = prefix[k - 1];
				}
				if (fold(query[k]) == fold(bytes[j])) {
					k++;
				}
				if (k != length) {
					continue;
				}
				k = prefix[k - 1];
				int start = positions[used % length];
				if (older || fallback < 0) {
					fallback = start;
					last = index;
				}
				if (from < 0 || (older ? start < from : start > from)) {
					t->anchor = start;
					t->tip = index;
					if (!older) {
						goto found;
					}
				}
			}
		}
		if (!wraps(t, row)) {
			k = 0;
		}
	}
	if (t->anchor < 0) {
		t->anchor = fallback;
		t->tip = last;
	}
	if (t->anchor < 0) {
		return false;
	}
found:
	term_scroll(t, t->count - t->anchor / t->cols + t->rows / 2 - t->offset);
	return true;
}

/* Feed the old history and primary screen through one row at a time. The
 * last 'rows' lines become the new screen, earlier ones the bounded ring.
 * The alternate screen is resized in place by libvterm. */
struct flow {
	struct terminal history;
	struct line **live;
	int rows, total;
};

static void emit(struct flow *f, struct line *line) {
	int slot = f->total++ % f->rows;
	append(&f->history, f->live[slot]);
	f->live[slot] = line;
}

static int reflow(int rows, int cols, const VTermLineInfo *old, VTermLineInfo *info,
		VTermPos *cursor_pos, int *pending, void *data) {
	struct terminal *t = data;
	struct flow *f = calloc(1, sizeof(*f));
	struct line **live = calloc(rows, sizeof(*live)), **result = calloc(rows, sizeof(*result));
	VTermScreenCell *out = calloc(cols, sizeof(*out));
	if (!f || !live || !result || !out) {
		free(f);
		free(live);
		free(result);
		free(out);
		t->offset = 0;
		return 0;
	}
	f->live = live;
	f->rows = rows;
	f->history.anchor = -1;
	int x = 0, top = 0, cursor_row = t->count + cursor_pos->row;
	VTermPos mapped = {0};
	bool mark = false;
	VTermScreenCell space = blank(t);
	int end = t->count + t->rows;
	/* The trailing empty part of the screen may yield room to reflow. */
	while (end > cursor_row + 1 && vterm_screen_is_eol(t->screen, (VTermPos){end - t->count - 1, 0})) {
		end--;
	}
	for (int row = 0; row < end; row++) {
		struct line *line = row < t->count ? history(t, row) : NULL;
		int r = row - t->count;
		bool wrap = line ? line->wraps : r + 1 < t->rows && old[r + 1].continuation;
		if (row == t->count - t->offset) {
			top = f->total;
		}
		/* A complete history line that fits already has its final form.
		 * Transfer ownership without decoding, allocating or copying it. */
		if (line && !x && !mark && !wrap && line->cols <= cols) {
			t->lines[(t->head + row) % history_lines] = NULL;
			emit(f, line);
			continue;
		}
		mark |= line ? line->prompt : old[r].prompt;
		int n = line ? line->cols : t->cols;
		if (!line) {
			while (n) {
				VTermScreenCell c = at(t, row * t->cols + n - 1);
				if (c.chars[0] || !VTERM_COLOR_IS_DEFAULT_BG(&c.bg) || c.attrs.reverse || c.attrs.underline) {
					break;
				}
				n--;
			}
		}
		if (row == cursor_row && n < cursor_pos->col) {
			n = cursor_pos->col;
		}
		for (int col = 0; col < n; col++) {
			VTermScreenCell c = line ? stored(line, col, space) : at(t, row * t->cols + col);
			if (c.chars[0] == UINT32_MAX) {
				continue;
			}
			if (x + c.width > cols) {
				emit(f, pack(x, out, true, mark));
				mark = false;
				x = 0;
			}
			if (row == cursor_row && col <= cursor_pos->col && col + c.width > cursor_pos->col) {
				mapped = (VTermPos){f->total, x + (*pending ? c.width : 0)};
			}
			out[x++] = c;
			if (c.width == 2 && x < cols) {
				out[x] = space;
				out[x++].chars[0] = UINT32_MAX;
			}
		}
		if (row == cursor_row && cursor_pos->col >= n) {
			mapped = (VTermPos){f->total, x};
		}
		if (!wrap) {
			emit(f, pack(x, out, false, mark));
			mark = false;
			x = 0;
		}
	}
	int first = f->total > rows ? f->total - rows : 0;
	for (int i = 0; i < f->total - first; i++) {
		struct line *line = live[(first + i) % rows];
		result[i] = line;
		info[i].prompt = line && line->prompt;
		info[i].continuation = i && result[i - 1] && result[i - 1]->wraps;
	}
	int offset = t->offset && first > top ? first - top : 0;
	for (int i = 0; i < t->count; i++) {
		free(history(t, i));
	}
	t->count = f->history.count;
	t->head = f->history.head;
	t->bytes = f->history.bytes;
	memcpy(t->lines, f->history.lines, sizeof(t->lines));
	t->offset = offset > t->count ? t->count : offset;
	t->backfill = result;
	t->remaining = rows;
	cursor_pos->row = mapped.row < first ? 0 : mapped.row - first;
	*pending = mapped.col >= cols;
	cursor_pos->col = *pending ? cols - 1 : mapped.col;
	free(out);
	free(live);
	free(f);
	return 1;
}

void term_prompt(struct terminal *t, bool older) {
	if (t->alternate) {
		return;
	}
	int top = t->count - t->offset;
	for (int r = top + (older ? -1 : 1); r >= 0 && r < t->count; r += older ? -1 : 1) {
		if (history(t, r)->prompt) {
			term_scroll(t, top - r);
			return;
		}
	}
	if (!older) {
		term_scroll(t, -t->offset);
	}
}

static int csi(const char *leader, const long args[], int count, const char *inter,
		char command, void *data) {
	struct terminal *t = data;
	if (!leader || !*leader || leader[1]) {
		return 0;
	}
	char reply[32];
	int n = 0;
	if (*leader == '?' && count == 1 && args[0] == 2026) {
		if (command == 'p' && inter && !strcmp(inter, "$")) {
			n = snprintf(reply, sizeof(reply), "\033[?2026;%d$y", t->sync ? 1 : 2);
		} else if ((command == 'h' || command == 'l') && !inter) {
			if (t->sync != (command == 'h')) {
				t->sync = command == 'h';
				if (t->synchronize) {
					t->synchronize(t->sync);
				}
			}
		} else {
			return 0;
		}
	} else if (command == 'u' && !inter) {
		struct keyboard_modes *m = &t->modes[t->alternate];
		unsigned flags = count ? CSI_ARG_OR(args[0], 0) & 31 : 0;
		switch (*leader) {
		case '?':
			n = snprintf(reply, sizeof(reply), "\033[?%uu", m->flags);
			break;
		case '>':
			if (m->depth == 16) {
				memmove(m->stack, m->stack + 1, 15 * sizeof(unsigned));
				m->depth--;
			}
			m->stack[m->depth++] = m->flags;
			m->flags = flags;
			break;
		case '<': {
			unsigned pop_count = count ? CSI_ARG_COUNT(args[0]) : 1;
			if (pop_count > m->depth) {
				m->flags = m->depth = 0;
			} else {
				m->depth -= pop_count;
				m->flags = m->stack[m->depth];
			}
			break;
		}
		case '=':
			if (count < 2 || args[1] == 1) {
				m->flags = flags;
			} else if (args[1] == 2) {
				m->flags |= flags;
			} else if (args[1] == 3) {
				m->flags &= ~flags;
			}
			break;
		default: return 0;
		}
	} else {
		return 0;
	}
	if (n > 0 && t->write) {
		t->write(reply, n, NULL);
	}
	return 1;
}

/* Only a visible http(s) address at the pointer, never an OSC target.
 * Bound the work even for a screenful of unbroken text. */
static bool address_cell(struct terminal *t, int i) {
	VTermScreenCell cell = at(t, i);
	uint32_t c = cell.chars[0];
	return !cell.attrs.conceal && c > 32 && (c >= 128 || !strchr("<>\"'`", c));
}

char *term_url(struct terminal *t, int index) {
	int start = index, end = index;
	int limit = (t->count + t->rows) * t->cols;
	int first = t->alternate ? t->count * t->cols : 0;
	if (!address_cell(t, index)) {
		return NULL;
	}
	while (start > first && index - start < 4096 &&
			(start % t->cols || wraps(t, start / t->cols - 1)) && address_cell(t, start - 1)) {
		start--;
	}
	while (end + 1 < limit && end - start < 4096 &&
			((end + 1) % t->cols || wraps(t, end / t->cols)) && address_cell(t, end + 1)) {
		end++;
	}
	if (end - start >= 4096) {
		return NULL;
	}
	char url[4097];
	size_t n = 0, clicked = 0;
	for (int i = start; i <= end; i++) {
		if (i == index) {
			clicked = n;
		}
		char bytes[4 * VTERM_MAX_CHARS_PER_CELL];
		size_t len = term_text(at(t, i), bytes);
		if (n + len >= sizeof(url)) {
			return NULL;
		}
		memcpy(url + n, bytes, len);
		n += len;
	}
	url[n] = 0;
	char *p = url + strspn(url, "([{");
	size_t scheme = !strncmp(p, "https://", 8) ? 8 : !strncmp(p, "http://", 7) ? 7 : 0;
	if (!scheme || !p[scheme] || strchr("/?#", p[scheme])) {
		return NULL;
	}
	while (n > (size_t)(p - url) + scheme && strchr(".,:;!?", url[n - 1])) {
		url[--n] = 0;
	}
	if (p > url && n && ((p[-1] == '(' && url[n-1] == ')') ||
			(p[-1] == '[' && url[n-1] == ']') || (p[-1] == '{' && url[n-1] == '}'))) {
		url[--n] = 0;
	}
	return p[scheme] && clicked >= (size_t)(p - url) && clicked < n ? strdup(p) : NULL;
}

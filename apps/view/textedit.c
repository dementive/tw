/*
 * The editor: `e` turns the viewer into one for what fits in memory
 * (apps/common/buffer.c holds the text). Changes are made to the text, not to
 * the file, until they are saved.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "file.h"
#include "../common/path.h"
#include "say.h"
#include "text_parts.h"

/* --- Editing ------------------------------------------------------------------------------------------------ */


void edit_notice(struct text *t, const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(t->notice, sizeof(t->notice), format, args);
	va_end(args);
	core_redraw();
}

/* The column a byte of a line is at, and the byte that is at (or nearest to) a column. */
static size_t col_of(const char *s, size_t n, size_t byte) {
	return text_columns(s, MIN(byte, n));
}

static size_t byte_of(const char *s, size_t n, size_t col) {
	size_t column = 0;
	for (size_t i = 0; i < n;) {
		size_t width = 1, length = 1;
		if (s[i] == '\t') {
			width = tab_width - column % tab_width;
		} else {
			while (i + length < n && ((unsigned char)s[i + length] & 0xc0) == 0x80) {
				length++;
			}
		}
		if (col < column + width) {
			return (col - column) * 2 >= width ? i + length : i;
		}
		column += width;
		i += length;
	}
	return n;
}

void edit_selection(const struct text *t, size_t *from, size_t *to) {
	*from = MIN(t->caret, t->anchor);
	*to = MAX(t->caret, t->anchor);
}

/* The line an offset is in, where it begins, and how long it is. */
static size_t caret_line(struct text *t, size_t offset, size_t *start, size_t *length) {
	size_t line = buffer_line_of(t->buf, offset);
	*start = buffer_line_start(t->buf, line);
	*length = buffer_line_end(t->buf, line) - *start;
	return line;
}

/* After the text changed at `position`: what is coloured from there on is worked out again. */
void edit_changed(struct text *t, size_t position) {
	size_t line = buffer_line_of(t->buf, MIN(position, buffer_length(t->buf)));
	t->states_done = MAX((size_t)1, MIN(t->states_done, line + 1));
	t->matched = false;
	t->want_col = -1;
	core_modified(buffer_modified(t->buf));
}

/* Scrolls so that the caret is on the screen. */
void edit_reveal(struct text *t) {
	if (text_live(t)) {
		t->reveal_pending = true; /* the page does it when it is drawn: that is where it knows what is where */
		return;
	}
	if (t->rows <= 0 || t->cols <= 0) {
		return;
	}
	size_t start, length, line = caret_line(t, t->caret, &start, &length);
	const char *s;
	size_t n;
	if (!text_line_get(t, line, &s, &n)) {
		return;
	}
	size_t col = col_of(s, n, t->caret - start);
	size_t part = (size_t)text_wrap_row_of(text_wrap_layout(t, s, n), col);
	if (line < t->top || (line == t->top && (int)part < t->sub)) {
		t->top = line;
		t->sub = (int)part;
	} else {
		long row;
		if (line - t->top > (size_t)t->rows + 1) {
			row = t->rows;
		} else {
			row = -t->sub;
			for (size_t l = t->top; l < line; l++) {
				row += text_line_rows(t, l);
			}
			row += (long)part;
		}
		if (row >= t->rows) {
			t->top = line;
			t->sub = (int)part;
			text_scroll_rows(t, -(long)(t->rows - 1));
		}
	}
	if (!t->wrap) {
		if ((int)col < t->left) {
			t->left = MAX(0, (int)col - 4);
		} else if ((int)col >= t->left + t->cols) {
			t->left = (int)col - t->cols + 4;
		}
	}
}

/* The caret goes to `position`, the selection with it unless it is being extended. */
static void caret_to(struct text *t, size_t position, bool extend) {
	t->caret = position;
	if (!extend) {
		t->anchor = position;
	}
	buffer_break(t->buf);
	edit_reveal(t);
	core_redraw();
}

/* Up and Down by a row on the screen (a wrapped line is several), keeping to the column it began in. */
static void caret_vertical(struct text *t, int rows, bool extend) {
	for (; rows != 0; rows += rows < 0 ? 1 : -1) {
		size_t start, length, line = caret_line(t, t->caret, &start, &length);
		const char *s;
		size_t n;
		text_line_get(t, line, &s, &n);
		size_t col = col_of(s, n, t->caret - start), total = text_columns(s, MIN(n, (size_t)line_max));
		int count = text_wrap_layout(t, s, n);
		int part = text_wrap_row_of(count, col);
		if (t->want_col < 0) {
			t->want_col = (int)(col - (size_t)text_wrap_starts[part]);
		}
		size_t want = (size_t)t->want_col, target_col;
		if (rows > 0) {
			if (part + 1 < count) {
				size_t from = (size_t)text_wrap_starts[part + 1], to = part + 2 < count ? (size_t)text_wrap_starts[part + 2] : total;
				size_t room = part + 2 < count ? (to > from ? to - from - 1 : 0) : to - from;
				target_col = from + MIN(want, room);
			} else if (line + 1 < buffer_lines(t->buf)) {
				line++;
				text_line_get(t, line, &s, &n);
				start = buffer_line_start(t->buf, line);
				size_t whole = text_columns(s, MIN(n, (size_t)line_max));
				int below = text_wrap_layout(t, s, n);
				size_t to = below > 1 ? (size_t)text_wrap_starts[1] : whole;
				target_col = MIN(want, below > 1 ? (to > 0 ? to - 1 : 0) : to);
			} else {
				t->caret = buffer_length(t->buf);
				break;
			}
		} else {
			if (part > 0) {
				size_t from = (size_t)text_wrap_starts[part - 1], to = (size_t)text_wrap_starts[part];
				target_col = from + MIN(want, to > from ? to - from - 1 : 0);
			} else if (line > 0) {
				line--;
				text_line_get(t, line, &s, &n);
				start = buffer_line_start(t->buf, line);
				size_t whole = text_columns(s, MIN(n, (size_t)line_max));
				int above = text_wrap_layout(t, s, n);
				size_t from = (size_t)text_wrap_starts[above - 1];
				target_col = from + MIN(want, whole > from ? whole - from : 0);
			} else {
				t->caret = 0;
				break;
			}
		}
		t->caret = start + byte_of(s, n, target_col);
	}
	if (!extend) {
		t->anchor = t->caret;
	}
	buffer_break(t->buf);
	edit_reveal(t);
	core_redraw();
}

/* Home goes to the first character that is not a blank, and again to the start. */
static size_t line_home(struct text *t, bool smart) {
	size_t start, length;
	caret_line(t, t->caret, &start, &length);
	size_t first = 0;
	while (first < length && (buffer_at(t->buf, start + first) == ' ' || buffer_at(t->buf, start + first) == '\t')) {
		first++;
	}
	return smart && first < length && t->caret != start + first ? start + first : start;
}

/* --- Changing the text --- */

void edit_insert(struct text *t, const char *text, size_t length) {
	size_t from, to, caret;
	edit_selection(t, &from, &to);
	if (!buffer_replace(t->buf, from, to - from, text, length, &caret)) {
		edit_notice(t, "That cannot be put in the text");
		return;
	}
	t->caret = t->anchor = caret;
	edit_changed(t, from);
	edit_reveal(t);
	core_redraw();
}

void edit_delete_range(struct text *t, size_t from, size_t to) {
	size_t caret;
	if (to > from && buffer_replace(t->buf, from, to - from, "", 0, &caret)) {
		t->caret = t->anchor = caret;
		edit_changed(t, from);
		edit_reveal(t);
		core_redraw();
	}
}

static void backspace(struct text *t, bool word) {
	size_t from, to;
	edit_selection(t, &from, &to);
	if (from == to) {
		from = word ? buffer_prev_word(t->buf, to) : buffer_prev_char(t->buf, to);
	}
	edit_delete_range(t, from, to);
}

static void delete_forward(struct text *t, bool word) {
	size_t from, to;
	edit_selection(t, &from, &to);
	if (from == to) {
		to = word ? buffer_next_word(t->buf, from) : buffer_next_char(t->buf, from);
	}
	edit_delete_range(t, from, to);
}

/* What one level of indentation is, as it is used in this file. */
static void indent_detect(struct text *t) {
	size_t tabbed = 0, spaced = 0, with[9] = {0};
	for (size_t line = 0; line < buffer_lines(t->buf) && line < 2000; line++) {
		size_t start = buffer_line_start(t->buf, line), end = buffer_line_end(t->buf, line), count = 0;
		if (start < end && buffer_at(t->buf, start) == '\t') {
			tabbed++;
		}
		while (start + count < end && buffer_at(t->buf, start + count) == ' ') {
			count++;
		}
		if (count > 0 && start + count < end) {
			spaced++;
			for (size_t k = 2; k <= 8; k++) {
				with[k] += count % k == 0;
			}
		}
	}
	t->indent_tabs = tabbed > spaced || (t->lang != NULL && strcmp(lang_name(t->lang), "Makefile") == 0);
	t->indent_width = tab_width;
	for (int k = 8; k >= 2 && spaced > 0; k--) {
		if (with[k] * 10 >= spaced * 9) {
			t->indent_width = k;
			break;
		}
	}
}

size_t edit_indent_unit(const struct text *t, char *out, size_t column) {
	if (t->indent_tabs) {
		out[0] = '\t';
		return 1;
	}
	size_t width = (size_t)t->indent_width - column % (size_t)t->indent_width;
	memset(out, ' ', width);
	return width;
}

/* Return: a new line that begins as the one before does, one level further in after an opening bracket or colon. */
static void edit_newline(struct text *t) {
	if (textmd_is(t) && textmd_continue_list(t)) {
		return;
	}
	size_t from, to;
	edit_selection(t, &from, &to);
	size_t start, length;
	caret_line(t, from, &start, &length);
	char text[300];
	size_t used = 0;
	text[used++] = '\n';
	while (used < 200 && start + used - 1 < from && (buffer_at(t->buf, start + used - 1) == ' ' ||
			buffer_at(t->buf, start + used - 1) == '\t')) {
		text[used] = buffer_at(t->buf, start + used - 1);
		used++;
	}
	size_t before = from;
	while (before > start && (buffer_at(t->buf, before - 1) == ' ' || buffer_at(t->buf, before - 1) == '\t')) {
		before--;
	}
	char last = before > start ? buffer_at(t->buf, before - 1) : 0;
	if (t->lang != NULL && strcmp(lang_name(t->lang), "Markdown") != 0 && last != 0 && strchr("{([:", last) != NULL) {
		used += edit_indent_unit(t, text + used, 0);
	}
	buffer_break(t->buf);
	edit_insert(t, text, used);
	buffer_break(t->buf);
}

/* Tab and Shift+Tab: a level of indentation in, or the lines selected moved in or out. */
static void tab_key(struct text *t, bool back) {
	if (textmd_is(t) && textmd_indent_list_line(t, back)) {
		return;
	}
	size_t from, to;
	edit_selection(t, &from, &to);
	size_t first = buffer_line_of(t->buf, from), last = buffer_line_of(t->buf, to);
	if (to > from && buffer_line_start(t->buf, last) == to) {
		last--; /* a selection that ends at the start of a line does not take it in */
	}
	if (first == last && !back && from == to) {
		size_t start, length;
		caret_line(t, from, &start, &length);
		const char *s;
		size_t n;
		text_line_get(t, first, &s, &n);
		char unit[16];
		size_t used = edit_indent_unit(t, unit, col_of(s, n, from - start));
		edit_insert(t, unit, used);
		return;
	}
	if (first == last && !back) {
		edit_insert(t, t->indent_tabs ? "\t" : "    ", t->indent_tabs ? 1 : (size_t)MIN(t->indent_width, 4));
		return;
	}
	/* The lines are made anew and put in the text once: a change for each would move all
	 * that follows it every time. */
	size_t from_start = buffer_line_start(t->buf, first), length = buffer_line_end(t->buf, last) - from_start;
	char unit[16];
	size_t unit_length = edit_indent_unit(t, unit, 0), used = 0, caret;
	char *changed = malloc(length + (last - first + 1) * unit_length + 1);
	if (changed == NULL) {
		return;
	}
	for (size_t line = first; line <= last; line++) {
		size_t start = buffer_line_start(t->buf, line), end = buffer_line_end(t->buf, line);
		if (!back && end > start) {
			memcpy(changed + used, unit, unit_length);
			used += unit_length;
		} else if (back) {
			if (buffer_at(t->buf, start) == '\t') {
				start++;
			} else {
				for (int k = 0; k < t->indent_width && start < end && buffer_at(t->buf, start) == ' '; k++) {
					start++;
				}
			}
		}
		/* With the line's own break: LF, or CR LF in a file whose breaks are mixed. */
		size_t stop = line < last ? buffer_line_start(t->buf, line + 1) : end;
		used += buffer_copy(t->buf, start, stop - start, changed + used);
	}
	/* (The same length is the same text: there was nothing to add or take.) */
	if (used != length) {
		buffer_break(t->buf);
		buffer_replace(t->buf, from_start, length, changed, used, &caret);
		buffer_break(t->buf);
	}
	free(changed);
	/* The lines are still selected, as whole lines. */
	t->anchor = buffer_line_start(t->buf, first);
	t->caret = buffer_line_end(t->buf, last);
	edit_changed(t, t->anchor);
	edit_reveal(t);
	core_redraw();
}

static void select_all(struct text *t) {
	t->anchor = 0;
	t->caret = buffer_length(t->buf);
	buffer_break(t->buf);
	core_redraw();
}

static void copy_selection(struct text *t, bool cut) {
	size_t from, to;
	edit_selection(t, &from, &to);
	if (from == to) {
		return;
	}
	char *text = buffer_text(t->buf, from, to - from);
	if (text != NULL) {
		core_clipboard_set(text, to - from);
		free(text);
	}
	if (cut) {
		edit_delete_range(t, from, to);
		buffer_break(t->buf);
	} else {
		edit_notice(t, "Copied");
	}
}

static void paste_done(const char *text, size_t length) {
	struct text *t = text_paste_target;
	text_paste_target = NULL;
	if (t == NULL || t->buf == NULL) {
		return;
	}
	if (text == NULL || length == 0) {
		say("paste failed");
		edit_notice(t, "Nothing to paste");
		return;
	}
	/* Line breaks as this text has them: CR LF and CR alone are LF. */
	char *plain = malloc(length + 1);
	if (plain == NULL) {
		return;
	}
	size_t used = 0;
	for (size_t i = 0; i < length; i++) {
		if (text[i] == '\r') {
			plain[used++] = '\n';
			i += i + 1 < length && text[i + 1] == '\n';
		} else {
			plain[used++] = text[i];
		}
	}
	buffer_break(t->buf);
	size_t from, to;
	edit_selection(t, &from, &to);
	bool address = used > 7 && (memcmp(plain, "http://", 7) == 0 || memcmp(plain, "https://", 8) == 0) &&
		memchr(plain, '\n', used) == NULL && memchr(plain, ' ', used) == NULL;
	if (textmd_is(t) && from != to && address) {
		/* An address pasted over words makes them a link. */
		plain[used] = '\0';
		textmd_make_link(t, plain, false);
	} else {
		edit_insert(t, plain, used);
	}
	buffer_break(t->buf);
	free(plain);
}

/* The same keys in the bar that finds, replaces and goes to a line. */
static void field_pasted(const char *text, size_t length) {
	struct text *t = text_paste_target;
	text_paste_target = NULL;
	if (t == NULL || t->prompt == PROMPT_NONE || text == NULL || length == 0) {
		return;
	}
	field_paste(&t->field, text);
	if (t->prompt == PROMPT_SEARCH) {
		snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
		t->matched = false;
		find_next(t, false);
	}
	core_redraw();
}

bool edit_field_clipboard_key(struct text *t, xkb_keysym_t sym, unsigned mods) {
	if ((mods & (WIN_CTRL | WIN_ALT)) != WIN_CTRL || (sym != XKB_KEY_c && sym != XKB_KEY_x && sym != XKB_KEY_v)) {
		return false;
	}
	if (sym == XKB_KEY_v) {
		text_paste_target = t;
		core_clipboard_get(field_pasted);
		return true;
	}
	char *selected = field_selection(&t->field);
	if (selected != NULL) {
		core_clipboard_set(selected, strlen(selected));
		if (sym == XKB_KEY_x) {
			field_key(&t->field, XKB_KEY_BackSpace, 0);
		}
		free(selected);
	}
	return true;
}

static void paste(struct text *t) {
	text_paste_target = t;
	core_clipboard_get(paste_done);
}

static void undo_redo(struct text *t, bool redo) {
	size_t caret;
	if (redo ? buffer_redo(t->buf, &caret) : buffer_undo(t->buf, &caret)) {
		t->caret = t->anchor = caret;
		t->states_done = 1;
		t->matched = false;
		t->want_col = -1;
		core_modified(buffer_modified(t->buf));
		edit_reveal(t);
		core_redraw();
	} else {
		edit_notice(t, redo ? "Nothing to redo" : "Nothing to undo");
	}
}

/* --- The file --- */

static bool edit_enter_checked(struct text *t);

bool edit_enter(struct text *t) {
	bool ok = edit_enter_checked(t);
	say(ok ? "edit on" : "edit refused");
	return ok;
}

static bool edit_enter_checked(struct text *t) {
	/* It could not be read when last tried, which left none of what is known about it: tried again. */
	if (t->fd < 0) {
		text_remap(t);
		if (t->fd < 0) {
			core_redraw(); /* why it could not is in the notice */
			return false;
		}
	}
	if (t->hex) {
		edit_notice(t, "This is not a text file: it cannot be edited here");
		return false;
	}
	if (t->size > (size_t)edit_max) {
		edit_notice(t, "Too big to edit here (%d MB at most)", edit_max >> 20);
		return false;
	}
	if (access(t->path, W_OK) != 0) {
		edit_notice(t, "No permission to write this file");
		return false;
	}
	/* The text as the file has it now, not as the map of it was when it was first shown: the file may have changed since. */
	int fd = open(t->path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	struct stat info;
	if (fd < 0 || fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || (size_t)info.st_size > (size_t)edit_max) {
		if (fd >= 0) {
			close(fd);
		}
		edit_notice(t, "Cannot read the file to edit it");
		return false;
	}
	size_t size = (size_t)info.st_size, got = 0;
	char *data = malloc(size + 1);
	while (data != NULL && got < size) {
		ssize_t n = read(fd, data + got, size - got);
		if (n <= 0) {
			break;
		}
		got += (size_t)n;
	}
	close(fd);
	size_t bom = got >= 3 && memcmp(data, "\xef\xbb\xbf", 3) == 0 ? 3 : 0;
	struct buffer *buf = buffer_new();
	bool loaded = data != NULL && got == size && buf != NULL && buffer_load(buf, data + bom, got - bom);
	free(data);
	if (!loaded) {
		buffer_free(buf);
		edit_notice(t, "Not valid UTF-8 text: it cannot be edited here");
		return false;
	}
	t->bom = bom;
	t->disk_time = info.st_mtim;
	t->disk_size = info.st_size;
	t->disk_mode = info.st_mode & 0777;
	t->states_done = 1;
	for (size_t line = 0; line < buffer_lines(buf); line++) {
		if (buffer_line_end(buf, line) - buffer_line_start(buf, line) > (size_t)line_max) {
			buffer_free(buf);
			edit_notice(t, "A line is too long to edit here");
			return false;
		}
	}
	t->buf = buf;
	if (t->md != NULL && !t->show_source) {
		/* From a page: at the top of it. */
		t->top = textmd_line_of(t, mdview_source_at_top(t->md));
		t->sub = 0;
	}
	t->top = MIN(t->top, buffer_lines(buf) - 1);
	t->caret = t->anchor = buffer_line_start(buf, t->top);
	t->want_col = -1;
	t->prompt = PROMPT_NONE;
	indent_detect(t);
	t->text_cursor = true;
	core_cursor(WIN_CURSOR_TEXT);
	t->source_mode = false;
	t->preview_rev = (unsigned long)-1;
	t->preview_line = (size_t)-1;
	edit_notice(t, textmd_is(t) && t->md != NULL ? "Editing: Ctrl+S saves, Esc closes, Ctrl+P shows the source" : "Editing: Ctrl+S saves, Esc closes");
	return true;
}

/* Where text that was not saved goes when the viewer ends: not lost. */
void edit_recover(struct text *t) {
	const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
	char dir[4096];
	if (state != NULL && state[0] == '/') {
		snprintf(dir, sizeof(dir), "%s", state);
	} else if (home != NULL) {
		snprintf(dir, sizeof(dir), "%s/.local/state", home);
	} else {
		return;
	}
	char name[4400];
	mkdir(dir, 0700);
	size_t used = strlen(dir);
	snprintf(dir + used, sizeof(dir) - used, "/tw-view");
	mkdir(dir, 0700);
	used = strlen(dir);
	snprintf(dir + used, sizeof(dir) - used, "/recovered");
	mkdir(dir, 0700);
	/* The file's name may be as long as a name can be, and this adds to it: cut, at a character. */
	const char *base = path_base(t->path);
	size_t length = strlen(base);
	if (length > 200) {
		for (length = 200; length > 0 && ((unsigned char)base[length] & 0xc0) == 0x80; length--) {
		}
	}
	long long now = (long long)time(NULL);
	int fd = -1;
	/* Two files of one name, from two folders, may end in the same second: the second is numbered. */
	for (int n = 1; n <= 100; n++) {
		char number[16] = "";
		if (n > 1) {
			snprintf(number, sizeof(number), "-%d", n);
		}
		snprintf(name, sizeof(name), "%s/%.*s.%lld%s", dir, (int)length, base, now, number);
		fd = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (fd >= 0 || errno != EEXIST) {
			break;
		}
	}
	if (fd < 0) {
		say("recovered %s failed: %s", name, strerror(errno));
		return;
	}
	if (t->bom > 0 && write(fd, "\xef\xbb\xbf", 3) != 3) {
		/* it is written as far as it goes */
	}
	bool ok = buffer_write(t->buf, fd);
	close(fd);
	say("recovered %s %s", name, ok ? "ok" : "failed");
}

/* Is the file other than as it was read or last saved, or gone? */
static bool disk_changed(struct text *t) {
	struct stat now;
	bool there = stat(t->path, &now) == 0;
	t->disk_gone = !there && errno == ENOENT;
	return t->disk_gone || (there && (now.st_size != t->disk_size ||
		now.st_mtim.tv_sec != t->disk_time.tv_sec || now.st_mtim.tv_nsec != t->disk_time.tv_nsec));
}

/* Writes the text as the file, whole or not at all (file.h); in place if the folder cannot be
 * written to, and then only. */
static bool edit_save(struct text *t, bool force) {
	if (!force && disk_changed(t)) {
		t->confirm = CONFIRM_OVERWRITE;
		core_redraw();
		return false;
	}
	char *target = realpath(t->path, NULL);
	if (target == NULL) {
		target = strdup(t->path);
	}
	struct stat info;
	bool there = target != NULL && stat(target, &info) == 0;
	if (!there && (target == NULL || errno != ENOENT)) {
		free(target);
		edit_notice(t, "Cannot save: %s", strerror(errno));
		return false;
	}
	struct file_write file;
	bool in_place = false, ok = file_write_open(&file, target, 0666);
	int fd = ok ? fileno(file.stream) : -1;
	if (!ok && (errno == EACCES || errno == EPERM || errno == EROFS)) {
		fd = open(target, O_WRONLY | O_TRUNC | O_CLOEXEC);
		in_place = ok = fd >= 0;
	}
	if (ok && !there && fchmod(fd, t->disk_mode) != 0) {
		/* made again, but not with the mode it had */
	}
	ok = ok && (t->bom == 0 || write(fd, "\xef\xbb\xbf", 3) == 3) && buffer_write(t->buf, fd);
	int saved_errno = errno;
	if (in_place) {
		if (close(fd) != 0 && ok) {
			ok = false;
			saved_errno = errno;
		}
	} else if (ok) {
		ok = file_write_close(&file);
		saved_errno = errno;
	} else if (fd >= 0) {
		file_write_drop(&file);
	}
	if (ok) {
		struct stat now;
		if (stat(target, &now) == 0) {
			t->disk_time = now.st_mtim;
			t->disk_size = now.st_size;
			t->disk_mode = now.st_mode & 0777;
		}
		buffer_saved(t->buf);
		core_modified(false);
		say("saved %s", target);
		edit_notice(t, "Saved%s", in_place ? " (in place: the folder cannot be written to)" : "");
	} else {
		edit_notice(t, "Cannot save: %s", strerror(saved_errno));
	}
	free(target);
	return ok;
}

/* Ends editing: the file is shown as it is on disk, or the viewer ends. */
static void edit_finish(struct text *t, bool quit) {
	size_t caret_line_now = t->buf != NULL ? buffer_line_of(t->buf, t->caret) : 0;
	if (t->md != NULL) {
		mdview_live_off(t->md);
	}
	buffer_free(t->buf);
	t->buf = NULL;
	t->confirm = CONFIRM_NONE;
	t->leave_pending = false;
	t->selecting = false;
	core_modified(false);
	if (quit) {
		core_quit();
		return;
	}
	text_remap(t);
	if (t->md != NULL && !t->show_source) {
		mdview_show_source(t->md, textmd_offset_of_line(t, caret_line_now));
	}
	if (t->text_cursor) {
		t->text_cursor = false;
		core_cursor(WIN_CURSOR_DEFAULT);
	}
	core_redraw();
}

static void edit_leave(struct text *t, bool quit) {
	if (buffer_modified(t->buf)) {
		t->confirm = CONFIRM_LEAVE;
		t->leave_quits = quit;
		core_redraw();
		return;
	}
	edit_finish(t, quit);
}

/* The window is being closed with changes not saved: the same question as for
 * leaving the editor, and the viewer ends with it. */
bool text_closing(void *state) {
	struct text *t = state;
	if (t->buf == NULL || !buffer_modified(t->buf)) {
		return false;
	}
	t->prompt = PROMPT_NONE;
	t->leave_pending = false;
	t->confirm = CONFIRM_LEAVE;
	t->leave_quits = true;
	say("closing asks");
	core_redraw();
	return true;
}

bool edit_confirm_key(struct text *t, xkb_keysym_t sym) {
	if (t->confirm == CONFIRM_LEAVE) {
		if (sym == XKB_KEY_s || sym == XKB_KEY_S || sym == XKB_KEY_Return) {
			t->confirm = CONFIRM_NONE;
			t->leave_pending = true;
			if (edit_save(t, false)) {
				edit_finish(t, t->leave_quits);
			} else if (t->confirm != CONFIRM_OVERWRITE) {
				t->leave_pending = false; /* it could not be saved: it stays */
			}
		} else if (sym == XKB_KEY_d || sym == XKB_KEY_D) {
			buffer_saved(t->buf); /* nothing to recover: it was thrown away on purpose */
			edit_finish(t, t->leave_quits);
		} else if (sym == XKB_KEY_Escape) {
			t->confirm = CONFIRM_NONE;
		}
	} else if (t->confirm == CONFIRM_OVERWRITE) {
		if (sym == XKB_KEY_y || sym == XKB_KEY_Y) {
			t->confirm = CONFIRM_NONE;
			bool leaving = t->leave_pending;
			t->leave_pending = false;
			if (edit_save(t, true) && leaving) {
				edit_finish(t, t->leave_quits);
			}
		} else if (sym == XKB_KEY_n || sym == XKB_KEY_N || sym == XKB_KEY_Escape) {
			t->confirm = CONFIRM_NONE;
			t->leave_pending = false;
		}
	}
	core_redraw();
	return true;
}

void edit_status(const struct text *t, char *out, size_t size) {
	if (t->confirm == CONFIRM_LEAVE) {
		snprintf(out, size, "Save the changes?   S: save   D: discard   Esc: go on editing");
		return;
	}
	if (t->confirm == CONFIRM_OVERWRITE) {
		snprintf(out, size, t->disk_gone ? "The file is gone.   Y: write it again   N: do not" :
			"The file has changed on disk.   Y: overwrite it   N: do not");
		return;
	}
	if (t->notice[0] != '\0') {
		snprintf(out, size, "%s", t->notice);
		return;
	}
	size_t start, length;
	size_t line = buffer_line_of(t->buf, t->caret);
	start = buffer_line_start(t->buf, line);
	length = buffer_line_end(t->buf, line) - start;
	char *line_text = buffer_text(t->buf, start, length);
	size_t col = line_text != NULL ? text_columns(line_text, t->caret - start) + 1 : 1;
	free(line_text);
	size_t from, to;
	edit_selection(t, &from, &to);
	char selected[40] = "";
	if (to > from) {
		snprintf(selected, sizeof(selected), "   %zu selected", to - from);
	}
	char zoom[24] = "";
	if (text_font() != code_size) {
		snprintf(zoom, sizeof(zoom), "   zoom %d%%", text_font() * 100 / code_size);
	}
	snprintf(out, size, "EDIT   %s   line %zu, column %zu%s   %s%s%s", lang_name(t->lang), line + 1, col, selected,
		buffer_crlf(t->buf) ? "CRLF" : "LF", zoom, buffer_modified(t->buf) ? "   modified" : "");
}

/* --- What the editor draws over and under the text --- */

/* The columns of the selection that are in a line, or false if none. */
static bool selection_columns(const struct text *t, const char *s, size_t n, size_t line_off, size_t *c0, size_t *c1) {
	size_t from, to;
	edit_selection(t, &from, &to);
	size_t end = line_off + n;
	if (from == to || to <= line_off || from > end) {
		return false;
	}
	*c0 = from <= line_off ? 0 : text_columns(s, from - line_off);
	*c1 = to > end ? text_columns(s, n) + 1 : text_columns(s, to - line_off);
	return true;
}

/* Under the text of one row of the screen: the line the caret is on, and the selection. */
void edit_under(struct text *t, const char *s, size_t n, size_t line, size_t line_off, int first, int last, int x64, int y) {
	int cell64 = ui_cell64(), h = ui_px(ui_line_height());
	size_t from, to;
	edit_selection(t, &from, &to);
	if (from == to && buffer_line_of(t->buf, t->caret) == line) {
		ui_fill_px(0, y, t->pane_px, h, colour_current_line);
	}
	size_t c0, c1;
	if (selection_columns(t, s, n, line_off, &c0, &c1)) {
		size_t lo = MAX(c0, (size_t)first), hi = MIN(c1, (size_t)last);
		if (lo < hi) {
			int left = x64 + ((int)lo - first) * cell64, right = x64 + ((int)hi - first) * cell64;
			ui_fill_px((left + 32) >> 6, y, ((right + 32) >> 6) - ((left + 32) >> 6), h, colour_selection);
		}
	}
}

/* Over the text: the caret, a thin bar before the character it is on. */
void edit_over(struct text *t, const char *s, size_t n, size_t line, size_t line_off, int first, int last, bool final_row, int x64, int y) {
	if (buffer_line_of(t->buf, t->caret) != line) {
		return;
	}
	size_t col = col_of(s, n, t->caret - line_off);
	/* In the row it is in: at its end only if that is the end of the line. */
	if ((int)col < first || (int)col > last || ((int)col == last && !final_row)) {
		return;
	}
	int x = (x64 + ((int)col - first) * ui_cell64() + 32) >> 6;
	ui_fill_px(x, y, MAX(1, ui_px(2)), ui_px(ui_line_height()), colour_caret);
}

/* --- The mouse --- */

long long text_now_ms(void) {
	struct timespec time;
	clock_gettime(CLOCK_MONOTONIC, &time);
	return (long long)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

/* The byte offset a position in the picture is at. */
static size_t offset_at(struct text *t, int x, int y) {
	int rows = MAX(1, t->rows), row = MIN(MAX((y - t->area_top) / MAX(1, t->line_h), 0), rows - 1);
	size_t line = t->top, total = buffer_lines(t->buf);
	int sub = t->sub, part = 0;
	if (line >= total) {
		line = total - 1; /* the text has got shorter and not been drawn since */
		sub = 0;
	}
	for (;;) {
		int here = text_line_rows(t, line);
		if (sub + row < here) {
			part = sub + row;
			break;
		}
		row -= here - sub;
		sub = 0;
		if (line + 1 >= total) {
			return buffer_length(t->buf);
		}
		line++;
	}
	const char *s;
	size_t n;
	if (!text_line_get(t, line, &s, &n)) {
		return buffer_length(t->buf);
	}
	int px = ui_px(x);
	long across = px <= t->origin_x_px ? 0 : ((long)(px - t->origin_x_px) * 64 + t->cell64 / 2) / MAX(1, t->cell64);
	int rows_of_line = text_wrap_layout(t, s, n);
	size_t col = (t->wrap ? (size_t)text_wrap_starts[MIN(part, rows_of_line - 1)] : (size_t)t->left) + (size_t)across;
	if (t->wrap && part + 1 < rows_of_line) {
		col = MIN(col, (size_t)text_wrap_starts[part + 1]); /* past the end of a row: at its end */
	}
	return buffer_line_start(t->buf, line) + byte_of(s, n, col);
}

void edit_select_word(struct text *t, size_t offset) {
	buffer_word_at(t->buf, offset, &t->anchor, &t->caret);
}

void edit_select_line(struct text *t, size_t offset) {
	size_t line = buffer_line_of(t->buf, offset);
	t->anchor = buffer_line_start(t->buf, line);
	t->caret = line + 1 < buffer_lines(t->buf) ? buffer_line_start(t->buf, line + 1) : buffer_length(t->buf);
}

bool text_button(void *state, int x, int y, unsigned button, bool pressed, unsigned mods) {
	struct text *t = state;
	if (pressed && button == BTN_LEFT && t->prompt != PROMPT_NONE &&
			field_click(&t->field, x, y, (mods & WIN_SHIFT) != 0)) {
		core_redraw(); /* the caret in the bar that finds, replaces or goes to a line */
		return true;
	}
	if (pressed) {
		find_stop(t);
	}
	if (text_rendering(t)) {
		bool took = t->prompt == PROMPT_NONE && mdview_button(t->md, x, y, button, pressed);
		size_t ignored;
		mdview_task_clicked(t->md, &ignored); /* a file is not changed from its page: only the text being edited is */
		return took;
	}
	if (text_live(t) && t->prompt == PROMPT_NONE && t->confirm == CONFIRM_NONE) {
		return textmd_live_button(t, x, y, button, pressed, mods);
	}
	if (pressed && text_preview_split(t) && x > t->last_width / 2) {
		bool took = mdview_button(t->md, x, y, button, pressed);
		size_t task;
		if (mdview_task_clicked(t->md, &task)) {
			textmd_task_toggle(t, task);
		}
		return took;
	}
	if (button != BTN_LEFT) {
		return false;
	}
	if (!pressed) {
		/* Both sides of a split: it may be let go over the other one. */
		if (text_preview_split(t)) {
			mdview_button(t->md, x, y, button, false);
		}
		t->selecting = false;
		return true;
	}
	if (t->hex || t->prompt != PROMPT_NONE || t->confirm != CONFIRM_NONE) {
		return false;
	}
	long long now = text_now_ms();
	bool again = t->click_time != 0 && now - t->click_time < 450;
	if (t->buf == NULL) {
		/* A double click on text turns the viewer into an editor there. */
		t->click_time = again ? 0 : now;
		if (again && edit_enter(t)) {
			size_t at = offset_at(t, x, y);
			t->caret = t->anchor = at;
			core_redraw();
		}
		return true;
	}
	size_t at = offset_at(t, x, y);
	t->clicks = again && at == t->click_at ? MIN(t->clicks + 1, 3) : 1;
	t->click_time = now;
	t->click_at = at;
	if (t->clicks == 2) {
		edit_select_word(t, at);
	} else if (t->clicks == 3) {
		edit_select_line(t, at);
	} else if ((mods & WIN_SHIFT) != 0) {
		t->caret = at;
	} else {
		t->caret = t->anchor = at;
	}
	t->selecting = true;
	t->want_col = -1;
	buffer_break(t->buf);
	core_redraw();
	return true;
}

void text_motion(void *state, int x, int y, unsigned mods) {
	struct text *t = state;
	(void)mods;
	if (text_live(t)) {
		textmd_live_motion(t, x, y);
		return;
	}
	if (text_rendering(t) || (text_preview_split(t) && x > t->last_width / 2)) {
		mdview_motion(t->md, x, y);
		return;
	}
	if (t->buf == NULL) {
		return;
	}
	if (t->selecting) {
		/* Past the top or the bottom the text goes on scrolling. */
		if (y < t->area_top) {
			text_scroll_rows(t, -1);
		} else if (y > t->area_top + t->rows * t->line_h) {
			text_scroll_rows(t, 1);
		}
		t->caret = offset_at(t, x, y);
		core_redraw();
	}
}

/* --- Keys --- */

void edit_run_editor(struct text *t) {
	const char *argv[16];
	size_t used = 0;
	for (; editor_command[used] != NULL && used < 14; used++) {
		argv[used] = editor_command[used];
	}
	argv[used++] = t->path;
	argv[used] = NULL;
	core_spawn((char *const *)argv);
}

bool edit_key(struct text *t, xkb_keysym_t sym, const char *text, unsigned mods) {
	t->notice[0] = '\0';
	bool ctrl = (mods & WIN_CTRL) != 0, shift = (mods & WIN_SHIFT) != 0, alt = (mods & WIN_ALT) != 0;
	if (sym >= XKB_KEY_A && sym <= XKB_KEY_Z) {
		sym += XKB_KEY_a - XKB_KEY_A;
	}
	if (text_live(t) && sym != XKB_KEY_Up && sym != XKB_KEY_Down && sym != XKB_KEY_Page_Up && sym != XKB_KEY_Page_Down) {
		mdview_live_column_reset(t->md);
	}
	if (alt) {
		return true;
	}
	if (ctrl) {
		switch (sym) {
		case XKB_KEY_a:
			select_all(t);
			break;
		case XKB_KEY_c:
		case XKB_KEY_Insert:
			copy_selection(t, false);
			break;
		case XKB_KEY_x:
			copy_selection(t, true);
			break;
		case XKB_KEY_v:
			paste(t);
			break;
		case XKB_KEY_z:
			undo_redo(t, shift);
			break;
		case XKB_KEY_y:
			undo_redo(t, true);
			break;
		case XKB_KEY_s:
			edit_save(t, false);
			break;
		case XKB_KEY_f:
			t->prompt = PROMPT_SEARCH;
			t->search_origin = MIN(t->caret, t->anchor);
			field_set(&t->field, t->needle);
			t->field.selected = 0;
			break;
		case XKB_KEY_h:
			t->prompt = PROMPT_REPLACE;
			field_set(&t->field, t->needle);
			t->field.selected = 0;
			break;
		case XKB_KEY_q:
		case XKB_KEY_w:
			edit_leave(t, true);
			break;
		case XKB_KEY_b:
			if (textmd_is(t)) {
				textmd_wrap_selection(t, "**");
			}
			break;
		case XKB_KEY_i:
			if (textmd_is(t)) {
				textmd_wrap_selection(t, "*");
			}
			break;
		case XKB_KEY_k:
			if (textmd_is(t)) {
				size_t a, b;
				edit_selection(t, &a, &b);
				textmd_make_link(t, "https://", a != b);
			}
			break;
		case XKB_KEY_p:
			if (t->md != NULL && textmd_is(t)) {
				/* The page with the block being edited as it is written, or the source (with the page beside it if
				 * there is room). */
				t->source_mode = !t->source_mode;
				t->preview_rev = (unsigned long)-1; /* the page is made again, the other way */
				if (t->source_mode) {
					mdview_live_off(t->md);
				}
				t->reveal_pending = true;
				say(t->source_mode ? "edit source" : "edit page");
			}
			break;
		case XKB_KEY_Left:
			caret_to(t, buffer_prev_word(t->buf, t->caret), shift);
			break;
		case XKB_KEY_Right:
			caret_to(t, buffer_next_word(t->buf, t->caret), shift);
			break;
		case XKB_KEY_BackSpace:
			backspace(t, true);
			break;
		case XKB_KEY_Delete:
			delete_forward(t, true);
			break;
		case XKB_KEY_Home:
			caret_to(t, 0, shift);
			break;
		case XKB_KEY_End:
			caret_to(t, buffer_length(t->buf), shift);
			break;
		default:
			break;
		}
		core_redraw();
		return true;
	}
	switch (sym) {
	case XKB_KEY_Escape:
		if (t->needle[0] != '\0') {
			t->needle[0] = '\0';
			t->matched = false;
		} else {
			edit_leave(t, false);
		}
		break;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		edit_newline(t);
		break;
	case XKB_KEY_Tab:
		tab_key(t, false);
		break;
	case XKB_KEY_ISO_Left_Tab:
		tab_key(t, true);
		break;
	case XKB_KEY_BackSpace:
		backspace(t, false);
		break;
	case XKB_KEY_Delete:
		delete_forward(t, false);
		break;
	case XKB_KEY_Left: {
		size_t from, to;
		edit_selection(t, &from, &to);
		caret_to(t, !shift && from != to ? from : buffer_prev_char(t->buf, t->caret), shift);
		break;
	}
	case XKB_KEY_Right: {
		size_t from, to;
		edit_selection(t, &from, &to);
		caret_to(t, !shift && from != to ? to : buffer_next_char(t->buf, t->caret), shift);
		break;
	}
	case XKB_KEY_Up:
		if (text_live(t)) {
			textmd_live_vertical(t, -1, 0, shift);
			break;
		}
		caret_vertical(t, -1, shift);
		break;
	case XKB_KEY_Down:
		if (text_live(t)) {
			textmd_live_vertical(t, 1, 0, shift);
			break;
		}
		caret_vertical(t, 1, shift);
		break;
	case XKB_KEY_Page_Up:
		if (text_live(t)) {
			textmd_live_vertical(t, -1, MAX(40, (t->last_height - status_height) * 9 / 10), shift);
			break;
		}
		caret_vertical(t, -MAX(1, t->rows - 1), shift);
		break;
	case XKB_KEY_Page_Down:
		if (text_live(t)) {
			textmd_live_vertical(t, 1, MAX(40, (t->last_height - status_height) * 9 / 10), shift);
			break;
		}
		caret_vertical(t, MAX(1, t->rows - 1), shift);
		break;
	case XKB_KEY_Home:
		if (text_live(t)) {
			textmd_live_row_edge(t, false, shift);
			break;
		}
		caret_to(t, line_home(t, true), shift);
		break;
	case XKB_KEY_End: {
		if (text_live(t)) {
			textmd_live_row_edge(t, true, shift);
			break;
		}
		size_t start, length;
		caret_line(t, t->caret, &start, &length);
		caret_to(t, start + length, shift);
		break;
	}
	case XKB_KEY_F3:
		if (!t->matched) {
			size_t from, to;
			edit_selection(t, &from, &to);
			t->search_origin = shift ? from : to;
		}
		edit_search(t, shift);
		break;
	default:
		if (text[0] != '\0' && (unsigned char)text[0] >= 0x20 && text[0] != 0x7f) {
			edit_insert(t, text, strlen(text));
		}
		break;
	}
	core_redraw();
	return true;
}

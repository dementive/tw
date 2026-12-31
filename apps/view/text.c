/*
 * Text and, for what is not text, bytes: a file read as it is wanted and
 * shown a screenful at a time. It is read with pread, never mapped: a mapped
 * file that another program makes shorter ends the viewer (SIGBUS) at the
 * next byte read past its new end, and with pread that is only a short read.
 * A change in the file (its size, its time, a new file of the same name) is
 * looked for at each key and each scroll, and the file is read again. A line is found only when it is scrolled to (the
 * first 64 MB at once), so a log of a gigabyte opens as fast as a small file;
 * colours come from highlight.c, and are not worked out for the lines that
 * are not on the screen. Pressing `e` turns it into an editor for what fits
 * in memory (apps/common/buffer.c holds the text): the same drawing, with a
 * caret, a selection, and the changes made to the text, not to the file, until
 * they are saved.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "say.h"
#include "text_parts.h"

/* --- What is there, from the file or from the editor ---------------------------------------------------- */

size_t text_lines(const struct text *t) {
	return t->buf != NULL ? buffer_lines(t->buf) : t->line_count;
}

static size_t data_size(const struct text *t) {
	return t->buf != NULL ? buffer_length(t->buf) : t->size;
}

/* Where a line begins, in bytes. */
static size_t line_offset(const struct text *t, size_t line) {
	if (t->buf != NULL) {
		return buffer_line_start(t->buf, line);
	}
	return line < t->line_count ? t->lines[line] : t->size;
}

/* The size of the text: the sizes Ctrl+plus and Ctrl+minus go through, or the wheel with Ctrl; kept
 * from one file to the next, so that flipping through a folder does not set it back. */
static const int font_steps[] = {6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 20, 22, 24, 28, 32, 36, 40, 48, 56, 64};
static int font_step = -1;

int text_font(void) {
	if (font_step < 0) {
		font_step = 0;
		for (size_t i = 0; i < sizeof(font_steps) / sizeof(font_steps[0]); i++) {
			if (font_steps[i] <= code_size) {
				font_step = (int)i;
			}
		}
	}
	return font_steps[font_step];
}

/* Is a page being shown (a Markdown file, not its source, not being edited)? */
bool text_rendering(const struct text *t) {
	return t->md != NULL && !t->show_source && t->buf == NULL;
}

/* A Markdown file being edited with the page beside the text, or instead of it. */
bool text_preview_split(const struct text *t) {
	return t->buf != NULL && t->md != NULL && t->source_mode && t->last_width >= md_split_min;
}


/* A Markdown file being edited on its page: every block as the page but the one the caret is in, which is its text. */
bool text_live(const struct text *t) {
	return t->buf != NULL && t->md != NULL && !t->source_mode && textmd_is(t);
}

struct text *text_paste_target;

/* --- Lines ---------------------------------------------------------------------------------------- */

/* Reads up to `length` bytes at `offset`; fewer at the end of the file. */
size_t text_read(const struct text *t, size_t offset, void *out, size_t length) {
	size_t done = 0;
	while (t->fd >= 0 && done < length) {
		ssize_t got = pread(t->fd, (char *)out + done, length - done, (off_t)(offset + done));
		if (got < 0 && errno == EINTR) {
			continue;
		}
		if (got <= 0) {
			break;
		}
		done += (size_t)got;
	}
	return done;
}

/* Splits the next piece of the file into lines. `chunk` has room for one. */
void text_scan_chunk(struct text *t, char *chunk) {
	size_t want = MIN(t->size - MIN(t->scanned, t->size), (size_t)scan_chunk_size);
	size_t got = text_read(t, t->scanned, chunk, want);
	const char *at = chunk, *end = chunk + got;
	while (at < end) {
		const char *newline = memchr(at, '\n', (size_t)(end - at));
		if (newline == NULL) {
			break;
		}
		size_t start = t->scanned + (size_t)(newline - chunk) + 1;
		if (start < t->size) {
			if (t->line_count == t->line_room) {
				size_t room = t->line_room == 0 ? 1024 : t->line_room * 2;
				size_t *grown = realloc(t->lines, room * sizeof(*grown));
				if (grown == NULL) {
					t->complete = true;
					return;
				}
				t->lines = grown;
				t->line_room = room;
			}
			t->lines[t->line_count++] = start;
		}
		at = newline + 1;
	}
	t->scanned += got;
	if (got < want) {
		t->shrunk = true; /* the file is shorter than it was: what is known is all there is */
		t->size = t->scanned;
	}
	if (got < want || t->scanned >= t->size) {
		t->complete = true;
	}
}

/* Splits more of the file into lines: up to `target` lines known, and the end
 * of the last of them. */
void text_scan_to(struct text *t, size_t target_lines, size_t target_bytes) {
	char *chunk = NULL;
	while (!t->complete && (t->line_count < target_lines + 2 || t->scanned < target_bytes)) {
		if (chunk == NULL && (chunk = malloc(scan_chunk_size)) == NULL) {
			t->complete = true;
			break;
		}
		text_scan_chunk(t, chunk);
	}
	free(chunk);
}

static void text_need_line(struct text *t, size_t line) {
	if (t->buf == NULL) {
		text_scan_to(t, line, 0);
	}
}

/* The bytes of a line, without its line break. False beyond the last. */
bool text_line_get(struct text *t, size_t line, const char **at, size_t *length) {
	if (t->buf != NULL) {
		if (line >= buffer_lines(t->buf)) {
			return false;
		}
		*at = buffer_line(t->buf, line, length);
		return true;
	}
	text_need_line(t, line);
	if (line >= t->line_count) {
		return false;
	}
	size_t start = t->lines[line];
	size_t end = line + 1 < t->line_count ? t->lines[line + 1] : t->size;
	size_t take = MIN(end > start ? end - start : 0, (size_t)line_max + 2);
	/* A copy, in one of a few places taken in turn: what is returned is good until
	 * the line after the next but one is asked for. */
	unsigned slot = t->ring_next++ % 3;
	if (t->ring_cap[slot] < take + 1) {
		size_t cap = MAX(take + 1, (size_t)256);
		char *grown = realloc(t->ring[slot], cap);
		if (grown == NULL) {
			return false;
		}
		t->ring[slot] = grown;
		t->ring_cap[slot] = cap;
	}
	char *copy = t->ring[slot];
	size_t got = text_read(t, start, copy, take);
	if (got < take) {
		t->shrunk = true;
	}
	if (got > 0 && copy[got - 1] == '\n') {
		got--;
	}
	if (got > 0 && copy[got - 1] == '\r') {
		got--;
	}
	*at = copy;
	*length = MIN(got, (size_t)line_max);
	return true;
}

/* What is open at the start of `line`, for highlighting. */
static uint8_t state_at(struct text *t, size_t line) {
	if (!t->highlight) {
		return 0;
	}
	text_need_line(t, line);
	if (line >= text_lines(t)) {
		return 0;
	}
	while (t->states_done <= line) {
		size_t from = t->states_done - 1;
		const char *at;
		size_t length;
		if (!text_line_get(t, from, &at, &length)) {
			return 0;
		}
		if (t->states_cap <= t->states_done) {
			size_t cap = t->states_cap * 2;
			uint8_t *grown = realloc(t->states, cap);
			if (grown == NULL) {
				return 0;
			}
			t->states = grown;
			t->states_cap = cap;
		}
		t->states[t->states_done] = lang_line(t->lang, t->states[from], at, MIN(length, (size_t)line_max), NULL);
		t->states_done++;
	}
	return t->states[line];
}

/* --- Opening ------------------------------------------------------------------------------------------ */

static int score(const char *path, const char *mime, const unsigned char *head, size_t head_length) {
	(void)path;
	(void)mime;
	(void)head;
	(void)head_length;
	/* Text where it looks like text, and a hex dump of the rest: the last
	 * resort for any file, so it scores a little for everything. */
	return 1 + (head_length > 0 && memchr(head, 0, head_length) == NULL ? 20 : 0);
}

static bool utf8_valid(const unsigned char *s, size_t n) {
	for (size_t i = 0; i < n;) {
		unsigned char c = s[i];
		size_t more = c < 0x80 ? 0 : c >= 0xf0 && c < 0xf8 ? 3 : c >= 0xe0 ? 2 : c >= 0xc2 && c < 0xe0 ? 1 : 99;
		if (c >= 0xf8 || more == 99) {
			return false;
		}
		if (i + more >= n && more > 0) {
			return true; /* cut by the end of what was looked at */
		}
		for (size_t k = 1; k <= more; k++) {
			if ((s[i + k] & 0xc0) != 0x80) {
				return false;
			}
		}
		i += more + 1;
	}
	return true;
}

static void text_close(void *state);

/* Reads the file named in `t->path`: maps it, looks at what it is, splits the first of it into lines. */
static bool text_load(struct text *t, char *error, size_t error_length) {
	const char *path = t->path;
	struct stat info;
	/* (Not waiting, should it have become a pipe.) */
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0 || fstat(fd, &info) != 0) {
		snprintf(error, error_length, "Cannot read it: %s", strerror(errno));
		if (fd >= 0) {
			close(fd);
		}
		return false;
	}
	if (S_ISDIR(info.st_mode)) {
		snprintf(error, error_length, "This is a folder");
		close(fd);
		return false;
	}
	if (!S_ISREG(info.st_mode)) {
		snprintf(error, error_length, "This is not a regular file");
		close(fd);
		return false;
	}
	t->fd = fd;
	t->size = (size_t)info.st_size;
	t->ino = info.st_ino;
	t->disk_time = info.st_mtim;
	t->disk_size = info.st_size;
	t->shrunk = false;
	size_t head = MIN(t->size, (size_t)65536);
	unsigned char *head_bytes = malloc(head + 1);
	if (head_bytes == NULL) {
		snprintf(error, error_length, "Out of memory");
		return false;
	}
	head = text_read(t, 0, head_bytes, head);
	const unsigned char *bytes = head_bytes;
	if (head >= 3 && memcmp(bytes, "\xef\xbb\xbf", 3) == 0) {
		t->bom = 3;
	}
	/* Bytes, not text, if there is a NUL (a 16-bit text has them) or the
	 * characters are not UTF-8 for the most part. */
	t->hex = head > 0 && memchr(bytes, 0, head) != NULL;
	t->valid_utf8 = head == 0 || utf8_valid(bytes, head);
	if (!t->valid_utf8) {
		size_t bad = 0;
		for (size_t i = 0; i < head; i++) {
			bad += bytes[i] < 0x09 || (bytes[i] > 0x0d && bytes[i] < 0x20) || bytes[i] == 0x7f;
		}
		t->hex = t->hex || bad * 100 > head;
	}
	size_t crlf = 0, lf = 0;
	for (size_t i = t->bom; i < head && !t->hex; i++) {
		if (bytes[i] == '\n') {
			if (i > 0 && bytes[i - 1] == '\r') {
				crlf++;
			} else {
				lf++;
			}
		}
	}
	t->crlf = crlf > lf;
	t->mixed_endings = crlf > 0 && lf > 0;
	t->wrap = false;
	t->numbers = true;
	if (!t->hex) {
		t->lang = lang_find(path, (const char *)head_bytes, head);
		t->highlight = t->lang != NULL && t->size <= highlight_max;
		t->wrap = t->lang != NULL && strcmp(lang_name(t->lang), "Markdown") == 0;
		t->lines = malloc(1024 * sizeof(*t->lines));
		t->line_room = 1024;
		t->states = calloc(1024, 1);
		t->states_cap = 1024;
		if (t->lines == NULL || t->states == NULL) {
			snprintf(error, error_length, "Out of memory");
			free(head_bytes);
			return false;
		}
		if (t->size > 0) {
			t->lines[0] = t->bom;
			t->line_count = 1;
		}
		t->scanned = t->bom;
		t->complete = t->size == 0;
		t->states_done = 1;
		text_scan_to(t, 0, MIN(t->size, (size_t)index_eager));
	}
	textmd_attach(t);
	free(head_bytes);
	t->match = 0;
	return true;
}

static void *text_open(const char *path, char *error, size_t error_length) {
	struct text *t = calloc(1, sizeof(*t));
	if (t == NULL) {
		return NULL;
	}
	t->path = strdup(path);
	t->want_col = -1;
	t->fd = -1;
	if (t->path == NULL || !text_load(t, error, error_length)) {
		text_close(t);
		return NULL;
	}
	return t;
}

static void text_close(void *state) {
	struct text *t = state;
	if (t->fd >= 0) {
		close(t->fd);
	}
	mdview_close(t->md);
	free(t->md_text);
	for (int i = 0; i < 3; i++) {
		free(t->ring[i]);
	}
	if (t->buf != NULL) {
		if (buffer_modified(t->buf)) {
			edit_recover(t);
		}
		buffer_free(t->buf);
	}
	if (text_paste_target == t) {
		text_paste_target = NULL;
	}
	free(t->lines);
	free(t->states);
	free(t->path);
	free(t);
}

/* Reads the file again, as it is on disk, keeping what the person had set. */
void text_remap(struct text *t) {
	find_stop(t); /* what it had got to is of the file as it was */
	bool wrap = t->wrap, numbers = t->numbers;
	size_t top = t->top;
	if (t->fd >= 0) {
		close(t->fd);
	}
	free(t->lines);
	free(t->states);
	t->fd = -1;
	t->hex = false;
	t->matched = false;
	t->shrunk = false;
	t->lines = NULL;
	t->states = NULL;
	t->size = t->line_count = t->line_room = t->scanned = t->states_done = t->states_cap = t->bom = 0;
	t->complete = false;
	char error[160];
	if (!text_load(t, error, sizeof(error))) {
		t->complete = true;
		snprintf(t->notice, sizeof(t->notice), "%s", error);
		/* What could not be read, so that another in its place is seen. */
		struct stat info = {0};
		stat(t->path, &info);
		t->ino = info.st_ino;
		t->disk_time = info.st_mtim;
		t->disk_size = info.st_size;
	} else {
		t->notice[0] = '\0';
	}
	t->wrap = wrap;
	t->numbers = numbers;
	if (!t->hex) {
		text_need_line(t, top);
	}
	size_t rows = text_total_rows(t);
	t->top = MIN(top, rows > 0 ? rows - 1 : 0);
	t->sub = 0;
}

/* The file has been changed, made shorter or put in place of by another since it was read? Then it
 * is read again, here and where the person was. Asked at each key and scroll, never on a timer. */
static void text_refresh(struct text *t) {
	if (t->buf != NULL) {
		return;
	}
	struct stat now;
	bool gone = stat(t->path, &now) != 0;
	bool same = !gone && now.st_ino == t->ino && now.st_size == t->disk_size &&
		now.st_mtim.tv_sec == t->disk_time.tv_sec && now.st_mtim.tv_nsec == t->disk_time.tv_nsec;
	/* One that could not be read is tried again once something else is there. */
	if (t->fd < 0 ? gone || same : same && !t->shrunk) {
		return;
	}
	text_remap(t);
	say("reloaded");
	if (t->notice[0] == '\0') {
		snprintf(t->notice, sizeof(t->notice), "The file changed: shown again");
	}
	core_redraw();
}

/* --- Rows ------------------------------------------------------------------------------------------------ */

/* How many columns a line takes, tabs going to the next stop. */
size_t text_columns(const char *s, size_t n) {
	size_t col = 0;
	for (size_t i = 0; i < n;) {
		unsigned char c = (unsigned char)s[i];
		if (c == '\t') {
			col += tab_width - col % tab_width;
			i++;
		} else {
			col++;
			i++;
			while (i < n && ((unsigned char)s[i] & 0xc0) == 0x80) {
				i++;
			}
		}
	}
	return col;
}

/* Where the rows of a wrapped line begin, in columns: after a space where there is one within reach, else where
 * the row is full. Fills text_wrap_starts (one row, at 0, if it does not wrap) and returns how many rows there are.
 * What is in text_wrap_starts is good until the next call. */
int *text_wrap_starts;
static size_t wrap_room;

int text_wrap_layout(const struct text *t, const char *s, size_t n) {
	n = MIN(n, (size_t)line_max);
	if (wrap_room < n + 2) {
		int *bigger = realloc(text_wrap_starts, (n + 64) * sizeof(*bigger));
		if (bigger == NULL) {
			if (text_wrap_starts != NULL) {
				text_wrap_starts[0] = 0;
			}
			return 1;
		}
		text_wrap_starts = bigger;
		wrap_room = n + 64;
	}
	text_wrap_starts[0] = 0;
	if (t->hex || !t->wrap || t->cols <= 0) {
		return 1;
	}
	int rows = 1, row_start = 0, last_break = -1, col = 0;
	for (size_t i = 0; i < n;) {
		unsigned char c = (unsigned char)s[i];
		int width = 1;
		size_t length = 1;
		if (c == '\t') {
			width = tab_width - col % tab_width;
		} else {
			while (i + length < n && ((unsigned char)s[i + length] & 0xc0) == 0x80) {
				length++;
			}
		}
		if (col + width > row_start + t->cols) {
			if (c == ' ') {
				/* a space that does not fit stays at the end of its row */
				row_start = col + width;
				text_wrap_starts[rows++] = row_start;
				last_break = -1;
				col += width;
				i += length;
				continue;
			}
			int next = last_break > row_start ? last_break : col;
			if (next > row_start) {
				text_wrap_starts[rows++] = next;
				row_start = next;
			}
			last_break = -1;
		}
		if (c == ' ') {
			last_break = col + width;
		}
		col += width;
		i += length;
	}
	return rows;
}

/* The row of a wrapped line a column is in (by text_wrap_starts, of `rows` rows). */
int text_wrap_row_of(int rows, size_t col) {
	int part = rows - 1;
	while (part > 0 && (size_t)text_wrap_starts[part] > col) {
		part--;
	}
	return part;
}

/* The rows a line takes: one, unless it wraps. */
int text_line_rows(struct text *t, size_t line) {
	if (t->hex || !t->wrap || t->cols <= 0) {
		return 1;
	}
	const char *s;
	size_t n;
	if (!text_line_get(t, line, &s, &n)) {
		return 1;
	}
	return text_wrap_layout(t, s, n);
}

size_t text_total_rows(struct text *t) {
	if (t->hex) {
		return (t->size + hex_per_row - 1) / hex_per_row;
	}
	return text_lines(t);
}

static bool more_rows(struct text *t, size_t line) {
	if (t->hex) {
		return line < text_total_rows(t);
	}
	text_need_line(t, line);
	return line < text_lines(t);
}

/* Scrolls by rows, down for positive. */
void text_scroll_rows(struct text *t, long rows) {
	for (; rows > 0; rows--) {
		if (t->sub + 1 < text_line_rows(t, t->top)) {
			t->sub++;
		} else if (more_rows(t, t->top + 1)) {
			t->top++;
			t->sub = 0;
		} else {
			break;
		}
	}
	for (; rows < 0; rows++) {
		if (t->sub > 0) {
			t->sub--;
		} else if (t->top > 0) {
			t->top--;
			t->sub = text_line_rows(t, t->top) - 1;
		} else {
			break;
		}
	}
}


/* --- Drawing ------------------------------------------------------------------------------------------------ */

static int digits_of(size_t n) {
	int digits = 1;
	while (n >= 10) {
		n /= 10;
		digits++;
	}
	return digits;
}

/* Where each match of the needle is in a line: marks the bytes. */
bool text_needle_fold(const struct text *t) {
	for (const char *c = t->needle; *c != '\0'; c++) {
		if (isupper((unsigned char)*c)) {
			return false; /* a capital in what is looked for: exact */
		}
	}
	return true;
}

/* `line_off` is where the line is in the text, to tell which match is the current one. */
static void mark_matches(const struct text *t, const char *s, size_t n, size_t line_off, uint8_t *marks) {
	size_t length = strlen(t->needle);
	bool fold = text_needle_fold(t);
	memset(marks, 0, n);
	for (size_t i = 0; length > 0 && i + length <= n; i++) {
		size_t k = 0;
		while (k < length && (fold ? tolower((unsigned char)s[i + k]) == (unsigned char)t->needle[k] :
				s[i + k] == t->needle[k])) {
			k++;
		}
		if (k == length) {
			bool current = t->matched && line_off + i == t->match;
			memset(marks + i, current ? 2 : 1, length);
			i += length - 1;
		}
	}
}

static void draw_text_row(struct text *t, struct cell *cells, size_t cell_count, const uint8_t *marks, const char *s,
		int first_col, int last_col, int x64, int y) {
	(void)t;
	int cell64 = ui_cell64();
	int end_col = MIN((int)cell_count, last_col);
	/* The backgrounds of matches first. */
	for (int c = first_col; marks != NULL && c < end_col;) {
		if (cells[c].byte != NO_BYTE && marks[cells[c].byte] != 0) {
			uint8_t kind = marks[cells[c].byte];
			int stop = c + 1;
			while (stop < end_col && cells[stop].byte != NO_BYTE && marks[cells[stop].byte] == kind) {
				stop++;
			}
			int left = x64 + (c - first_col) * cell64, right = x64 + (stop - first_col) * cell64;
			ui_fill_px((left + 32) >> 6, y, ((right + 32) >> 6) - ((left + 32) >> 6), ui_px(ui_line_height()),
				kind == 2 ? colour_match_now : colour_match);
			c = stop;
		} else {
			c++;
		}
	}
	for (int c = first_col; c < end_col;) {
		if (cells[c].byte == NO_BYTE) {
			c++;
			continue;
		}
		uint8_t class = cells[c].class;
		int stop = c + 1;
		while (stop < end_col && cells[stop].byte != NO_BYTE && cells[stop].class == class) {
			stop++;
		}
		size_t from = cells[c].byte;
		size_t to = stop < (int)cell_count && cells[stop].byte != NO_BYTE ? cells[stop].byte :
			cells[stop - 1].byte + cells[stop - 1].length;
		ui_run_px((x64 + (c - first_col) * cell64 + 32) >> 6, y, s + from, to - from, token_colour[class]);
		c = stop;
	}
}

/* The line as cells, tabs spread out; returns how many. */
static size_t cells_make(struct text *t, const char *s, size_t n, const uint8_t *classes, struct cell **cells,
		size_t *room) {
	size_t need = n * tab_width + 1;
	if (*room < need) {
		struct cell *grown = realloc(*cells, need * sizeof(**cells));
		if (grown == NULL) {
			return 0;
		}
		*cells = grown;
		*room = need;
	}
	(void)t;
	size_t count = 0;
	for (size_t i = 0; i < n;) {
		unsigned char c = (unsigned char)s[i];
		if (c == '\t') {
			size_t stop = tab_width - count % tab_width;
			for (size_t k = 0; k < stop; k++) {
				(*cells)[count++] = (struct cell){NO_BYTE, 1, 0};
			}
			i++;
			continue;
		}
		size_t length = 1;
		while (i + length < n && ((unsigned char)s[i + length] & 0xc0) == 0x80 && length < 4) {
			length++;
		}
		(*cells)[count++] = (struct cell){(uint32_t)i, (uint8_t)length, classes != NULL ? classes[i] : 0};
		i += length;
	}
	return count;
}

static void draw_hex_row(struct text *t, size_t row, int x64, int y) {
	size_t offset = row * hex_per_row;
	char hex[80], ascii[hex_per_row + 1];
	int used = snprintf(hex, sizeof(hex), "%08zx  ", offset);
	int cell64 = ui_cell64();
	ui_run_px((x64 + 32) >> 6, y, hex, (size_t)used, colour_dim);
	used = 0;
	unsigned char row_bytes[hex_per_row];
	size_t have = text_read(t, offset, row_bytes, hex_per_row);
	for (int i = 0; i < (int)hex_per_row; i++) {
		if ((size_t)i < have) {
			unsigned char c = row_bytes[i];
			used += snprintf(hex + used, sizeof(hex) - (size_t)used, "%02x ", c);
			ascii[i] = c >= 0x20 && c < 0x7f ? (char)c : '.';
		} else {
			used += snprintf(hex + used, sizeof(hex) - (size_t)used, "   ");
			ascii[i] = ' ';
		}
		if (i == 7) {
			used += snprintf(hex + used, sizeof(hex) - (size_t)used, " ");
		}
	}
	ascii[hex_per_row] = '\0';
	ui_run_px((x64 + 10 * cell64 + 32) >> 6, y, hex, (size_t)used, colour_text);
	ui_run_px((x64 + (10 + 50) * cell64 + 32) >> 6, y, ascii, hex_per_row, token_colour[C_STRING]);
}

static void status_line(struct text *t, int width, int height, size_t top_byte) {
	int status_y = ui_px(height - status_height);
	ui_fill_px(0, status_y, ui_canvas()->width, ui_px(status_height), colour_panel);
	ui_font(font_size);
	if (t->confirm != CONFIRM_NONE) {
		char text[200];
		edit_status(t, text, sizeof(text));
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, text, width - 2 * padding,
			colour_accent);
	} else if (t->prompt != PROMPT_NONE) {
		const char *label = t->prompt == PROMPT_SEARCH ? (t->buf != NULL ? "Find: " : "/") :
			t->prompt == PROMPT_REPLACE ? "Replace: " : t->prompt == PROMPT_REPLACE_WITH ? "With: " : "Go to line: ";
		int label_width = ui_text_width(label, strlen(label));
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, label, 200, colour_accent);
		field_draw(&t->field, padding + label_width, height - status_height, width - 2 * padding - label_width,
			status_height, colour_panel, colour_text, colour_accent);
	} else if (t->buf != NULL) {
		char text[200];
		edit_status(t, text, sizeof(text));
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, text, width - 2 * padding,
			t->notice[0] != '\0' ? colour_accent : colour_dim);
	} else if (t->work != WORK_NONE) {
		char text[200];
		find_status(t, text, sizeof(text));
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, text, width - 2 * padding,
			colour_accent);
	} else if (t->notice[0] != '\0') {
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, t->notice,
			width - 2 * padding, colour_accent);
	} else if (text_rendering(t)) {
		char text[200], zoom[24] = "";
		if (text_font() != code_size) {
			snprintf(zoom, sizeof(zoom), "   zoom %d%%", text_font() * 100 / code_size);
		}
		snprintf(text, sizeof(text), "Markdown   %d%%%s   e: edit   s: source%s", mdview_percent(t->md), zoom,
			t->needle[0] != '\0' ? "   n/N: next/previous match" : "");
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, text, width - 2 * padding,
			colour_dim);
	} else {
		char text[200];
		size_t row_now = t->top + 1;
		int percent = data_size(t) > 0 ? (int)((double)top_byte * 100 / (double)data_size(t)) : 0;
		if (t->hex) {
			snprintf(text, sizeof(text), "Bytes   offset %zx of %zx   %d%%", top_byte, t->size, percent);
		} else {
			char total[32];
			snprintf(total, sizeof(total), t->complete ? "%zu" : "%zu+", text_lines(t));
			char zoom[24] = "";
			if (text_font() != code_size) {
				snprintf(zoom, sizeof(zoom), "   zoom %d%%", text_font() * 100 / code_size);
			}
			snprintf(text, sizeof(text), "%s   line %zu of %s   %d%%%s%s%s", lang_name(t->lang), row_now, total, percent,
				t->wrap ? "   wrap" : "", zoom, t->needle[0] != '\0' ? "   n/N: next/previous match" : "");
		}
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, text, width - 2 * padding,
			colour_dim);
	}
}


static void text_paint(void *state, int width, int height) {
	struct text *t = state;
	int status_width = width;
	t->last_width = width;
	t->last_height = height;
	if (text_live(t)) {
		textmd_live_sync(t); /* which turns to the source if there can be no page */
	}
	bool split = text_preview_split(t);
	if (text_live(t)) {
		mdview_paint(t->md, 0, 0, width, height - status_height, text_font() * 100 / code_size);
		if (t->reveal_pending) {
			t->reveal_pending = false;
			mdview_live_reveal(t->md);
		}
		status_line(t, width, height, 0);
		return;
	}
	if (split) {
		textmd_preview_sync(t);
		width = width / 2;
	}
	if (text_rendering(t)) {
		ui_font(text_font());
		t->area_top = 0;
		mdview_paint(t->md, 0, 0, width, height - status_height, text_font() * 100 / code_size);
		status_line(t, width, height, 0);
		return;
	}
	static struct cell *cells;
	static size_t cell_room;
	static uint8_t *classes, *marks;
	static size_t class_room;
	ui_font(text_font());
	t->pane_px = ui_px(width);
	int line_h = ui_line_height();
	int cell64 = ui_cell64();
	int area_top = padding / 2, area_height = height - status_height - area_top;
	t->rows = MAX(1, area_height / line_h);
	/* The gutter of line numbers: as wide as the last line known needs. */
	int number_digits = t->hex ? 0 : MAX(3, digits_of(text_lines(t)));
	int gutter_px = t->numbers && !t->hex ? (number_digits * cell64 + 32) / 64 + ui_px(gutter_gap) : 0;
	int left_px = ui_px(padding) + gutter_px;
	int right_px = ui_px(width) - ui_px(padding) - ui_px(scrollbar_width);
	t->cols = MAX(1, (int)(((long)(right_px - left_px) * 64) / cell64));
	if (t->hex) {
		t->cols = hex_per_row;
	}
	int y0 = ui_px(area_top);
	t->area_top = area_top;
	t->line_h = line_h;
	t->cell64 = cell64;
	t->origin_x_px = left_px;
	if (t->reveal_pending && t->buf != NULL) {
		t->reveal_pending = false;
		edit_reveal(t);
	}
	/* The line the cursor is on is not tracked: only the lines are drawn. */
	size_t line = t->top;
	int sub = t->sub;
	int row = 0;
	while (row < t->rows) {
		int y = y0 + ui_px(row * line_h);
		if (t->hex) {
			if (!more_rows(t, line)) {
				break;
			}
			draw_hex_row(t, line, left_px * 64, y);
			line++;
			row++;
			continue;
		}
		const char *s;
		size_t n;
		/* The colours' state first: working it out reads other lines, and the copy of this one is made after. */
		uint8_t line_state = t->highlight ? state_at(t, line) : 0;
		if (!text_line_get(t, line, &s, &n)) {
			break;
		}
		size_t shown = MIN(n, (size_t)line_max);
		if (class_room < shown + 1) {
			class_room = shown + 1;
			classes = realloc(classes, class_room);
			marks = realloc(marks, class_room);
			if (classes == NULL || marks == NULL) {
				return;
			}
		}
		if (t->highlight) {
			lang_line(t->lang, line_state, s, shown, classes);
		} else {
			memset(classes, 0, shown);
		}
		size_t cell_count = cells_make(t, s, shown, classes, &cells, &cell_room);
		bool has_marks = t->needle[0] != '\0';
		if (has_marks) {
			mark_matches(t, s, shown, line_offset(t, line), marks);
		}
		int rows_here = text_wrap_layout(t, s, shown);
		for (int part = line == t->top ? sub : 0; part < rows_here && row < t->rows; part++, row++) {
			y = y0 + ui_px(row * line_h);
			if (t->numbers && part == 0) {
				char number[24];
				int used = snprintf(number, sizeof(number), "%*zu", number_digits, line + 1);
				ui_run_px(ui_px(padding), y, number, (size_t)used, colour_dim);
			}
			int first = t->wrap ? text_wrap_starts[part] : t->left;
			int last = t->wrap ? (part + 1 < rows_here ? text_wrap_starts[part + 1] : (int)cell_count + 1) : first + t->cols;
			bool final_row = part + 1 >= rows_here;
			if (t->buf != NULL) {
				edit_under(t, s, shown, line, line_offset(t, line), first, last, left_px * 64, y);
			}
			draw_text_row(t, cells, cell_count, has_marks ? marks : NULL, s, first, last, left_px * 64, y);
			if (t->buf != NULL) {
				edit_over(t, s, shown, line, line_offset(t, line), first, last, final_row || !t->wrap, left_px * 64, y);
			}
		}
		line++;
	}
	/* The scrollbar: where the top of the file shown is in the whole of it. */
	size_t top_byte = t->hex ? t->top * hex_per_row : (t->top < text_lines(t) ? line_offset(t, t->top) : 0);
	if (data_size(t) > 0 && (t->hex ? text_total_rows(t) : text_lines(t)) > (size_t)t->rows) {
		int bar_height = ui_px(area_height);
		int thumb = MAX(ui_px(24), (int)((double)bar_height * t->rows /
			(double)(t->hex ? text_total_rows(t) : (t->complete || t->buf != NULL ? text_lines(t) : text_lines(t) + t->rows))));
		int at = (int)((double)(bar_height - thumb) * (double)top_byte / (double)data_size(t));
		ui_fill_px(ui_px(width - scrollbar_width - 2), y0 + at, ui_px(scrollbar_width), thumb, colour_line);
	}
	if (split) {
		ui_fill(width, 0, 1, height - status_height, colour_line);
		mdview_paint(t->md, width + 1, 0, status_width - width - 1, height - status_height, text_font() * 100 / code_size);
		font_use(0);
	}
	status_line(t, status_width, height, top_byte);
}

/* --- Input -------------------------------------------------------------------------------------------------------- */

/* `s`: the page of a Markdown file, or its source, in the same place. */
static void show_source_toggle(struct text *t) {
	if (!t->show_source) {
		size_t line = textmd_line_of(t, mdview_source_at_top(t->md));
		text_need_line(t, line);
		t->top = MIN(line, t->line_count > 0 ? t->line_count - 1 : 0);
		t->sub = 0;
		t->show_source = true;
		say("markdown source");
	} else {
		mdview_show_source(t->md, textmd_offset_of_line(t, t->top));
		t->show_source = false;
		say("markdown page");
	}
	core_redraw();
}

static void zoom_text(struct text *t, int by) {
	int before = font_step;
	text_font();
	if (by == 0) {
		font_step = 0;
		for (size_t i = 0; i < sizeof(font_steps) / sizeof(font_steps[0]); i++) {
			if (font_steps[i] <= code_size) {
				font_step = (int)i;
			}
		}
	} else {
		font_step = MIN(MAX(font_step + by, 0), (int)(sizeof(font_steps) / sizeof(font_steps[0])) - 1);
	}
	if (font_step != before) {
		say("text zoom %d", font_steps[font_step]);
		t->reveal_pending = true;
		t->sub = 0;
	}
	core_redraw();
}

/* Ctrl+plus, Ctrl+minus, Ctrl+0: false for any other key. */
static bool zoom_key(struct text *t, xkb_keysym_t sym) {
	switch (sym) {
	case XKB_KEY_plus:
	case XKB_KEY_equal:
	case XKB_KEY_KP_Add:
		zoom_text(t, 1);
		return true;
	case XKB_KEY_minus:
	case XKB_KEY_KP_Subtract:
		zoom_text(t, -1);
		return true;
	case XKB_KEY_0:
	case XKB_KEY_KP_0:
		zoom_text(t, 0);
		return true;
	default:
		return false;
	}
}


static bool modifier_key(xkb_keysym_t sym) {
	return (sym >= XKB_KEY_Shift_L && sym <= XKB_KEY_Hyper_R) || sym == XKB_KEY_ISO_Level3_Shift;
}

static bool text_key(void *state, xkb_keysym_t sym, const char *text, unsigned mods) {
	struct text *t = state;
	if (t->buf == NULL) {
		t->notice[0] = '\0';
		text_refresh(t);
	}
	if (t->work != WORK_NONE && !modifier_key(sym)) {
		if (t->prompt == PROMPT_SEARCH && (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) &&
				strcmp(t->needle, t->field.text) == 0) {
			t->prompt = PROMPT_NONE; /* it goes on looking */
			core_redraw();
			return true;
		}
		if (t->prompt == PROMPT_NONE || sym == XKB_KEY_Escape) {
			find_stop(t);
			say("stopped");
			if (t->prompt == PROMPT_NONE && sym == XKB_KEY_Escape) {
				return true;
			}
		}
	}
	if (t->confirm != CONFIRM_NONE) {
		return edit_confirm_key(t, sym);
	}
	if (t->prompt != PROMPT_NONE) {
		if (sym == XKB_KEY_Escape) {
			t->prompt = PROMPT_NONE;
		} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
			if (t->prompt == PROMPT_GOTO) {
				find_line(t, (size_t)strtoull(t->field.text, NULL, 10));
			} else if (t->prompt == PROMPT_REPLACE) {
				snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
				t->prompt = PROMPT_REPLACE_WITH;
				field_set(&t->field, t->replacement);
				t->field.selected = 0;
				core_redraw();
				return true;
			} else if (t->prompt == PROMPT_REPLACE_WITH) {
				snprintf(t->replacement, sizeof(t->replacement), "%.255s", t->field.text);
				edit_replace_all(t);
			} else {
				snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
				t->matched = true; /* Return goes on from the match it is at */
				find_next(t, false);
			}
			t->prompt = PROMPT_NONE;
		} else if (edit_field_clipboard_key(t, sym, mods)) {
		} else if (!field_key(&t->field, sym, mods) && text[0] != '\0' && (mods & (KEYS_CTRL | KEYS_ALT)) == 0) {
			field_insert(&t->field, text);
			if (t->prompt == PROMPT_SEARCH) {
				/* Looking as it is typed, from where the search began. */
				snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
				t->matched = false;
				find_next(t, false);
			}
		} else if (t->prompt == PROMPT_SEARCH && (sym == XKB_KEY_BackSpace || sym == XKB_KEY_Delete)) {
			snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
			t->matched = false;
			find_next(t, false);
		}
		core_redraw();
		return true;
	}
	long page = MAX(1, t->rows - 1);
	if ((mods & KEYS_CTRL) != 0 && (sym == XKB_KEY_g)) {
		t->prompt = PROMPT_GOTO;
		field_set(&t->field, "");
		core_redraw();
		return true;
	}
	if ((mods & KEYS_CTRL) != 0 && (mods & KEYS_ALT) == 0 && zoom_key(t, sym)) {
		return true;
	}
	if (text_rendering(t) && (mods & KEYS_CTRL) != 0 && mdview_key(t->md, sym, mods)) {
		return true; /* copy and select all, on the words of the page */
	}
	if (t->buf != NULL) {
		return edit_key(t, sym, text, mods);
	}
	if (mods != 0 && mods != KEYS_SHIFT) {
		return false;
	}
	if (zoom_key(t, sym)) {
		return true; /* the plain keys too, as for a picture */
	}
	if (t->md != NULL && sym == XKB_KEY_s && mods == 0) {
		show_source_toggle(t);
		return true;
	}
	if (text_rendering(t) && mdview_key(t->md, sym, mods)) {
		return true;
	}
	switch (sym) {
	case XKB_KEY_e:
		edit_enter(t);
		break;
	case XKB_KEY_E:
		edit_run_editor(t);
		break;
	case XKB_KEY_Down:
	case XKB_KEY_j:
		text_scroll_rows(t, 1);
		break;
	case XKB_KEY_Up:
	case XKB_KEY_k:
		text_scroll_rows(t, -1);
		break;
	case XKB_KEY_Page_Down:
	case XKB_KEY_f:
		text_scroll_rows(t, page);
		break;
	case XKB_KEY_Page_Up:
	case XKB_KEY_b:
		text_scroll_rows(t, -page);
		break;
	case XKB_KEY_Home:
	case XKB_KEY_g:
		t->top = 0;
		t->sub = 0;
		break;
	case XKB_KEY_End:
	case XKB_KEY_G:
		find_end(t);
		break;
	case XKB_KEY_Left:
		if ((mods & KEYS_SHIFT) != 0 && !t->wrap) {
			t->left = MAX(0, t->left - 8);
			break;
		}
		return false;
	case XKB_KEY_Right:
		if ((mods & KEYS_SHIFT) != 0 && !t->wrap) {
			t->left += 8;
			break;
		}
		return false;
	case XKB_KEY_w:
		if (!t->hex) {
			t->wrap = !t->wrap;
			t->left = 0;
			t->sub = 0;
		}
		break;
	case XKB_KEY_l:
		t->numbers = !t->numbers;
		break;
	case XKB_KEY_slash:
		t->prompt = PROMPT_SEARCH;
		field_set(&t->field, t->needle);
		t->field.selected = 0;
		break;
	case XKB_KEY_n:
		find_next(t, false);
		break;
	case XKB_KEY_N:
		find_next(t, true);
		break;
	case XKB_KEY_Escape:
		if (t->needle[0] != '\0') {
			t->needle[0] = '\0';
			t->matched = false;
			if (t->md != NULL) {
				mdview_find_clear(t->md);
			}
			break;
		}
		return false;
	default:
		return false;
	}
	core_redraw();
	return true;
}

static bool text_scroll(void *state, int x, int y, int delta, bool wheel, unsigned mods) {
	struct text *t = state;
	(void)y;
	text_refresh(t);
	find_stop(t);
	if ((mods & KEYS_CTRL) != 0) {
		/* Ctrl and the wheel: the size of the text (up is bigger). A touchpad's pixels gather into steps. */
		if (wheel) {
			zoom_text(t, delta < 0 ? 1 : -1);
		} else {
			t->zoom_pixels += delta;
			while (t->zoom_pixels <= -40 || t->zoom_pixels >= 40) {
				zoom_text(t, t->zoom_pixels < 0 ? 1 : -1);
				t->zoom_pixels += t->zoom_pixels < 0 ? 40 : -40;
			}
		}
		return true;
	}
	if (text_rendering(t) || text_live(t) || (text_preview_split(t) && x > t->last_width / 2)) {
		return mdview_scroll(t->md, delta, wheel);
	}
	if ((mods & KEYS_SHIFT) != 0 && !t->wrap) {
		t->left = MAX(0, t->left + delta * (wheel ? 8 : 1));
		core_redraw();
		return true;
	}
	if (wheel) {
		text_scroll_rows(t, (long)delta * wheel_lines);
	} else {
		/* A finger: pixels, gathered into rows. */
		t->pending_pixels += delta;
		int line_h = MAX(1, ui_line_height());
		int rows = t->pending_pixels / line_h;
		t->pending_pixels -= rows * line_h;
		text_scroll_rows(t, rows);
	}
	core_redraw();
	return true;
}

static void text_info(void *state, struct infobuf *out) {
	struct text *t = state;
	if (t->hex) {
		info_add(out, "Shown as", "bytes (a binary file)");
		return;
	}
	info_add(out, "Language", "%s", lang_name(t->lang));
	info_add(out, "Encoding", "%s%s", t->valid_utf8 ? "UTF-8" : "not UTF-8", t->bom > 0 ? " with a byte order mark" : "");
	info_add(out, "Line endings", "%s", t->mixed_endings ? "mixed" : t->crlf ? "CRLF" : "LF");
	info_add(out, "Lines", t->complete || t->buf != NULL ? "%zu" : "%zu or more", text_lines(t));
}

const struct renderer renderer_text = {
	.name = "text",
	.score = score,
	.open = text_open,
	.close = text_close,
	.draw = text_paint,
	.key = text_key,
	.button = text_button,
	.motion = text_motion,
	.scroll = text_scroll,
	.info = text_info,
	.closing = text_closing,
	.timer = find_timer,
};

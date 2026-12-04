/*
 * Text and, for what is not text, bytes: a file mapped into memory and shown
 * a screenful at a time. A line is found only when it is scrolled to (the
 * first 64 MB at once), so a log of a gigabyte opens as fast as a small file;
 * colours come from highlight.c, and are not worked out for the lines that
 * are not on the screen.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/ui.h"
#include "config.h"
#include "core.h"
#include "highlight.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

enum {
	NO_BYTE = UINT32_MAX,
	hex_per_row = 16,
};

struct cell {
	uint32_t byte;   /* where its character is in the line, or NO_BYTE for the blank of a tab */
	uint8_t length;  /* bytes in its character */
	uint8_t class;
};

enum prompt {
	PROMPT_NONE,
	PROMPT_SEARCH,
	PROMPT_GOTO,
};

struct text {
	char *path;
	const char *data;
	size_t size;
	bool hex;
	const struct lang *lang;
	bool highlight;
	size_t bom;                  /* bytes of a byte order mark to skip */
	bool crlf, mixed_endings;
	bool valid_utf8;

	size_t *lines;               /* where each line known begins */
	size_t line_count, line_room, scanned;
	bool complete;
	uint8_t *states;             /* what is open at the start of each line, as far as known */
	size_t states_done, states_cap;

	size_t top;                  /* the first line shown (a row of the hex dump) */
	int sub;                     /* and which row of it, when it wraps */
	int left;                    /* columns scrolled to the right, without wrapping */
	bool wrap, numbers;
	int cols, rows;              /* what the last draw had room for */
	int pending_pixels;          /* a touchpad's scroll not yet a whole row */

	enum prompt prompt;
	struct field field;
	char needle[256];
	size_t match;                /* where the match last gone to is, in bytes */
	bool matched;
};

/* --- Lines ---------------------------------------------------------------------------------------- */

/* Splits more of the file into lines: up to `target` lines known, and the end
 * of the last of them. */
static void scan_to(struct text *t, size_t target_lines, size_t target_bytes) {
	while (!t->complete && (t->line_count < target_lines + 2 || t->scanned < target_bytes)) {
		size_t until = MIN(t->size, t->scanned + ((size_t)1 << 20));
		const char *at = t->data + t->scanned;
		while (at < t->data + until) {
			const char *newline = memchr(at, '\n', (size_t)(t->data + until - at));
			if (newline == NULL) {
				break;
			}
			size_t start = (size_t)(newline - t->data) + 1;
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
		t->scanned = until;
		if (until == t->size) {
			t->complete = true;
		}
	}
}

static void need_line(struct text *t, size_t line) {
	scan_to(t, line, 0);
}

/* The bytes of a line, without its line break. False beyond the last. */
static bool line_get(struct text *t, size_t line, const char **at, size_t *length) {
	need_line(t, line);
	if (line >= t->line_count) {
		return false;
	}
	size_t start = t->lines[line];
	size_t end = line + 1 < t->line_count ? t->lines[line + 1] : t->size;
	if (end > start && t->data[end - 1] == '\n') {
		end--;
	}
	if (end > start && t->data[end - 1] == '\r') {
		end--;
	}
	*at = t->data + start;
	*length = end - start;
	return true;
}

/* What is open at the start of `line`, for highlighting. */
static uint8_t state_at(struct text *t, size_t line) {
	if (!t->highlight) {
		return 0;
	}
	need_line(t, line);
	if (line >= t->line_count) {
		return 0;
	}
	while (t->states_done <= line) {
		size_t from = t->states_done - 1;
		const char *at;
		size_t length;
		if (!line_get(t, from, &at, &length)) {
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

static void *text_open(const char *path, char *error, size_t error_length) {
	struct stat info;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fstat(fd, &info) != 0) {
		snprintf(error, error_length, "Cannot read it: %s", strerror(errno));
		if (fd >= 0) {
			close(fd);
		}
		return NULL;
	}
	if (S_ISDIR(info.st_mode)) {
		snprintf(error, error_length, "This is a folder");
		close(fd);
		return NULL;
	}
	if (!S_ISREG(info.st_mode)) {
		snprintf(error, error_length, "This is not a regular file");
		close(fd);
		return NULL;
	}
	struct text *t = calloc(1, sizeof(*t));
	if (t == NULL) {
		close(fd);
		return NULL;
	}
	t->path = strdup(path);
	t->size = (size_t)info.st_size;
	if (t->size > 0) {
		void *map = mmap(NULL, t->size, PROT_READ, MAP_PRIVATE, fd, 0);
		if (map == MAP_FAILED) {
			snprintf(error, error_length, "Cannot map it: %s", strerror(errno));
			close(fd);
			text_close(t);
			return NULL;
		}
		t->data = map;
	}
	close(fd);
	size_t head = MIN(t->size, (size_t)65536);
	const unsigned char *bytes = (const unsigned char *)t->data;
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
		t->lang = lang_find(path, t->data, head);
		t->highlight = t->lang != NULL && t->size <= highlight_max;
		t->wrap = t->lang != NULL && strcmp(lang_name(t->lang), "Markdown") == 0;
		t->lines = malloc(1024 * sizeof(*t->lines));
		t->line_room = 1024;
		t->states = calloc(1024, 1);
		t->states_cap = 1024;
		if (t->lines == NULL || t->states == NULL) {
			text_close(t);
			return NULL;
		}
		if (t->size > 0) {
			t->lines[0] = t->bom;
			t->line_count = 1;
		}
		t->scanned = t->bom;
		t->complete = t->size == 0;
		t->states_done = 1;
		scan_to(t, 0, MIN(t->size, (size_t)index_eager));
	}
	t->match = 0;
	return t;
}

static void text_close(void *state) {
	struct text *t = state;
	if (t->data != NULL) {
		munmap((void *)t->data, t->size);
	}
	free(t->lines);
	free(t->states);
	free(t->path);
	free(t);
}

/* --- Rows ------------------------------------------------------------------------------------------------ */

/* How many columns a line takes, tabs going to the next stop. */
static size_t line_columns(const char *s, size_t n) {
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

/* The rows a line takes: one, unless it wraps. */
static int line_rows(struct text *t, size_t line) {
	if (t->hex || !t->wrap || t->cols <= 0) {
		return 1;
	}
	const char *s;
	size_t n;
	if (!line_get(t, line, &s, &n)) {
		return 1;
	}
	size_t columns = line_columns(s, MIN(n, (size_t)line_max));
	return columns == 0 ? 1 : (int)((columns + (size_t)t->cols - 1) / (size_t)t->cols);
}

static size_t total_rows(struct text *t) {
	if (t->hex) {
		return (t->size + hex_per_row - 1) / hex_per_row;
	}
	return t->line_count;
}

static bool more_rows(struct text *t, size_t line) {
	if (t->hex) {
		return line < total_rows(t);
	}
	need_line(t, line);
	return line < t->line_count;
}

/* Scrolls by rows, down for positive. */
static void scroll_rows(struct text *t, long rows) {
	for (; rows > 0; rows--) {
		if (t->sub + 1 < line_rows(t, t->top)) {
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
			t->sub = line_rows(t, t->top) - 1;
		} else {
			break;
		}
	}
}

static void go_end(struct text *t) {
	if (!t->hex) {
		scan_to(t, SIZE_MAX / 4, t->size);
	}
	size_t last = total_rows(t);
	t->top = last > 0 ? last - 1 : 0;
	t->sub = line_rows(t, t->top) - 1;
	scroll_rows(t, -(long)MAX(0, t->rows - 1));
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
static bool needle_fold(const struct text *t) {
	for (const char *c = t->needle; *c != '\0'; c++) {
		if (isupper((unsigned char)*c)) {
			return false; /* a capital in what is looked for: exact */
		}
	}
	return true;
}

static void mark_matches(const struct text *t, const char *s, size_t n, uint8_t *marks) {
	size_t length = strlen(t->needle);
	bool fold = needle_fold(t);
	memset(marks, 0, n);
	for (size_t i = 0; length > 0 && i + length <= n; i++) {
		size_t k = 0;
		while (k < length && (fold ? tolower((unsigned char)s[i + k]) == (unsigned char)t->needle[k] :
				s[i + k] == t->needle[k])) {
			k++;
		}
		if (k == length) {
			bool current = t->matched && (size_t)(s - t->data) + i == t->match;
			memset(marks + i, current ? 2 : 1, length);
			i += length - 1;
		}
	}
}

static void draw_text_row(struct text *t, struct cell *cells, size_t cell_count, const uint8_t *marks, const char *s,
		int first_col, int x64, int y) {
	int cell64 = ui_cell64();
	int end_col = MIN((int)cell_count, first_col + t->cols);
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
	for (int i = 0; i < (int)hex_per_row; i++) {
		if (offset + (size_t)i < t->size) {
			unsigned char c = (unsigned char)t->data[offset + (size_t)i];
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

static void text_paint(void *state, int width, int height) {
	struct text *t = state;
	static struct cell *cells;
	static size_t cell_room;
	static uint8_t *classes, *marks;
	static size_t class_room;
	ui_font(code_size);
	int line_h = ui_line_height();
	int cell64 = ui_cell64();
	int area_top = padding / 2, area_height = height - status_height - area_top;
	t->rows = MAX(1, area_height / line_h);
	/* The gutter of line numbers: as wide as the last line known needs. */
	int number_digits = t->hex ? 0 : MAX(3, digits_of(t->line_count));
	int gutter_px = t->numbers && !t->hex ? (number_digits * cell64 + 32) / 64 + ui_px(gutter_gap) : 0;
	int left_px = ui_px(padding) + gutter_px;
	int right_px = ui_px(width) - ui_px(padding) - ui_px(scrollbar_width);
	t->cols = MAX(1, (int)(((long)(right_px - left_px) * 64) / cell64));
	if (t->hex) {
		t->cols = hex_per_row;
	}
	int y0 = ui_px(area_top);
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
		if (!line_get(t, line, &s, &n)) {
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
			lang_line(t->lang, state_at(t, line), s, shown, classes);
		} else {
			memset(classes, 0, shown);
		}
		size_t cell_count = cells_make(t, s, shown, classes, &cells, &cell_room);
		bool has_marks = t->needle[0] != '\0';
		if (has_marks) {
			mark_matches(t, s, shown, marks);
		}
		int rows_here = t->wrap ? (cell_count == 0 ? 1 : (int)((cell_count + (size_t)t->cols - 1) / (size_t)t->cols)) : 1;
		for (int part = line == t->top ? sub : 0; part < rows_here && row < t->rows; part++, row++) {
			y = y0 + ui_px(row * line_h);
			if (t->numbers && part == 0) {
				char number[24];
				int used = snprintf(number, sizeof(number), "%*zu", number_digits, line + 1);
				ui_run_px(ui_px(padding), y, number, (size_t)used, colour_dim);
			}
			int first = t->wrap ? part * t->cols : t->left;
			draw_text_row(t, cells, cell_count, has_marks ? marks : NULL, s, first, left_px * 64, y);
		}
		line++;
	}
	/* The scrollbar: where the top of the file shown is in the whole of it. */
	size_t top_byte = t->hex ? t->top * hex_per_row : (t->top < t->line_count ? t->lines[t->top] : 0);
	if (t->size > 0 && (t->hex ? total_rows(t) : t->line_count) > (size_t)t->rows) {
		int bar_height = ui_px(area_height);
		int thumb = MAX(ui_px(24), (int)((double)bar_height * t->rows /
			(double)(t->hex ? total_rows(t) : (t->complete ? t->line_count : t->line_count + t->rows))));
		int at = (int)((double)(bar_height - thumb) * (double)top_byte / (double)t->size);
		ui_fill_px(ui_px(width - scrollbar_width - 2), y0 + at, ui_px(scrollbar_width), thumb, colour_line);
	}
	/* The status line. */
	int status_y = ui_px(height - status_height);
	ui_fill_px(0, status_y, ui_width_px(), ui_px(status_height), colour_panel);
	ui_font(font_size);
	if (t->prompt != PROMPT_NONE) {
		const char *label = t->prompt == PROMPT_SEARCH ? "/" : "Go to line: ";
		int label_width = ui_text_width(label, strlen(label));
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, label, 200, colour_accent);
		field_draw(&t->field, padding + label_width, height - status_height, width - 2 * padding - label_width,
			status_height, colour_panel, colour_text, colour_accent);
	} else {
		char text[200];
		size_t row_now = t->top + 1;
		int percent = t->size > 0 ? (int)((double)top_byte * 100 / (double)t->size) : 0;
		if (t->hex) {
			snprintf(text, sizeof(text), "Bytes   offset %zx of %zx   %d%%", top_byte, t->size, percent);
		} else {
			char total[32];
			snprintf(total, sizeof(total), t->complete ? "%zu" : "%zu+", t->line_count);
			snprintf(text, sizeof(text), "%s   line %zu of %s   %d%%%s%s", lang_name(t->lang), row_now, total, percent,
				t->wrap ? "   wrap" : "", t->needle[0] != '\0' ? "   n/N: next/previous match" : "");
		}
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, text, width - 2 * padding,
			colour_dim);
	}
}

/* --- Search ------------------------------------------------------------------------------------------------------ */

/* The line a byte offset is in. */
static size_t line_of(struct text *t, size_t offset) {
	while (!t->complete && t->scanned <= offset) {
		scan_to(t, t->line_count + 1024, 0);
	}
	size_t low = 0, high = t->line_count;
	while (low + 1 < high) {
		size_t mid = (low + high) / 2;
		if (t->lines[mid] <= offset) {
			low = mid;
		} else {
			high = mid;
		}
	}
	return low;
}

static const char *find_bytes(const struct text *t, const char *from, const char *to, bool backward) {
	size_t length = strlen(t->needle);
	if (length == 0 || (size_t)(to - from) < length) {
		return NULL;
	}
	bool fold = needle_fold(t);
	if (!backward) {
		for (const char *at = from; at + length <= to; at++) {
			size_t k = 0;
			while (k < length && (fold ? tolower((unsigned char)at[k]) == (unsigned char)t->needle[k] :
					at[k] == t->needle[k])) {
				k++;
			}
			if (k == length) {
				return at;
			}
		}
	} else {
		for (const char *at = to - length; at >= from; at--) {
			size_t k = 0;
			while (k < length && (fold ? tolower((unsigned char)at[k]) == (unsigned char)t->needle[k] :
					at[k] == t->needle[k])) {
				k++;
			}
			if (k == length) {
				return at;
			}
		}
	}
	return NULL;
}

/* Goes to the next (or previous) match from where the last one was. */
static void search_next(struct text *t, bool backward) {
	if (t->needle[0] == '\0' || t->data == NULL) {
		return;
	}
	size_t from = t->matched ? t->match : (t->hex ? t->top * hex_per_row : (t->top < t->line_count ? t->lines[t->top] : 0));
	const char *start = t->data, *found;
	size_t length = strlen(t->needle);
	if (!backward) {
		size_t begin = MIN(t->matched ? from + 1 : from, t->size);
		found = find_bytes(t, start + begin, start + t->size, false);
		if (found == NULL) {
			found = find_bytes(t, start, start + t->size, false); /* round to the top */
		}
	} else {
		size_t end = MIN(from + length - 1 > t->size ? t->size : from + length - 1, t->size);
		found = from > 0 ? find_bytes(t, start, start + end, true) : NULL;
		if (found == NULL) {
			found = find_bytes(t, start, start + t->size, true);
		}
	}
	if (found == NULL) {
		t->matched = false;
		return;
	}
	t->matched = true;
	t->match = (size_t)(found - start);
	if (t->hex) {
		t->top = t->match / hex_per_row;
		scroll_rows(t, -(long)(t->rows / 3));
		return;
	}
	size_t line = line_of(t, t->match);
	t->top = line;
	t->sub = 0;
	scroll_rows(t, -(long)(t->rows / 3));
}

static void goto_line(struct text *t, size_t number) {
	if (number == 0) {
		number = 1;
	}
	if (t->hex) {
		t->top = MIN(number - 1, total_rows(t) > 0 ? total_rows(t) - 1 : 0);
		t->sub = 0;
		return;
	}
	need_line(t, number);
	t->top = MIN(number - 1, t->line_count > 0 ? t->line_count - 1 : 0);
	t->sub = 0;
}

/* --- Input -------------------------------------------------------------------------------------------------------- */

static bool text_key(void *state, xkb_keysym_t sym, const char *text, unsigned mods) {
	struct text *t = state;
	if (t->prompt != PROMPT_NONE) {
		if (sym == XKB_KEY_Escape) {
			t->prompt = PROMPT_NONE;
		} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
			if (t->prompt == PROMPT_GOTO) {
				goto_line(t, (size_t)strtoull(t->field.text, NULL, 10));
			} else {
				snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
				t->matched = true; /* Return goes on from the match it is at */
				search_next(t, false);
			}
			t->prompt = PROMPT_NONE;
		} else if (!field_key(&t->field, sym, mods) && text[0] != '\0' && (mods & (WIN_CTRL | WIN_ALT)) == 0) {
			field_insert(&t->field, text);
			if (t->prompt == PROMPT_SEARCH) {
				/* Looking as it is typed, from where the search began. */
				snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
				t->matched = false;
				search_next(t, false);
			}
		} else if (t->prompt == PROMPT_SEARCH && (sym == XKB_KEY_BackSpace || sym == XKB_KEY_Delete)) {
			snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
			t->matched = false;
			search_next(t, false);
		}
		core_redraw();
		return true;
	}
	long page = MAX(1, t->rows - 1);
	if ((mods & WIN_CTRL) != 0 && (sym == XKB_KEY_g)) {
		t->prompt = PROMPT_GOTO;
		field_set(&t->field, "");
		core_redraw();
		return true;
	}
	if (mods != 0 && mods != WIN_SHIFT) {
		return false;
	}
	switch (sym) {
	case XKB_KEY_Down:
	case XKB_KEY_j:
		scroll_rows(t, 1);
		break;
	case XKB_KEY_Up:
	case XKB_KEY_k:
		scroll_rows(t, -1);
		break;
	case XKB_KEY_Page_Down:
	case XKB_KEY_f:
		scroll_rows(t, page);
		break;
	case XKB_KEY_Page_Up:
	case XKB_KEY_b:
		scroll_rows(t, -page);
		break;
	case XKB_KEY_Home:
	case XKB_KEY_g:
		t->top = 0;
		t->sub = 0;
		break;
	case XKB_KEY_End:
	case XKB_KEY_G:
		go_end(t);
		break;
	case XKB_KEY_Left:
		if ((mods & WIN_SHIFT) != 0 && !t->wrap) {
			t->left = MAX(0, t->left - 8);
			break;
		}
		return false;
	case XKB_KEY_Right:
		if ((mods & WIN_SHIFT) != 0 && !t->wrap) {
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
		search_next(t, false);
		break;
	case XKB_KEY_N:
		search_next(t, true);
		break;
	case XKB_KEY_Escape:
		if (t->needle[0] != '\0') {
			t->needle[0] = '\0';
			t->matched = false;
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
	(void)x;
	(void)y;
	if ((mods & WIN_SHIFT) != 0 && !t->wrap) {
		t->left = MAX(0, t->left + delta * (wheel ? 8 : 1));
		core_redraw();
		return true;
	}
	if (wheel) {
		scroll_rows(t, (long)delta * wheel_lines);
	} else {
		/* A finger: pixels, gathered into rows. */
		t->pending_pixels += delta;
		int line_h = MAX(1, ui_line_height());
		int rows = t->pending_pixels / line_h;
		t->pending_pixels -= rows * line_h;
		scroll_rows(t, rows);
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
	info_add(out, "Lines", t->complete ? "%zu" : "%zu or more", t->line_count);
}

const struct renderer renderer_text = {
	.name = "text",
	.score = score,
	.open = text_open,
	.close = text_close,
	.draw = text_paint,
	.key = text_key,
	.scroll = text_scroll,
	.info = text_info,
};

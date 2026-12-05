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
#include <linux/input-event-codes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "file.h"
#include "../common/buffer.h"
#include "../common/path.h"
#include "../common/ui.h"
#include "config.h"
#include "core.h"
#include "highlight.h"
#include "mdview.h"
#include "say.h"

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
	PROMPT_REPLACE,      /* the text to be replaced... */
	PROMPT_REPLACE_WITH, /* ...and what it is replaced with */
};

/* A question answered with one key. */
enum confirm {
	CONFIRM_NONE,
	CONFIRM_LEAVE,       /* changes not saved: save, discard, or go on editing */
	CONFIRM_OVERWRITE,   /* the file has changed on disk since it was read */
};

enum work {
	WORK_NONE,
	WORK_END,            /* reading to the end, to show it */
	WORK_LINE,           /* reading up to a line, to go there */
	WORK_FIND,           /* looking for the needle */
	WORK_REVEAL,         /* found: reading up to the line it is on */
};

struct text {
	char *path;
	int fd;                      /* the file, open for reading */
	ino_t ino;
	char *ring[3];               /* copies of the lines last asked for */
	size_t ring_cap[3];
	unsigned ring_next;
	bool shrunk;                 /* a read came up short: the file is shorter than it was */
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

	/* What is being done to a large file, a slice at a time so that the window still answers. */
	enum work work;
	bool work_backward, work_wrapped;
	size_t work_at;              /* how far a search has got */
	size_t work_goal;            /* the line, or the byte, the lines are wanted up to */

	/* Editing, while `buf` is there: the text is in it and `data` and `lines` are not looked at. */
	struct buffer *buf;
	size_t caret, anchor;        /* the selection is between them; the caret is the one that moves */
	int want_col;                /* the column Up and Down keep to, or -1 */
	bool selecting;              /* the left button is down and dragging */
	int clicks;
	long long click_time;
	size_t click_at;
	bool indent_tabs;
	int indent_width;
	struct timespec disk_time;   /* the file as it was when read or last saved */
	off_t disk_size;
	char notice[160];            /* what went wrong or right, in the status line until the next key */
	enum confirm confirm;
	bool leave_quits;            /* after the question, the viewer ends rather than shows the file again */
	char replacement[256];
	bool text_cursor;            /* the pointer is an I-beam */
	bool reveal_pending;         /* the size changed: the caret is brought into view when drawn next */
	int zoom_pixels;             /* a touchpad's Ctrl scroll not yet a step */
	struct mdview *md;           /* a Markdown file as a page, if it can be shown so */
	char *md_text;               /* the text it was read from: without the byte order mark, CR LF as LF */
	size_t md_text_length;
	bool show_source;            /* ... but its source is shown */
	bool source_mode;            /* a Markdown file being edited as source (with the page beside it if there is room), not live */
	unsigned long preview_rev;   /* of the buffer, when the page was last made from it */
	size_t preview_line;         /* the line the caret was on when the page was last scrolled to it */
	int last_width, last_height; /* of the window as last drawn, in logical pixels */
	int pane_px;                 /* of the text, as last drawn */
	bool leave_pending;          /* saving, to leave when it is done */
	size_t search_origin;        /* where a search that is being typed began */
	int origin_x_px, area_top;   /* where the text begins, as last drawn, for the mouse */
	int line_h, cell64;
};

/* --- What is there, from the file or from the editor ---------------------------------------------------- */

static size_t line_total(const struct text *t) {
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

static int text_font(void) {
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
static bool rendering(const struct text *t) {
	return t->md != NULL && !t->show_source && t->buf == NULL;
}

/* A Markdown file being edited with the page beside the text, or instead of it. */
static bool preview_split(const struct text *t) {
	return t->buf != NULL && t->md != NULL && t->source_mode && t->last_width >= md_split_min;
}

static bool markdown_file(const struct text *t);

/* A Markdown file being edited on its page: every block as the page but the one the caret is in, which is its text. */
static bool live(const struct text *t) {
	return t->buf != NULL && t->md != NULL && !t->source_mode && markdown_file(t);
}

static struct text *paste_target;
static void recover(struct text *t);
static void edit_under(struct text *t, const char *s, size_t n, size_t line, size_t line_off, int first, int last, int x64, int y);
static void edit_over(struct text *t, const char *s, size_t n, size_t line, size_t line_off, int first, int last, bool final_row, int x64, int y);
static void work_status(const struct text *t, char *out, size_t size);
static void work_stop(struct text *t);
static void edit_status(const struct text *t, char *out, size_t size);
static void reveal(struct text *t);
static bool edit_enter(struct text *t);

/* --- Lines ---------------------------------------------------------------------------------------- */

/* Reads up to `length` bytes at `offset`; fewer at the end of the file. */
static size_t file_read(const struct text *t, size_t offset, void *out, size_t length) {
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

enum { scan_chunk_size = 1 << 20 };

/* Splits the next piece of the file into lines. `chunk` has room for one. */
static void scan_chunk(struct text *t, char *chunk) {
	size_t want = MIN(t->size - MIN(t->scanned, t->size), (size_t)scan_chunk_size);
	size_t got = file_read(t, t->scanned, chunk, want);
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
static void scan_to(struct text *t, size_t target_lines, size_t target_bytes) {
	char *chunk = NULL;
	while (!t->complete && (t->line_count < target_lines + 2 || t->scanned < target_bytes)) {
		if (chunk == NULL && (chunk = malloc(scan_chunk_size)) == NULL) {
			t->complete = true;
			break;
		}
		scan_chunk(t, chunk);
	}
	free(chunk);
}

static void need_line(struct text *t, size_t line) {
	if (t->buf == NULL) {
		scan_to(t, line, 0);
	}
}

/* The bytes of a line, without its line break. False beyond the last. */
static bool line_get(struct text *t, size_t line, const char **at, size_t *length) {
	if (t->buf != NULL) {
		if (line >= buffer_lines(t->buf)) {
			return false;
		}
		*at = buffer_line(t->buf, line, length);
		return true;
	}
	need_line(t, line);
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
	size_t got = file_read(t, start, copy, take);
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
	need_line(t, line);
	if (line >= line_total(t)) {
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

/* A Markdown file is read whole and set out as a page (not beyond md_max). The text is kept as the editor
 * will have it, so that a line of one is a line of the other. */
static void md_attach(struct text *t) {
	bool markdown = !t->hex && t->lang != NULL && strcmp(lang_name(t->lang), "Markdown") == 0 && t->size <= (size_t)md_max;
	char *data = markdown ? malloc(t->size + 1) : NULL;
	size_t got = data != NULL ? file_read(t, 0, data, t->size) : 0;
	if (data == NULL || got != t->size) {
		free(data);
		mdview_close(t->md);
		t->md = NULL;
		free(t->md_text);
		t->md_text = NULL;
		return;
	}
	size_t from = t->bom, used = 0, breaks = 0, crlf = 0;
	for (size_t i = from; i < got; i++) {
		if (data[i] == '\n') {
			breaks++;
			crlf += i > from && data[i - 1] == '\r';
		}
	}
	bool strip = breaks > 0 && crlf == breaks;
	char *plain = malloc(got + 1);
	for (size_t i = from; plain != NULL && i < got; i++) {
		if (!(strip && data[i] == '\r' && i + 1 < got && data[i + 1] == '\n')) {
			plain[used++] = data[i];
		}
	}
	free(data);
	if (plain == NULL) {
		return;
	}
	plain[used] = '\0';
	bool ok = t->md != NULL ? mdview_reload(t->md, plain, used) : (t->md = mdview_open(t->path, plain, used)) != NULL;
	if (!ok) {
		free(plain);
		mdview_close(t->md);
		t->md = NULL;
		free(t->md_text);
		t->md_text = NULL;
		return;
	}
	free(t->md_text);
	t->md_text = plain;
	t->md_text_length = used;
}

/* The line a place in the page's text is in, and where a line begins in it. */
static size_t md_line_of(const struct text *t, size_t offset) {
	size_t line = 0;
	for (size_t i = 0; i < offset && i < t->md_text_length; i++) {
		line += t->md_text[i] == '\n';
	}
	return line;
}

static size_t md_offset_of_line(const struct text *t, size_t line) {
	size_t at = 0;
	for (; line > 0 && at < t->md_text_length; at++) {
		line -= t->md_text[at] == '\n';
	}
	return at;
}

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
	head = file_read(t, 0, head_bytes, head);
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
		scan_to(t, 0, MIN(t->size, (size_t)index_eager));
	}
	md_attach(t);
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
			recover(t);
		}
		buffer_free(t->buf);
	}
	if (paste_target == t) {
		paste_target = NULL;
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

/* Where the rows of a wrapped line begin, in columns: after a space where there is one within reach, else where
 * the row is full. Fills wrap_starts (one row, at 0, if it does not wrap) and returns how many rows there are.
 * What is in wrap_starts is good until the next call. */
static int *wrap_starts;
static size_t wrap_room;

static int wrap_layout(const struct text *t, const char *s, size_t n) {
	n = MIN(n, (size_t)line_max);
	if (wrap_room < n + 2) {
		int *bigger = realloc(wrap_starts, (n + 64) * sizeof(*bigger));
		if (bigger == NULL) {
			if (wrap_starts != NULL) {
				wrap_starts[0] = 0;
			}
			return 1;
		}
		wrap_starts = bigger;
		wrap_room = n + 64;
	}
	wrap_starts[0] = 0;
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
				wrap_starts[rows++] = row_start;
				last_break = -1;
				col += width;
				i += length;
				continue;
			}
			int next = last_break > row_start ? last_break : col;
			if (next > row_start) {
				wrap_starts[rows++] = next;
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

/* The row of a wrapped line a column is in (by wrap_starts, of `rows` rows). */
static int wrap_row_of(int rows, size_t col) {
	int part = rows - 1;
	while (part > 0 && (size_t)wrap_starts[part] > col) {
		part--;
	}
	return part;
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
	return wrap_layout(t, s, n);
}

static size_t total_rows(struct text *t) {
	if (t->hex) {
		return (t->size + hex_per_row - 1) / hex_per_row;
	}
	return line_total(t);
}

static bool more_rows(struct text *t, size_t line) {
	if (t->hex) {
		return line < total_rows(t);
	}
	need_line(t, line);
	return line < line_total(t);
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

static void go_end(struct text *t);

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

/* `line_off` is where the line is in the text, to tell which match is the current one. */
static void mark_matches(const struct text *t, const char *s, size_t n, size_t line_off, uint8_t *marks) {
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
	size_t have = file_read(t, offset, row_bytes, hex_per_row);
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
	ui_fill_px(0, status_y, ui_width_px(), ui_px(status_height), colour_panel);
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
		work_status(t, text, sizeof(text));
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, text, width - 2 * padding,
			colour_accent);
	} else if (t->notice[0] != '\0') {
		ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, t->notice,
			width - 2 * padding, colour_accent);
	} else if (rendering(t)) {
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
			snprintf(total, sizeof(total), t->complete ? "%zu" : "%zu+", line_total(t));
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

static void preview_sync(struct text *t);
static void live_sync(struct text *t);
static long long now_ms(void);
static void select_word(struct text *t, size_t offset);
static void select_line(struct text *t, size_t offset);
static bool live_button(struct text *t, int x, int y, unsigned button, bool pressed, unsigned mods);
static void live_motion(struct text *t, int x, int y);
static void live_vertical(struct text *t, int direction, int distance, bool extend);
static void live_row_edge(struct text *t, bool end, bool extend);

static void text_paint(void *state, int width, int height) {
	struct text *t = state;
	int status_width = width;
	t->last_width = width;
	t->last_height = height;
	bool split = preview_split(t);
	if (live(t)) {
		live_sync(t);
		mdview_paint(t->md, 0, 0, width, height - status_height, text_font() * 100 / code_size);
		if (t->reveal_pending) {
			t->reveal_pending = false;
			mdview_live_reveal(t->md);
		}
		status_line(t, width, height, 0);
		return;
	}
	if (split) {
		preview_sync(t);
		width = width / 2;
	}
	if (rendering(t)) {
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
	int number_digits = t->hex ? 0 : MAX(3, digits_of(line_total(t)));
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
		reveal(t);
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
			lang_line(t->lang, line_state, s, shown, classes);
		} else {
			memset(classes, 0, shown);
		}
		size_t cell_count = cells_make(t, s, shown, classes, &cells, &cell_room);
		bool has_marks = t->needle[0] != '\0';
		if (has_marks) {
			mark_matches(t, s, shown, line_offset(t, line), marks);
		}
		int rows_here = wrap_layout(t, s, shown);
		for (int part = line == t->top ? sub : 0; part < rows_here && row < t->rows; part++, row++) {
			y = y0 + ui_px(row * line_h);
			if (t->numbers && part == 0) {
				char number[24];
				int used = snprintf(number, sizeof(number), "%*zu", number_digits, line + 1);
				ui_run_px(ui_px(padding), y, number, (size_t)used, colour_dim);
			}
			int first = t->wrap ? wrap_starts[part] : t->left;
			int last = t->wrap ? (part + 1 < rows_here ? wrap_starts[part + 1] : (int)cell_count + 1) : first + t->cols;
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
	size_t top_byte = t->hex ? t->top * hex_per_row : (t->top < line_total(t) ? line_offset(t, t->top) : 0);
	if (data_size(t) > 0 && (t->hex ? total_rows(t) : line_total(t)) > (size_t)t->rows) {
		int bar_height = ui_px(area_height);
		int thumb = MAX(ui_px(24), (int)((double)bar_height * t->rows /
			(double)(t->hex ? total_rows(t) : (t->complete || t->buf != NULL ? line_total(t) : line_total(t) + t->rows))));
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

/* --- Search ------------------------------------------------------------------------------------------------------ */

/* The line a byte offset is in. */
static size_t line_of(struct text *t, size_t offset) {
	if (t->buf != NULL) {
		return buffer_line_of(t->buf, offset);
	}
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

/* The first (or last) place the needle is within [from, to) of the file, read a megabyte at a time. */
static bool file_find(const struct text *t, size_t from, size_t to, bool backward, size_t *at) {
	size_t length = strlen(t->needle), block = (size_t)1 << 20;
	if (length == 0 || to <= from || to - from < length) {
		return false;
	}
	char *chunk = malloc(block + length);
	if (chunk == NULL) {
		return false;
	}
	bool found = false;
	if (!backward) {
		for (size_t begin = from; begin < to && !found;) {
			size_t want = MIN(block + length - 1, to - begin), got = file_read(t, begin, chunk, want);
			const char *hit = find_bytes(t, chunk, chunk + got, false);
			if (hit != NULL) {
				*at = begin + (size_t)(hit - chunk);
				found = true;
			}
			if (got < want || begin + want >= to) {
				break;
			}
			begin += block; /* the next block starts a needle's length less one back: a match across is found */
		}
	} else {
		for (size_t end = to; end > from && !found;) {
			size_t begin = end - from > block + length - 1 ? end - (block + length - 1) : from;
			size_t want = end - begin, got = file_read(t, begin, chunk, want);
			const char *hit = find_bytes(t, chunk, chunk + got, true);
			if (hit != NULL) {
				*at = begin + (size_t)(hit - chunk);
				found = true;
			}
			if (begin == from || got < want) {
				break;
			}
			end = begin + length - 1;
		}
	}
	free(chunk);
	return found;
}

static bool markdown_file(const struct text *t);
static bool continue_list(struct text *t);
static bool indent_list_line(struct text *t, bool back);
static void make_link(struct text *t, const char *url, bool select_url);
static void task_toggle(struct text *t, size_t offset);
static void edit_search(struct text *t, bool backward);

/* --- Work on a large file ------------------------------------------------------------------------------ */

/* Going to the end of a large file, to a line far down it, or to what is looked for takes a while. It is
 * done in slices with the window answering between them, and a key or the wheel gives it up. A small file
 * is done within the first. */
enum { work_slice_ms = 20, find_step = 1 << 18 };

static void work_stop(struct text *t) {
	if (t->work != WORK_NONE) {
		t->work = WORK_NONE;
		core_timer(0);
		core_redraw();
	}
}

static void show_end(struct text *t) {
	size_t last = total_rows(t);
	t->top = last > 0 ? last - 1 : 0;
	t->sub = line_rows(t, t->top) - 1;
	scroll_rows(t, -(long)MAX(0, t->rows - 1));
}

static void show_line(struct text *t, size_t number) {
	t->top = MIN(number - 1, line_total(t) > 0 ? line_total(t) - 1 : 0);
	t->sub = 0;
	if (t->buf != NULL) {
		t->caret = t->anchor = buffer_line_start(t->buf, t->top);
	}
}

static void show_match(struct text *t) {
	if (t->hex) {
		t->top = t->match / hex_per_row;
	} else {
		t->top = line_of(t, t->match);
	}
	t->sub = 0;
	scroll_rows(t, -(long)(t->rows / 3));
}

/* The next piece of a search: false once there is no more to do. */
static bool find_step_once(struct text *t) {
	size_t length = strlen(t->needle), hit = 0;
	bool found = false, over;
	if (!t->work_backward) {
		size_t end = MIN(t->work_at + find_step + length - 1, t->size);
		found = file_find(t, t->work_at, end, false, &hit);
		over = end >= t->size;
		t->work_at += find_step;
	} else {
		size_t begin = t->work_at > find_step + length - 1 ? t->work_at - (find_step + length - 1) : 0;
		found = file_find(t, begin, t->work_at, true, &hit);
		over = begin == 0;
		t->work_at = begin + length - 1;
	}
	if (found) {
		t->matched = true;
		t->match = hit;
		say("found %zu", hit);
		t->work = WORK_REVEAL;
		t->work_goal = hit;
	} else if (over && !t->work_wrapped) {
		t->work_wrapped = true; /* round to the other end */
		t->work_at = t->work_backward ? t->size : 0;
	} else if (over) {
		t->matched = false;
		say("not found");
		return false;
	}
	return true;
}

/* Does some of the work; false once it is done. `chunk` is for scanning. */
static bool work_step(struct text *t, char *chunk) {
	switch (t->work) {
	case WORK_END:
		if (!t->complete) {
			scan_chunk(t, chunk);
			return true;
		}
		show_end(t);
		say("end %zu", total_rows(t));
		return false;
	case WORK_LINE:
		if (!t->complete && t->line_count < t->work_goal + 2) {
			scan_chunk(t, chunk);
			return true;
		}
		show_line(t, t->work_goal);
		return false;
	case WORK_FIND:
		return find_step_once(t);
	case WORK_REVEAL:
		if (!t->hex && !t->complete && t->scanned <= t->work_goal) {
			scan_chunk(t, chunk);
			return true;
		}
		show_match(t);
		return false;
	case WORK_NONE:
		break;
	}
	return false;
}

static void work_run(struct text *t) {
	char *chunk = malloc(scan_chunk_size);
	long long until = now_ms() + work_slice_ms;
	bool more = chunk != NULL;
	while (more && now_ms() < until) {
		more = work_step(t, chunk);
	}
	free(chunk);
	if (more) {
		core_timer(1);
	} else {
		t->work = WORK_NONE;
	}
	core_redraw();
}

static void work_start(struct text *t, enum work work) {
	core_timer(0);
	t->work = work;
	work_run(t);
	if (t->work != WORK_NONE) {
		say("working");
	}
}

static void text_timer(void *state) {
	struct text *t = state;
	if (t->work != WORK_NONE) {
		work_run(t);
		if (t->work == WORK_NONE) {
			say("work done");
		}
	}
}

static void work_status(const struct text *t, char *out, size_t size) {
	size_t done = t->work == WORK_FIND ? t->work_at : t->scanned;
	snprintf(out, size, "%s   at %d%%   Esc: stop", t->work == WORK_FIND ? "Searching\u2026" : "Reading\u2026",
		t->size > 0 ? (int)((double)MIN(done, t->size) * 100 / (double)t->size) : 0);
}

static void go_end(struct text *t) {
	if (!t->hex && t->buf == NULL) {
		work_start(t, WORK_END);
		return;
	}
	work_stop(t);
	show_end(t);
}

static void search_next(struct text *t, bool backward) {
	if (rendering(t)) {
		if (t->needle[0] != '\0') {
			t->matched = mdview_find(t->md, t->needle, backward, !t->matched);
			say(t->matched ? "found page" : "not found page");
		}
		return;
	}
	if (t->buf != NULL) {
		edit_search(t, backward);
		return;
	}
	work_stop(t);
	if (t->needle[0] == '\0' || t->size == 0) {
		return;
	}
	size_t from = t->matched ? t->match : (t->hex ? t->top * hex_per_row : (t->top < t->line_count ? t->lines[t->top] : 0));
	size_t length = strlen(t->needle);
	t->work_backward = backward;
	t->work_wrapped = backward && from == 0;
	if (!backward) {
		t->work_at = MIN(t->matched ? from + 1 : from, t->size);
	} else {
		t->work_at = t->work_wrapped ? t->size : MIN(from + length - 1, t->size);
	}
	t->matched = false;
	work_start(t, WORK_FIND);
}

static void goto_line(struct text *t, size_t number) {
	if (number == 0) {
		number = 1;
	}
	work_stop(t);
	if (t->hex) {
		t->top = MIN(number - 1, total_rows(t) > 0 ? total_rows(t) - 1 : 0);
		t->sub = 0;
		return;
	}
	if (t->buf != NULL) {
		show_line(t, number);
		return;
	}
	t->work_goal = number;
	work_start(t, WORK_LINE);
}

/* --- Editing ------------------------------------------------------------------------------------------------ */

static void notice(struct text *t, const char *format, ...) __attribute__((format(printf, 2, 3)));

static void notice(struct text *t, const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(t->notice, sizeof(t->notice), format, args);
	va_end(args);
	core_redraw();
}

/* The column a byte of a line is at, and the byte that is at (or nearest to) a column. */
static size_t col_of(const char *s, size_t n, size_t byte) {
	return line_columns(s, MIN(byte, n));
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

static void selection(const struct text *t, size_t *from, size_t *to) {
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
static void edited(struct text *t, size_t position) {
	size_t line = buffer_line_of(t->buf, MIN(position, buffer_length(t->buf)));
	t->states_done = MAX((size_t)1, MIN(t->states_done, line + 1));
	t->matched = false;
	t->want_col = -1;
	core_modified(buffer_modified(t->buf));
}

/* Scrolls so that the caret is on the screen. */
static void reveal(struct text *t) {
	if (live(t)) {
		t->reveal_pending = true; /* the page does it when it is drawn: that is where it knows what is where */
		return;
	}
	if (t->rows <= 0 || t->cols <= 0) {
		return;
	}
	size_t start, length, line = caret_line(t, t->caret, &start, &length);
	const char *s;
	size_t n;
	if (!line_get(t, line, &s, &n)) {
		return;
	}
	size_t col = col_of(s, n, t->caret - start);
	size_t part = (size_t)wrap_row_of(wrap_layout(t, s, n), col);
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
				row += line_rows(t, l);
			}
			row += (long)part;
		}
		if (row >= t->rows) {
			t->top = line;
			t->sub = (int)part;
			scroll_rows(t, -(long)(t->rows - 1));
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
	reveal(t);
	core_redraw();
}

/* Up and Down by a row on the screen (a wrapped line is several), keeping to the column it began in. */
static void caret_vertical(struct text *t, int rows, bool extend) {
	for (; rows != 0; rows += rows < 0 ? 1 : -1) {
		size_t start, length, line = caret_line(t, t->caret, &start, &length);
		const char *s;
		size_t n;
		line_get(t, line, &s, &n);
		size_t col = col_of(s, n, t->caret - start), total = line_columns(s, MIN(n, (size_t)line_max));
		int count = wrap_layout(t, s, n);
		int part = wrap_row_of(count, col);
		if (t->want_col < 0) {
			t->want_col = (int)(col - (size_t)wrap_starts[part]);
		}
		size_t want = (size_t)t->want_col, target_col;
		if (rows > 0) {
			if (part + 1 < count) {
				size_t from = (size_t)wrap_starts[part + 1], to = part + 2 < count ? (size_t)wrap_starts[part + 2] : total;
				size_t room = part + 2 < count ? (to > from ? to - from - 1 : 0) : to - from;
				target_col = from + MIN(want, room);
			} else if (line + 1 < buffer_lines(t->buf)) {
				line++;
				line_get(t, line, &s, &n);
				start = buffer_line_start(t->buf, line);
				size_t whole = line_columns(s, MIN(n, (size_t)line_max));
				int below = wrap_layout(t, s, n);
				size_t to = below > 1 ? (size_t)wrap_starts[1] : whole;
				target_col = MIN(want, below > 1 ? (to > 0 ? to - 1 : 0) : to);
			} else {
				t->caret = buffer_length(t->buf);
				break;
			}
		} else {
			if (part > 0) {
				size_t from = (size_t)wrap_starts[part - 1], to = (size_t)wrap_starts[part];
				target_col = from + MIN(want, to > from ? to - from - 1 : 0);
			} else if (line > 0) {
				line--;
				line_get(t, line, &s, &n);
				start = buffer_line_start(t->buf, line);
				size_t whole = line_columns(s, MIN(n, (size_t)line_max));
				int above = wrap_layout(t, s, n);
				size_t from = (size_t)wrap_starts[above - 1];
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
	reveal(t);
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

static void insert_text(struct text *t, const char *text, size_t length) {
	size_t from, to, caret;
	selection(t, &from, &to);
	if (!buffer_replace(t->buf, from, to - from, text, length, &caret)) {
		notice(t, "That cannot be put in the text");
		return;
	}
	t->caret = t->anchor = caret;
	edited(t, from);
	reveal(t);
	core_redraw();
}

static void delete_range(struct text *t, size_t from, size_t to) {
	size_t caret;
	if (to > from && buffer_replace(t->buf, from, to - from, "", 0, &caret)) {
		t->caret = t->anchor = caret;
		edited(t, from);
		reveal(t);
		core_redraw();
	}
}

static void backspace(struct text *t, bool word) {
	size_t from, to;
	selection(t, &from, &to);
	if (from == to) {
		from = word ? buffer_prev_word(t->buf, to) : buffer_prev_char(t->buf, to);
	}
	delete_range(t, from, to);
}

static void delete_forward(struct text *t, bool word) {
	size_t from, to;
	selection(t, &from, &to);
	if (from == to) {
		to = word ? buffer_next_word(t->buf, from) : buffer_next_char(t->buf, from);
	}
	delete_range(t, from, to);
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

static size_t indent_unit(const struct text *t, char *out, size_t column) {
	if (t->indent_tabs) {
		out[0] = '\t';
		return 1;
	}
	size_t width = (size_t)t->indent_width - column % (size_t)t->indent_width;
	memset(out, ' ', width);
	return width;
}

/* Return: a new line that begins as the one before does, one level further in after an opening bracket or colon. */
static void newline(struct text *t) {
	if (markdown_file(t) && continue_list(t)) {
		return;
	}
	size_t from, to;
	selection(t, &from, &to);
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
		used += indent_unit(t, text + used, 0);
	}
	buffer_break(t->buf);
	insert_text(t, text, used);
	buffer_break(t->buf);
}

/* Tab and Shift+Tab: a level of indentation in, or the lines selected moved in or out. */
static void tab_key(struct text *t, bool back) {
	if (markdown_file(t) && indent_list_line(t, back)) {
		return;
	}
	size_t from, to;
	selection(t, &from, &to);
	size_t first = buffer_line_of(t->buf, from), last = buffer_line_of(t->buf, to);
	if (to > from && buffer_line_start(t->buf, last) == to) {
		last--; /* a selection that ends at the start of a line does not take it in */
	}
	if (first == last && !back && from == to) {
		size_t start, length;
		caret_line(t, from, &start, &length);
		const char *s;
		size_t n;
		line_get(t, first, &s, &n);
		char unit[16];
		size_t used = indent_unit(t, unit, col_of(s, n, from - start));
		insert_text(t, unit, used);
		return;
	}
	if (first == last && !back) {
		insert_text(t, t->indent_tabs ? "\t" : "    ", t->indent_tabs ? 1 : (size_t)MIN(t->indent_width, 4));
		return;
	}
	buffer_group_begin(t->buf);
	size_t caret;
	for (size_t line = last + 1; line-- > first;) {
		size_t start = buffer_line_start(t->buf, line), end = buffer_line_end(t->buf, line);
		if (!back && end > start) {
			char unit[16];
			size_t used = indent_unit(t, unit, 0);
			buffer_replace(t->buf, start, 0, unit, used, &caret);
		} else if (back) {
			size_t take = 0;
			if (buffer_at(t->buf, start) == '\t') {
				take = 1;
			} else {
				while (take < (size_t)t->indent_width && start + take < end && buffer_at(t->buf, start + take) == ' ') {
					take++;
				}
			}
			if (take > 0) {
				buffer_replace(t->buf, start, take, "", 0, &caret);
			}
		}
	}
	buffer_group_end(t->buf);
	/* The lines are still selected, as whole lines. */
	t->anchor = buffer_line_start(t->buf, first);
	t->caret = buffer_line_end(t->buf, last);
	edited(t, t->anchor);
	reveal(t);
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
	selection(t, &from, &to);
	if (from == to) {
		return;
	}
	char *text = buffer_text(t->buf, from, to - from);
	if (text != NULL) {
		core_clipboard_set(text, to - from);
		free(text);
	}
	if (cut) {
		delete_range(t, from, to);
		buffer_break(t->buf);
	} else {
		notice(t, "Copied");
	}
}

static void paste_done(const char *text, size_t length) {
	struct text *t = paste_target;
	paste_target = NULL;
	if (t == NULL || t->buf == NULL) {
		return;
	}
	if (text == NULL || length == 0) {
		say("paste failed");
		notice(t, "Nothing to paste");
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
	selection(t, &from, &to);
	bool address = used > 7 && (memcmp(plain, "http://", 7) == 0 || memcmp(plain, "https://", 8) == 0) &&
		memchr(plain, '\n', used) == NULL && memchr(plain, ' ', used) == NULL;
	if (markdown_file(t) && from != to && address) {
		/* An address pasted over words makes them a link. */
		plain[used] = '\0';
		make_link(t, plain, false);
	} else {
		insert_text(t, plain, used);
	}
	buffer_break(t->buf);
	free(plain);
}

/* The same keys in the bar that finds, replaces and goes to a line. */
static void field_pasted(const char *text, size_t length) {
	struct text *t = paste_target;
	paste_target = NULL;
	if (t == NULL || t->prompt == PROMPT_NONE || text == NULL || length == 0) {
		return;
	}
	field_paste(&t->field, text);
	if (t->prompt == PROMPT_SEARCH) {
		snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
		t->matched = false;
		search_next(t, false);
	}
	core_redraw();
}

static bool field_clipboard_key(struct text *t, xkb_keysym_t sym, unsigned mods) {
	if ((mods & (WIN_CTRL | WIN_ALT)) != WIN_CTRL || (sym != XKB_KEY_c && sym != XKB_KEY_x && sym != XKB_KEY_v)) {
		return false;
	}
	if (sym == XKB_KEY_v) {
		paste_target = t;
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
	paste_target = t;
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
		reveal(t);
		core_redraw();
	} else {
		notice(t, redo ? "Nothing to redo" : "Nothing to undo");
	}
}

/* --- Markdown: the page beside the text, and help with the writing --- */

static bool markdown_file(const struct text *t) {
	return t->lang != NULL && strcmp(lang_name(t->lang), "Markdown") == 0;
}

/* Makes the page from what is in the buffer now, and shows the block the caret is in. */
static void preview_sync(struct text *t) {
	if (t->buf == NULL || t->md == NULL) {
		return;
	}
	if (t->preview_rev != buffer_revision(t->buf)) {
		size_t length = buffer_length(t->buf);
		char *text = length <= (size_t)md_max ? buffer_text(t->buf, 0, length) : NULL;
		if (text != NULL) {
			mdview_reload(t->md, text, length);
			free(text);
			t->preview_line = (size_t)-1;
		}
		t->preview_rev = buffer_revision(t->buf);
	}
	size_t line = buffer_line_of(t->buf, t->caret);
	if (line != t->preview_line) {
		t->preview_line = line;
		mdview_reveal_source(t->md, t->caret);
	}
}

/* A click on the box of a task in the page: the box in the text is ticked or not. */
static void task_toggle(struct text *t, size_t offset) {
	char now = buffer_at(t->buf, offset);
	if (now != ' ' && now != 'x' && now != 'X') {
		return;
	}
	size_t caret;
	buffer_break(t->buf);
	if (buffer_replace(t->buf, offset, 1, now == ' ' ? "x" : " ", 1, &caret)) {
		edited(t, offset);
	}
	buffer_break(t->buf);
	core_redraw();
}

/* The page made from the buffer, with the block the caret is in as it is written. */
static void live_sync(struct text *t) {
	if (t->buf == NULL || t->md == NULL) {
		return;
	}
	if (t->preview_rev != buffer_revision(t->buf)) {
		size_t length = buffer_length(t->buf);
		char *text = length <= (size_t)md_max * 2 ? buffer_text(t->buf, 0, length) : NULL;
		if (text != NULL) {
			mdview_live_set(t->md, text, length, t->caret, t->anchor);
			free(text);
		}
		t->preview_rev = buffer_revision(t->buf);
	} else {
		mdview_live_set(t->md, NULL, 0, t->caret, t->anchor);
	}
}

/* Up and Down by a row of the page, or by a screenful. */
static void live_vertical(struct text *t, int direction, int distance, bool extend) {
	live_sync(t);
	size_t to;
	if (mdview_live_vertical(t->md, direction, distance, &to)) {
		t->caret = to;
	} else {
		t->caret = direction < 0 ? 0 : buffer_length(t->buf);
		mdview_live_column_reset(t->md);
	}
	if (!extend) {
		t->anchor = t->caret;
	}
	buffer_break(t->buf);
	reveal(t);
	core_redraw();
}

/* Home and End: the start and the end of the row of the page the caret is on. */
static void live_row_edge(struct text *t, bool end, bool extend) {
	live_sync(t);
	size_t start, stop;
	if (mdview_live_row_bounds(t->md, &start, &stop)) {
		t->caret = end ? stop : start;
		if (!extend) {
			t->anchor = t->caret;
		}
	}
	buffer_break(t->buf);
	reveal(t);
	core_redraw();
}

static bool live_button(struct text *t, int x, int y, unsigned button, bool pressed, unsigned mods) {
	if (button != BTN_LEFT) {
		return false;
	}
	if (!pressed) {
		t->selecting = false;
		return true;
	}
	live_sync(t);
	if ((mods & WIN_CTRL) != 0 && mdview_follow_link_at(t->md, x, y)) {
		return true;
	}
	size_t task;
	if (mdview_task_at(t->md, x, y, &task)) {
		task_toggle(t, task);
		return true;
	}
	size_t at = mdview_live_offset_at(t->md, x, y);
	long long now = now_ms();
	bool again = t->click_time != 0 && now - t->click_time < 450;
	t->clicks = again && at == t->click_at ? MIN(t->clicks + 1, 3) : 1;
	t->click_time = now;
	t->click_at = at;
	if (t->clicks == 2) {
		select_word(t, at);
	} else if (t->clicks == 3) {
		select_line(t, at);
	} else if ((mods & WIN_SHIFT) != 0) {
		t->caret = at;
	} else {
		t->caret = t->anchor = at;
	}
	t->selecting = true;
	t->want_col = -1;
	mdview_live_column_reset(t->md);
	buffer_break(t->buf);
	reveal(t);
	core_redraw();
	return true;
}

static void live_motion(struct text *t, int x, int y) {
	if (!t->text_cursor) {
		t->text_cursor = true;
		core_cursor(WIN_CURSOR_TEXT);
	}
	if (t->selecting) {
		live_sync(t);
		if (y < 0) {
			mdview_scroll(t->md, -40, false);
		} else if (y > t->last_height - status_height) {
			mdview_scroll(t->md, 40, false);
		}
		t->caret = mdview_live_offset_at(t->md, x, y);
		core_redraw();
	}
}

/* What begins a line of a list or a quote: how far in, how long it is, what it is. */
struct marker {
	size_t indent;       /* blanks before it */
	size_t length;       /* from the start of the line to where the words begin */
	bool ordered, task, quote, empty;
	long number;
	char bullet;         /* - * + or the ) . of a number */
};

static bool line_marker(struct text *t, size_t line, struct marker *m) {
	size_t start = buffer_line_start(t->buf, line), end = buffer_line_end(t->buf, line), at = start;
	*m = (struct marker){0};
	while (at < end && (buffer_at(t->buf, at) == ' ' || buffer_at(t->buf, at) == '\t')) {
		at++;
	}
	m->indent = at - start;
	size_t after_indent = at;
	while (at < end && buffer_at(t->buf, at) == '>') {
		m->quote = true;
		at++;
		if (at < end && buffer_at(t->buf, at) == ' ') {
			at++;
		}
	}
	size_t quote_end = at;
	char c = at < end ? buffer_at(t->buf, at) : 0;
	if ((c == '-' || c == '*' || c == '+') && at + 1 < end + 1 && (at + 1 == end || buffer_at(t->buf, at + 1) == ' ')) {
		m->bullet = c;
		at++;
		if (at < end) {
			at++;
		}
	} else if (isdigit((unsigned char)c)) {
		size_t digits = at;
		long number = 0;
		while (digits < end && isdigit((unsigned char)buffer_at(t->buf, digits)) && digits - at < 9) {
			number = number * 10 + (buffer_at(t->buf, digits) - '0');
			digits++;
		}
		char d = digits < end ? buffer_at(t->buf, digits) : 0;
		if ((d == '.' || d == ')') && (digits + 1 == end || buffer_at(t->buf, digits + 1) == ' ')) {
			m->ordered = true;
			m->number = number;
			m->bullet = d;
			at = digits + 1;
			if (at < end) {
				at++;
			}
		}
	}
	if (m->bullet == 0 && !m->quote) {
		return false;
	}
	if (m->bullet == 0) {
		at = quote_end; /* only a quote */
	} else if (at + 2 < end + 1 && buffer_at(t->buf, at) == '[' && at + 2 < end && buffer_at(t->buf, at + 2) == ']' &&
			(buffer_at(t->buf, at + 1) == ' ' || buffer_at(t->buf, at + 1) == 'x' || buffer_at(t->buf, at + 1) == 'X') &&
			(at + 3 == end || buffer_at(t->buf, at + 3) == ' ')) {
		m->task = true;
		at += 3;
		if (at < end) {
			at++;
		}
	}
	(void)after_indent;
	m->length = at - start;
	m->empty = at >= end;
	return true;
}

/* Return in a list or a quote: the next line has its marker (a number one more, a box not ticked); Return on a marker
 * with nothing after it takes the marker away. False if the line is not one, or the caret is not after its marker. */
static bool continue_list(struct text *t) {
	size_t from, to;
	selection(t, &from, &to);
	if (from != to) {
		return false;
	}
	size_t line = buffer_line_of(t->buf, from), start = buffer_line_start(t->buf, line);
	struct marker m;
	if (!line_marker(t, line, &m) || from < start + m.length) {
		return false;
	}
	if (m.empty && from == buffer_line_end(t->buf, line)) {
		buffer_break(t->buf);
		delete_range(t, start, from);
		buffer_break(t->buf);
		return true;
	}
	char text[400];
	size_t used = 0;
	text[used++] = '\n';
	for (size_t i = 0; i < m.indent && used < 120; i++) {
		text[used++] = buffer_at(t->buf, start + i);
	}
	size_t at = start + m.indent;
	while (at < start + m.length && buffer_at(t->buf, at) == '>' && used < 200) {
		text[used++] = '>';
		at++;
		if (buffer_at(t->buf, at) == ' ') {
			text[used++] = ' ';
			at++;
		}
	}
	if (m.bullet != 0) {
		if (m.ordered) {
			used += (size_t)snprintf(text + used, sizeof(text) - used, "%ld%c ", m.number + 1, m.bullet);
		} else {
			used += (size_t)snprintf(text + used, sizeof(text) - used, "%c ", m.bullet);
		}
		if (m.task) {
			used += (size_t)snprintf(text + used, sizeof(text) - used, "[ ] ");
		}
	}
	buffer_break(t->buf);
	insert_text(t, text, used);
	buffer_break(t->buf);
	return true;
}

/* Tab and Shift+Tab on a line of a list: the whole line one level in or out, the caret staying where it is in its words. */
static bool indent_list_line(struct text *t, bool back) {
	size_t from, to;
	selection(t, &from, &to);
	if (from != to) {
		return false;
	}
	size_t line = buffer_line_of(t->buf, from), start = buffer_line_start(t->buf, line);
	struct marker m;
	if (!line_marker(t, line, &m) || m.bullet == 0) {
		return false;
	}
	size_t caret;
	char unit[16];
	size_t used = indent_unit(t, unit, 0);
	if (!back) {
		if (buffer_replace(t->buf, start, 0, unit, used, &caret)) {
			t->caret = t->anchor = from + used;
		}
	} else {
		size_t take = 0;
		if (buffer_at(t->buf, start) == '\t') {
			take = 1;
		} else {
			while (take < (size_t)t->indent_width && buffer_at(t->buf, start + take) == ' ') {
				take++;
			}
		}
		if (take == 0 || !buffer_replace(t->buf, start, take, "", 0, &caret)) {
			return true;
		}
		t->caret = t->anchor = from - take;
	}
	buffer_break(t->buf);
	edited(t, start);
	reveal(t);
	core_redraw();
	return true;
}

/* Ctrl+B, Ctrl+I: the selection between marks (or taken out of them); with none, a pair of marks and the caret between. */
static void wrap_selection(struct text *t, const char *mark) {
	size_t from, to, caret, n = strlen(mark);
	selection(t, &from, &to);
	if (from == to) {
		char pair[16];
		snprintf(pair, sizeof(pair), "%s%s", mark, mark);
		buffer_break(t->buf);
		if (buffer_replace(t->buf, from, 0, pair, 2 * n, &caret)) {
			t->caret = t->anchor = from + n;
			edited(t, from);
		}
		buffer_break(t->buf);
		return;
	}
	bool wrapped = from >= n && to + n <= buffer_length(t->buf);
	for (size_t i = 0; wrapped && i < n; i++) {
		wrapped = buffer_at(t->buf, from - n + i) == mark[i] && buffer_at(t->buf, to + i) == mark[i];
	}
	char *chosen = buffer_text(t->buf, from, to - from);
	if (chosen == NULL) {
		return;
	}
	buffer_break(t->buf);
	buffer_group_begin(t->buf);
	if (wrapped) {
		buffer_replace(t->buf, to, n, "", 0, &caret);
		buffer_replace(t->buf, from - n, n, "", 0, &caret);
		t->anchor = from - n;
		t->caret = to - n;
	} else {
		char *joined = NULL;
		if (asprintf(&joined, "%s%s%s", mark, chosen, mark) >= 0) {
			buffer_replace(t->buf, from, to - from, joined, strlen(joined), &caret);
			free(joined);
			t->anchor = from + n;
			t->caret = to + n;
		}
	}
	buffer_group_end(t->buf);
	free(chosen);
	edited(t, from);
	buffer_break(t->buf);
	reveal(t);
	core_redraw();
}

/* Ctrl+K: the selection (or nothing) as the words of a link, the address ready to be typed over. */
static void make_link(struct text *t, const char *url, bool select_url) {
	size_t from, to, caret;
	selection(t, &from, &to);
	char *chosen = buffer_text(t->buf, from, to - from);
	char *joined = NULL;
	if (chosen == NULL || asprintf(&joined, "[%s](%s)", chosen, url) < 0) {
		free(chosen);
		return;
	}
	buffer_break(t->buf);
	if (buffer_replace(t->buf, from, to - from, joined, strlen(joined), &caret)) {
		size_t words = to - from, address = from + 1 + words + 2;
		if (select_url) {
			t->anchor = address;
			t->caret = address + strlen(url);
		} else {
			t->anchor = t->caret = from + 1 + words;
		}
		edited(t, from);
	}
	buffer_break(t->buf);
	free(chosen);
	free(joined);
	reveal(t);
	core_redraw();
}

/* --- Search and replace in the text --- */

static void edit_search(struct text *t, bool backward) {
	if (t->needle[0] == '\0') {
		return;
	}
	size_t from, to;
	selection(t, &from, &to);
	size_t start = t->matched ? (backward ? from : to) : t->search_origin, at;
	bool fold = needle_fold(t);
	bool found = buffer_find(t->buf, t->needle, start, backward, fold, &at) ||
		buffer_find(t->buf, t->needle, backward ? buffer_length(t->buf) : 0, backward, fold, &at);
	if (!found) {
		t->matched = false;
		notice(t, "Not found");
		return;
	}
	t->matched = true;
	t->match = at;
	t->anchor = at;
	t->caret = at + strlen(t->needle);
	buffer_break(t->buf);
	reveal(t);
	core_redraw();
}

static void replace_all(struct text *t) {
	size_t length = strlen(t->needle), with = strlen(t->replacement), count = 0, at, from = 0;
	bool fold = needle_fold(t);
	if (length == 0) {
		return;
	}
	/* The places, then the last first, so that the earlier ones stay where they were. */
	size_t *places = NULL, room = 0;
	while (buffer_find(t->buf, t->needle, from, false, fold, &at)) {
		if (count == room) {
			room = room == 0 ? 64 : room * 2;
			size_t *grown = realloc(places, room * sizeof(*places));
			if (grown == NULL) {
				break;
			}
			places = grown;
		}
		places[count++] = at;
		from = at + length;
	}
	buffer_group_begin(t->buf);
	size_t caret = t->caret, first = SIZE_MAX;
	for (size_t i = count; i-- > 0;) {
		if (buffer_replace(t->buf, places[i], length, t->replacement, with, &caret)) {
			first = places[i];
		}
	}
	buffer_group_end(t->buf);
	free(places);
	if (first != SIZE_MAX) {
		t->caret = t->anchor = MIN(caret, buffer_length(t->buf));
		edited(t, first);
		reveal(t);
	}
	notice(t, count == 0 ? "Not found" : count == 1 ? "Replaced 1 match" : "Replaced %zu matches", count);
}

/* --- The file --- */

static bool edit_enter_checked(struct text *t);

static bool edit_enter(struct text *t) {
	bool ok = edit_enter_checked(t);
	say(ok ? "edit on" : "edit refused");
	return ok;
}

static bool edit_enter_checked(struct text *t) {
	if (t->hex) {
		notice(t, "This is not a text file: it cannot be edited here");
		return false;
	}
	if (t->size > (size_t)edit_max) {
		notice(t, "Too big to edit here (%d MB at most)", edit_max >> 20);
		return false;
	}
	if (access(t->path, W_OK) != 0) {
		notice(t, "No permission to write this file");
		return false;
	}
	/* The text as the file has it now, not as the map of it was when it was first shown: the file may have changed since. */
	int fd = open(t->path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	struct stat info;
	if (fd < 0 || fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || (size_t)info.st_size > (size_t)edit_max) {
		if (fd >= 0) {
			close(fd);
		}
		notice(t, "Cannot read the file to edit it");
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
		notice(t, "Not valid UTF-8 text: it cannot be edited here");
		return false;
	}
	t->bom = bom;
	t->disk_time = info.st_mtim;
	t->disk_size = info.st_size;
	t->states_done = 1;
	for (size_t line = 0; line < buffer_lines(buf); line++) {
		if (buffer_line_end(buf, line) - buffer_line_start(buf, line) > (size_t)line_max) {
			buffer_free(buf);
			notice(t, "A line is too long to edit here");
			return false;
		}
	}
	t->buf = buf;
	if (t->md != NULL && !t->show_source) {
		/* From a page: at the top of it. */
		t->top = md_line_of(t, mdview_source_at_top(t->md));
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
	notice(t, markdown_file(t) && t->md != NULL ? "Editing: Ctrl+S saves, Esc closes, Ctrl+P shows the source" : "Editing: Ctrl+S saves, Esc closes");
	return true;
}

/* Reads the file again, as it is on disk, keeping what the person had set. */
static void remap(struct text *t) {
	work_stop(t); /* what it had got to is of the file as it was */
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
	need_line(t, top);
	t->top = MIN(top, t->line_count > 0 ? t->line_count - 1 : 0);
	t->sub = 0;
}

/* The file has been changed, made shorter or put in place of by another since it was read? Then it
 * is read again, here and where the person was. Asked at each key and scroll, never on a timer. */
static void refresh(struct text *t) {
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
	remap(t);
	say("reloaded");
	if (t->notice[0] == '\0') {
		snprintf(t->notice, sizeof(t->notice), "The file changed: shown again");
	}
	core_redraw();
}

/* Where text that was not saved goes when the viewer ends: not lost. */
static void recover(struct text *t) {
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
	snprintf(name, sizeof(name), "%s/%s.%lld", dir, path_base(t->path), (long long)time(NULL));
	int fd = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd >= 0) {
		if (t->bom > 0 && write(fd, "\xef\xbb\xbf", 3) != 3) {
			/* it is written as far as it goes */
		}
		bool ok = buffer_write(t->buf, fd);
		close(fd);
		say("recovered %s %s", name, ok ? "ok" : "failed");
	}
}

static bool disk_changed(const struct text *t) {
	struct stat now;
	return stat(t->path, &now) == 0 && (now.st_size != t->disk_size ||
		now.st_mtim.tv_sec != t->disk_time.tv_sec || now.st_mtim.tv_nsec != t->disk_time.tv_nsec);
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
	if (target == NULL || stat(target, &info) != 0) {
		free(target);
		notice(t, "Cannot save: %s", strerror(errno));
		return false;
	}
	struct file_write file;
	bool in_place = false, ok = file_write_open(&file, target, 0666);
	int fd = ok ? fileno(file.stream) : -1;
	if (!ok && (errno == EACCES || errno == EPERM || errno == EROFS)) {
		fd = open(target, O_WRONLY | O_TRUNC | O_CLOEXEC);
		in_place = ok = fd >= 0;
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
		}
		buffer_saved(t->buf);
		core_modified(false);
		say("saved %s", target);
		notice(t, "Saved%s", in_place ? " (in place: the folder cannot be written to)" : "");
	} else {
		notice(t, "Cannot save: %s", strerror(saved_errno));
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
	t->selecting = false;
	core_modified(false);
	if (quit) {
		core_quit();
		return;
	}
	remap(t);
	if (t->md != NULL && !t->show_source) {
		mdview_show_source(t->md, md_offset_of_line(t, caret_line_now));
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
static bool text_closing(void *state) {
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

static bool confirm_key(struct text *t, xkb_keysym_t sym) {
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
			if (edit_save(t, true) && t->leave_pending) {
				t->leave_pending = false;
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

static void edit_status(const struct text *t, char *out, size_t size) {
	if (t->confirm == CONFIRM_LEAVE) {
		snprintf(out, size, "Save the changes?   S: save   D: discard   Esc: go on editing");
		return;
	}
	if (t->confirm == CONFIRM_OVERWRITE) {
		snprintf(out, size, "The file has changed on disk.   Y: overwrite it   N: do not");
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
	size_t col = line_text != NULL ? line_columns(line_text, t->caret - start) + 1 : 1;
	free(line_text);
	size_t from, to;
	selection(t, &from, &to);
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
	selection(t, &from, &to);
	size_t end = line_off + n;
	if (from == to || to <= line_off || from > end) {
		return false;
	}
	*c0 = from <= line_off ? 0 : line_columns(s, from - line_off);
	*c1 = to > end ? line_columns(s, n) + 1 : line_columns(s, to - line_off);
	return true;
}

/* Under the text of one row of the screen: the line the caret is on, and the selection. */
static void edit_under(struct text *t, const char *s, size_t n, size_t line, size_t line_off, int first, int last, int x64, int y) {
	int cell64 = ui_cell64(), h = ui_px(ui_line_height());
	size_t from, to;
	selection(t, &from, &to);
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
static void edit_over(struct text *t, const char *s, size_t n, size_t line, size_t line_off, int first, int last, bool final_row, int x64, int y) {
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

static long long now_ms(void) {
	struct timespec time;
	clock_gettime(CLOCK_MONOTONIC, &time);
	return (long long)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

/* The byte offset a position in the picture is at. */
static size_t offset_at(struct text *t, int x, int y) {
	int rows = MAX(1, t->rows), row = MIN(MAX((y - t->area_top) / MAX(1, t->line_h), 0), rows - 1);
	size_t line = t->top, total = buffer_lines(t->buf);
	int sub = t->sub, part = 0;
	for (;;) {
		int here = line_rows(t, line);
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
	line_get(t, line, &s, &n);
	int px = ui_px(x);
	long across = px <= t->origin_x_px ? 0 : ((long)(px - t->origin_x_px) * 64 + t->cell64 / 2) / MAX(1, t->cell64);
	int rows_of_line = wrap_layout(t, s, n);
	size_t col = (t->wrap ? (size_t)wrap_starts[MIN(part, rows_of_line - 1)] : (size_t)t->left) + (size_t)across;
	if (t->wrap && part + 1 < rows_of_line) {
		col = MIN(col, (size_t)wrap_starts[part + 1]); /* past the end of a row: at its end */
	}
	return buffer_line_start(t->buf, line) + byte_of(s, n, col);
}

static void select_word(struct text *t, size_t offset) {
	buffer_word_at(t->buf, offset, &t->anchor, &t->caret);
}

static void select_line(struct text *t, size_t offset) {
	size_t line = buffer_line_of(t->buf, offset);
	t->anchor = buffer_line_start(t->buf, line);
	t->caret = line + 1 < buffer_lines(t->buf) ? buffer_line_start(t->buf, line + 1) : buffer_length(t->buf);
}

static bool text_button(void *state, int x, int y, unsigned button, bool pressed, unsigned mods) {
	struct text *t = state;
	if (pressed) {
		work_stop(t);
	}
	if (rendering(t)) {
		bool took = t->prompt == PROMPT_NONE && mdview_button(t->md, x, y, button, pressed);
		size_t ignored;
		mdview_task_clicked(t->md, &ignored); /* a file is not changed from its page: only the text being edited is */
		return took;
	}
	if (live(t) && t->prompt == PROMPT_NONE && t->confirm == CONFIRM_NONE) {
		return live_button(t, x, y, button, pressed, mods);
	}
	if (preview_split(t) && x > t->last_width / 2) {
		bool took = mdview_button(t->md, x, y, button, pressed);
		size_t task;
		if (mdview_task_clicked(t->md, &task)) {
			task_toggle(t, task);
		}
		return took;
	}
	if (button != BTN_LEFT) {
		return false;
	}
	if (!pressed) {
		t->selecting = false;
		return true;
	}
	if (t->hex || t->prompt != PROMPT_NONE || t->confirm != CONFIRM_NONE) {
		return false;
	}
	long long now = now_ms();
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
		select_word(t, at);
	} else if (t->clicks == 3) {
		select_line(t, at);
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

static void text_motion(void *state, int x, int y, unsigned mods) {
	struct text *t = state;
	(void)mods;
	if (live(t)) {
		live_motion(t, x, y);
		return;
	}
	if (rendering(t) || (preview_split(t) && x > t->last_width / 2)) {
		mdview_motion(t->md, x, y);
		return;
	}
	if (t->buf == NULL) {
		return;
	}
	if (t->selecting) {
		/* Past the top or the bottom the text goes on scrolling. */
		if (y < t->area_top) {
			scroll_rows(t, -1);
		} else if (y > t->area_top + t->rows * t->line_h) {
			scroll_rows(t, 1);
		}
		t->caret = offset_at(t, x, y);
		core_redraw();
	}
}

/* --- Keys --- */

static void edit_run_editor(struct text *t) {
	const char *argv[16];
	size_t used = 0;
	for (; editor_command[used] != NULL && used < 14; used++) {
		argv[used] = editor_command[used];
	}
	argv[used++] = t->path;
	argv[used] = NULL;
	core_spawn((char *const *)argv);
}

static bool edit_key(struct text *t, xkb_keysym_t sym, const char *text, unsigned mods) {
	t->notice[0] = '\0';
	bool ctrl = (mods & WIN_CTRL) != 0, shift = (mods & WIN_SHIFT) != 0, alt = (mods & WIN_ALT) != 0;
	if (sym >= XKB_KEY_A && sym <= XKB_KEY_Z) {
		sym += XKB_KEY_a - XKB_KEY_A;
	}
	if (live(t) && sym != XKB_KEY_Up && sym != XKB_KEY_Down && sym != XKB_KEY_Page_Up && sym != XKB_KEY_Page_Down) {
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
			if (markdown_file(t)) {
				wrap_selection(t, "**");
			}
			break;
		case XKB_KEY_i:
			if (markdown_file(t)) {
				wrap_selection(t, "*");
			}
			break;
		case XKB_KEY_k:
			if (markdown_file(t)) {
				size_t a, b;
				selection(t, &a, &b);
				make_link(t, "https://", a != b);
			}
			break;
		case XKB_KEY_p:
			if (t->md != NULL && markdown_file(t)) {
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
		newline(t);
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
		selection(t, &from, &to);
		caret_to(t, !shift && from != to ? from : buffer_prev_char(t->buf, t->caret), shift);
		break;
	}
	case XKB_KEY_Right: {
		size_t from, to;
		selection(t, &from, &to);
		caret_to(t, !shift && from != to ? to : buffer_next_char(t->buf, t->caret), shift);
		break;
	}
	case XKB_KEY_Up:
		if (live(t)) {
			live_vertical(t, -1, 0, shift);
			break;
		}
		caret_vertical(t, -1, shift);
		break;
	case XKB_KEY_Down:
		if (live(t)) {
			live_vertical(t, 1, 0, shift);
			break;
		}
		caret_vertical(t, 1, shift);
		break;
	case XKB_KEY_Page_Up:
		if (live(t)) {
			live_vertical(t, -1, MAX(40, (t->last_height - status_height) * 9 / 10), shift);
			break;
		}
		caret_vertical(t, -MAX(1, t->rows - 1), shift);
		break;
	case XKB_KEY_Page_Down:
		if (live(t)) {
			live_vertical(t, 1, MAX(40, (t->last_height - status_height) * 9 / 10), shift);
			break;
		}
		caret_vertical(t, MAX(1, t->rows - 1), shift);
		break;
	case XKB_KEY_Home:
		if (live(t)) {
			live_row_edge(t, false, shift);
			break;
		}
		caret_to(t, line_home(t, true), shift);
		break;
	case XKB_KEY_End: {
		if (live(t)) {
			live_row_edge(t, true, shift);
			break;
		}
		size_t start, length;
		caret_line(t, t->caret, &start, &length);
		caret_to(t, start + length, shift);
		break;
	}
	case XKB_KEY_F3:
		edit_search(t, shift);
		break;
	default:
		if (text[0] != '\0' && (unsigned char)text[0] >= 0x20 && text[0] != 0x7f) {
			insert_text(t, text, strlen(text));
		}
		break;
	}
	core_redraw();
	return true;
}

/* --- Input -------------------------------------------------------------------------------------------------------- */

/* `s`: the page of a Markdown file, or its source, in the same place. */
static void show_source_toggle(struct text *t) {
	if (!t->show_source) {
		size_t line = md_line_of(t, mdview_source_at_top(t->md));
		need_line(t, line);
		t->top = MIN(line, t->line_count > 0 ? t->line_count - 1 : 0);
		t->sub = 0;
		t->show_source = true;
		say("markdown source");
	} else {
		mdview_show_source(t->md, md_offset_of_line(t, t->top));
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

static bool confirm_key(struct text *t, xkb_keysym_t sym);
static bool edit_key(struct text *t, xkb_keysym_t sym, const char *text, unsigned mods);
static void replace_all(struct text *t);
static void edit_run_editor(struct text *t);

static bool modifier_key(xkb_keysym_t sym) {
	return (sym >= XKB_KEY_Shift_L && sym <= XKB_KEY_Hyper_R) || sym == XKB_KEY_ISO_Level3_Shift;
}

static bool text_key(void *state, xkb_keysym_t sym, const char *text, unsigned mods) {
	struct text *t = state;
	if (t->buf == NULL) {
		t->notice[0] = '\0';
		refresh(t);
	}
	if (t->work != WORK_NONE && !modifier_key(sym)) {
		if (t->prompt == PROMPT_SEARCH && (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) &&
				strcmp(t->needle, t->field.text) == 0) {
			t->prompt = PROMPT_NONE; /* it goes on looking */
			core_redraw();
			return true;
		}
		if (t->prompt == PROMPT_NONE || sym == XKB_KEY_Escape) {
			work_stop(t);
			say("stopped");
			if (t->prompt == PROMPT_NONE && sym == XKB_KEY_Escape) {
				return true;
			}
		}
	}
	if (t->confirm != CONFIRM_NONE) {
		return confirm_key(t, sym);
	}
	if (t->prompt != PROMPT_NONE) {
		if (sym == XKB_KEY_Escape) {
			t->prompt = PROMPT_NONE;
		} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
			if (t->prompt == PROMPT_GOTO) {
				goto_line(t, (size_t)strtoull(t->field.text, NULL, 10));
			} else if (t->prompt == PROMPT_REPLACE) {
				snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
				t->prompt = PROMPT_REPLACE_WITH;
				field_set(&t->field, t->replacement);
				t->field.selected = 0;
				core_redraw();
				return true;
			} else if (t->prompt == PROMPT_REPLACE_WITH) {
				snprintf(t->replacement, sizeof(t->replacement), "%.255s", t->field.text);
				replace_all(t);
			} else {
				snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
				t->matched = true; /* Return goes on from the match it is at */
				search_next(t, false);
			}
			t->prompt = PROMPT_NONE;
		} else if (field_clipboard_key(t, sym, mods)) {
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
	if ((mods & WIN_CTRL) != 0 && (mods & WIN_ALT) == 0 && zoom_key(t, sym)) {
		return true;
	}
	if (rendering(t) && (mods & WIN_CTRL) != 0 && mdview_key(t->md, sym, mods)) {
		return true; /* copy and select all, on the words of the page */
	}
	if (t->buf != NULL) {
		return edit_key(t, sym, text, mods);
	}
	if (mods != 0 && mods != WIN_SHIFT) {
		return false;
	}
	if (zoom_key(t, sym)) {
		return true; /* the plain keys too, as for a picture */
	}
	if (t->md != NULL && sym == XKB_KEY_s && mods == 0) {
		show_source_toggle(t);
		return true;
	}
	if (rendering(t) && mdview_key(t->md, sym, mods)) {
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
	refresh(t);
	work_stop(t);
	if ((mods & WIN_CTRL) != 0) {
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
	if (rendering(t) || live(t) || (preview_split(t) && x > t->last_width / 2)) {
		return mdview_scroll(t->md, delta, wheel);
	}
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
	info_add(out, "Lines", t->complete || t->buf != NULL ? "%zu" : "%zu or more", line_total(t));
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
	.timer = text_timer,
};

/*
 * What the parts of the text viewer share: text.c (the file, its lines, the
 * drawing and the viewer's keys), textfind.c (search, and the work on a large
 * file), textedit.c (the editor) and textmd.c (a Markdown file as a page being
 * edited, and help with writing one).
 */
#ifndef TW_VIEW_TEXT_PARTS_H
#define TW_VIEW_TEXT_PARTS_H

#include <linux/input-event-codes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#include "monotonic.h"
#include "../common/buffer.h"
#include "../common/ui.h"
#include "config.h"
#include "core.h"
#include "highlight.h"
#include "mdview.h"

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
	mode_t disk_mode;            /* for making it again, should it be gone */
	bool disk_gone;              /* asked whether to write over it: it is not there */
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

enum { scan_chunk_size = 1 << 20 };

/* text.c */
size_t text_lines(const struct text *t);
int text_font(void);
void text_zoom(char zoom[24]);
bool find_clear(struct text *t);
bool text_rendering(const struct text *t);
bool text_preview_split(const struct text *t);
bool text_live(const struct text *t);
size_t text_read(const struct text *t, size_t offset, void *out, size_t length);
void text_scan_chunk(struct text *t, char *chunk);
void text_scan_to(struct text *t, size_t target_lines, size_t target_bytes);
bool text_line_get(struct text *t, size_t line, const char **at, size_t *length);
void text_remap(struct text *t);
size_t text_columns(const char *s, size_t n);
extern int *text_wrap_starts;
int text_wrap_layout(const struct text *t, const char *s, size_t n);
int text_wrap_row_of(int rows, size_t col);
int text_line_rows(struct text *t, size_t line);
size_t text_total_rows(struct text *t);
void text_scroll_rows(struct text *t, long rows);
bool text_needle_fold(const struct text *t);

/* textfind.c */
void find_stop(struct text *t);
void find_timer(void *state);
void find_status(const struct text *t, char *out, size_t size);
void find_end(struct text *t);
void find_as_typed(struct text *t);
void find_next(struct text *t, bool backward);
void find_line(struct text *t, size_t number);
void edit_search(struct text *t, bool backward);
void edit_replace_all(struct text *t);

/* textedit.c */
extern struct text *text_paste_target;
void edit_notice(struct text *t, const char *format, ...);
void edit_selection(const struct text *t, size_t *from, size_t *to);
void edit_changed(struct text *t, size_t position);
void edit_reveal(struct text *t);
void edit_insert(struct text *t, const char *text, size_t length);
void edit_delete_range(struct text *t, size_t from, size_t to);
size_t edit_indent_unit(const struct text *t, char *out, size_t column);
bool edit_field_clipboard_key(struct text *t, xkb_keysym_t sym, unsigned mods);
bool edit_enter(struct text *t);
void edit_recover(struct text *t);
bool text_closing(void *state);
bool edit_confirm_key(struct text *t, xkb_keysym_t sym);
void edit_status(const struct text *t, char *out, size_t size);
void edit_under(struct text *t, const char *s, size_t n, size_t line, size_t line_off, int first, int last, int x64, int y);
void edit_over(struct text *t, const char *s, size_t n, size_t line, size_t line_off, int first, int last, bool final_row, int x64, int y);
void edit_click(struct text *t, size_t at, unsigned mods);
bool text_button(void *state, int x, int y, unsigned button, bool pressed, unsigned mods);
void text_motion(void *state, int x, int y, unsigned mods);
void edit_run_editor(struct text *t);
bool edit_key(struct text *t, xkb_keysym_t sym, const char *text, unsigned mods);

/* textmd.c */
size_t textmd_line_of(const struct text *t, size_t offset);
size_t textmd_offset_of_line(const struct text *t, size_t line);
void textmd_attach(struct text *t);
bool textmd_is(const struct text *t);
void textmd_preview_sync(struct text *t);
void textmd_task_toggle(struct text *t, size_t offset);
void textmd_live_sync(struct text *t);
void textmd_live_vertical(struct text *t, int direction, int distance, bool extend);
void textmd_live_row_edge(struct text *t, bool end, bool extend);
bool textmd_live_button(struct text *t, int x, int y, unsigned button, bool pressed, unsigned mods);
void textmd_live_motion(struct text *t, int x, int y);
bool textmd_continue_list(struct text *t);
bool textmd_indent_list_line(struct text *t, bool back);
void textmd_wrap_selection(struct text *t, const char *mark);
void textmd_make_link(struct text *t, const char *url, bool select_url);

/* Width in columns, and bytes to advance, for a nonempty piece of a line. */
static inline int text_step(const char *s, size_t n, size_t column, size_t *length) {
	*length = 1;
	if (*s == '\t') {
		return tab_width - (int)(column % tab_width);
	}
	while (*length < n && ((unsigned char)s[*length] & 0xc0) == 0x80) {
		(*length)++;
	}
	return 1;
}

#endif

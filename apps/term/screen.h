#ifndef TW_TERM_SCREEN_H
#define TW_TERM_SCREEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <vterm.h>
#include "config.h"

enum { query_limit = 256 };

struct line;
struct pen {
	VTermScreenCellAttrs attrs;
	VTermColor fg, bg;
};

struct text_run {
	uint16_t start, end;
	struct pen pen;
};

struct grid {
	struct line **lines;
	int first;
};

struct terminal {
	VTerm *vt;
	VTermState *state;
	struct grid primary, alt;
	struct pen pen, normal;
	bool reverse;
	int first_dirty, end_dirty;
	int rows, cols;
	struct line *lines[history_lines];
	int head, count, offset;
	/* Selection in cells from the oldest stored row. -1 means none. */
	int anchor, tip;
	bool sync;
	void (*synchronize)(bool on);
	void (*bell)(void);
	void (*write)(const char *, size_t, void *);
	struct keyboard_modes {
		unsigned flags, stack[16], depth;
	} modes[2];
	uint64_t pushed;
	size_t bytes;
	bool alternate, visible;
	int mouse, shape;
	VTermPos cursor;
	char title[512];
	size_t used;
	bool title_dirty, title_sent;
	void (*title_changed)(const char *);
	void (*damage)(int first, int end);
};

void term_open(struct terminal *t, int rows, int cols);
void term_close(struct terminal *t);
void term_resize(struct terminal *t, int rows, int cols);
void term_feed(struct terminal *t, const char *bytes, size_t length);
void term_prompt(struct terminal *t, bool older);
char *term_url(struct terminal *t, int index);
void term_scroll(struct terminal *t, int lines);
VTermScreenCell term_cell(struct terminal *t, int row, int col);
const char *term_ascii(struct terminal *t, int row, int *length,
		const struct text_run **runs, int *count);
bool term_same_rows(struct terminal *t, int a, int b);
size_t term_text(VTermScreenCell cell, char *out);
static inline int term_top(const struct terminal *t) {
	return (t->count - t->offset) * t->cols;
}

char *term_copy(struct terminal *t);
void term_select(struct terminal *t, int index, int clicks);
bool term_find(struct terminal *t, const char *query, bool older, bool again);
#endif

#ifndef TW_TERM_ROW_H
#define TW_TERM_ROW_H

#include "screen.h"

/* Text and up to 32 non-default style ranges share an allocation.
 * A zero code is an unwritten column. UINT32_MAX trails a wide glyph.
 * Complex edits switch to individually styled cells until the next erase. */
enum layout { ascii, unicode, rich };
struct line {
	uint16_t cols, capacity;
	uint8_t layout, runs, reserved;
	bool wraps : 1, prompt : 1, tails : 1;
	_Alignas(struct line *) unsigned char data[];
};

const struct text_run *line_styles(const struct line *l);
size_t line_bytes(const struct line *l);
void line_free(struct line *l);
void line_clear(struct line **slot);
bool line_shift(struct line **slot, int col, int cols, int right);
void line_blank(struct line **slot, int col, int end, const struct VTermPen *pen,
		const struct VTermPen *normal);
void line_write(struct line **slot, int col, const char *bytes, int n, const struct VTermPen *pen, const struct VTermPen *normal);
void line_codes(struct line **slot, int col, const uint32_t *chars, int n, int width,
		const struct VTermPen *pen, const struct VTermPen *normal);
void line_put(struct line **slot, int col, const VTermScreenCell *cell, const struct VTermPen *normal);
VTermScreenCell line_cell(const struct line *l, int col, const struct VTermPen *normal);
bool line_equal(const struct line *a, const struct line *b);
void line_cut(struct line *l, int cols);
#endif

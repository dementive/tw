/*
 * What tw-files draws with, in logical pixels: rectangles and text over the
 * picture of the moment, and a one-line text field. Everything is converted
 * to the screen's scale here, so the layout code never sees it.
 */
#ifndef TW_FILES_UI_H
#define TW_FILES_UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

#include "draw.h"

/* The picture drawn on, and the scale of the screen it is for (120 is 1). */
void ui_begin(struct picture *picture, int scale);
int ui_px(int logical);

void ui_fill(int x, int y, int width, int height, uint32_t colour);
/* The same, blended over what is there: alpha 0 to 255. */
void ui_blend(int x, int y, int width, int height, uint32_t colour, int alpha);
/* With corners of `radius`, blended. */
void ui_round(int x, int y, int width, int height, int radius, uint32_t colour, int alpha);
/* A one-pixel outline inside the rectangle. */
void ui_frame(int x, int y, int width, int height, uint32_t colour);

/* Draws a picture already of the size it is to be (in pixels of the screen) in
 * the middle of the box, over what is there, as opaque as `alpha` (0-255). */
struct image;
void ui_image(int x, int y, int width, int height, const struct image *image, int alpha);

/* The same in pixels of the picture, for text set on a grid of its own (the
 * viewer's code and hex dump), where a column is a fraction of a pixel wide. */
void ui_fill_px(int x, int y, int width, int height, uint32_t colour);
void ui_blend_px(int x, int y, int width, int height, uint32_t colour, int alpha);
/* Draws `length` bytes with the top of the line at y, and returns where the
 * pen ended. */
int ui_run_px(int x, int y, const char *text, size_t length, uint32_t colour);
/* The width of `length` bytes in the font and size in use, in 64ths of a pixel of the picture. */
int ui_run_width64(const char *text, size_t length);
/* How far a character of the font in use moves the pen, in 64ths of a pixel
 * (the digit zero: a monospace font has one width). */
int ui_cell64(void);
/* The picture drawn on. */
struct picture *ui_canvas(void);
/* The picture's size in pixels. */
int ui_width_px(void);
int ui_height_px(void);

/* The lines of text are `ui_line_height()` tall at the size in use. */
void ui_font(int size);
int ui_line_height(void);
/* How wide the first `length` bytes are, rounded up. */
int ui_text_width(const char *text, size_t length);
/* Draws on one line whose top is y, cut with "…" to `max_width`; returns how
 * wide it came out. */
int ui_text(int x, int y, const char *text, int max_width, uint32_t colour);
/* The same, with the end of the line kept and the start cut: for paths. */
int ui_text_right(int right, int y, const char *text, int max_width, uint32_t colour);
/* Wrapped to `width` on up to `lines` lines, centred on x_centre, the last
 * cut with "…"; returns how many were drawn. */
int ui_text_wrapped(int x_centre, int y, const char *text, int width, int lines, uint32_t colour);

/* How many lines ui_text_wrapped() would take, up to `lines`. */
int ui_text_lines(const char *text, int width, int lines);

/* A line of text being edited. */
struct field {
	char text[4096];
	size_t length;
	size_t cursor;   /* a byte offset, always at the start of a character */
	size_t selected; /* from here to the cursor, if it differs from it */
	struct { /* where field_draw() last put it, for a click */
		int x, y, width, height, shift, font;
	} drawn;
};
void field_set(struct field *field, const char *text);
/* Inserts typed text, replacing the selection. */
void field_insert(struct field *field, const char *text);
/* Handles a key that edits: arrows, Home, End, Backspace, Delete, with Ctrl a
 * word at a time, and Ctrl+A. False if it is not one. The clipboard's keys are
 * the app's, with these two: */
bool field_key(struct field *field, xkb_keysym_t sym, unsigned mods);
/* What is selected, in a new string, or NULL if nothing is. */
char *field_selection(const struct field *field);
/* Puts in what was pasted: its first line, without the characters that are no
 * text. */
void field_paste(struct field *field, const char *text);
/* A click: if it is in the field as last drawn, the caret goes there, the
 * selection reaching to it with `extend`. False if it is elsewhere. */
bool field_click(struct field *field, int x, int y, bool extend);
/* Draws it in a box of width `width`, scrolled so that the cursor shows. */
void field_draw(struct field *field, int x, int y, int width, int height,
	uint32_t background, uint32_t colour, uint32_t selection);

#endif

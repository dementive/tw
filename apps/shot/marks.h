/*
 * What the editor puts on a picture: arrows, boxes, words, and the squares over
 * what nobody is to read. All of it in the picture's own pixels, drawn at any
 * scale, a part of the picture at a time. No Wayland and no font of its own;
 * unit tested.
 */
#ifndef TW_SHOT_MARKS_H
#define TW_SHOT_MARKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pick.h"

enum mark_kind {
	MARK_ARROW,
	MARK_LINE,
	MARK_BOX,
	MARK_ELLIPSE,
	MARK_PEN,
	MARK_MARKER, /* a highlighter */
	MARK_TEXT,
	MARK_NUMBER,
	MARK_HIDE,
};

struct point {
	float x, y;
};

/* One of them. Those in a list are never changed, but replaced by another, so
 * that every step of the history can share them. */
struct mark {
	int users;
	enum mark_kind kind;
	uint32_t color;       /* 0xRRGGBB */
	float width;          /* of the line, in pixels; the height of text */
	struct point from, to; /* its ends, or two of its corners; text and a number are at `from` */
	struct point *points; /* of a pen and a marker */
	size_t count;
	char *text;
	int number;
	uint32_t seed, hidden[2]; /* of MARK_HIDE: chance, and the two colours it is made of */
	bool on_dark;         /* a marker on a dark page, which it lights up */
};

struct mark *mark_new(enum mark_kind kind);
/* The same again, to be changed. NULL without the memory, as is mark_new(). */
struct mark *mark_again(const struct mark *mark);
struct mark *mark_use(struct mark *mark);
void mark_drop(struct mark *mark);
bool mark_point(struct mark *mark, float x, float y);
void mark_move(struct mark *mark, float dx, float dy);
/* The box it is in, its line and all. */
struct pick_box mark_bounds(const struct mark *mark);
/* True if x,y is on it, or no further from it than `reach`. */
bool mark_hit(const struct mark *mark, float x, float y, float reach);
/*
 * To be called when it is where it is to be, with the picture it is on: some
 * depend on what is under them. A MARK_HIDE takes the two colours that most of
 * that has, and nothing else, so that nothing can be got back.
 */
void mark_look(struct mark *mark, const uint32_t *pixels, int stride, int width, int height);

/* Everything on a picture, and the part of it that is kept. */
struct marks {
	struct mark **all;
	size_t count;
	struct pick_box crop;
	unsigned long serial; /* another for each step there ever was */
};

/* What was, so that it can be again. */
struct history {
	struct marks *steps;
	size_t count, room, at; /* `at`: the one that is now */
	unsigned long made;
};
bool history_begin(struct history *history, struct pick_box crop);
void history_end(struct history *history);
const struct marks *history_now(const struct history *history);
/* Each makes a new step of the present one. A mark handed over is the
 * history's from then on, also where there is no memory for it. */
bool history_add(struct history *history, struct mark *mark);
bool history_replace(struct history *history, size_t at, struct mark *mark);
/* The same without a step: the present one is changed, and has another serial. */
bool history_amend(struct history *history, size_t at, struct mark *mark);
bool history_remove(struct history *history, size_t at);
bool history_crop(struct history *history, struct pick_box crop);
bool history_undo(struct history *history);
bool history_redo(struct history *history);

/*
 * Where they are drawn: a window of `width` x `height` pixels whose upper left
 * one is at x,y of the picture, times `scale`.
 */
struct sheet {
	uint32_t *pixels;
	int stride, width, height;
	double scale, x, y; /* x and y in the sheet's pixels */
};
void mark_draw(const struct sheet *sheet, const struct mark *mark);
/* Draws a line of `width`, with round ends, and a filled shape of at most 8
 * corners, in the picture's pixels: for the icons too. */
void sheet_line(const struct sheet *sheet, const struct point *points, size_t count, float width,
	uint32_t color);
void sheet_shape(const struct sheet *sheet, const struct point *corners, size_t count,
	uint32_t color);
void sheet_disc(const struct sheet *sheet, struct point middle, float radius, uint32_t color);

/*
 * What knows a font. Says how large `text`, whose lines are parted by \n, is at
 * `size` pixels. Makes a picture of the `part` of it, a box in that: how much of
 * each pixel is covered, 0 to 255, to be freed, or NULL. Without a part it is
 * only measured.
 */
extern uint8_t *(*marks_text)(const char *text, int size, const struct pick_box *part,
	int *width, int *height);

#endif

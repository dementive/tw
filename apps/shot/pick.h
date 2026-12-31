/*
 * What a picture is taken of: boxes on a monitor, in its own pixels, and the
 * rows of the picture. No Wayland; unit tested.
 */
#ifndef TW_SHOT_PICK_H
#define TW_SHOT_PICK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "input.h"

struct pick_box {
	int x, y, width, height;
};

struct pick_window {
	uint32_t id;
	bool floating;
	struct pick_box box;
};

/* The part of `box` on a monitor of this size; empty (0 wide) if none is. */
struct pick_box pick_clip(struct pick_box box, int width, int height);
/* The box between two corners, whichever way round, on the monitor. */
struct pick_box pick_between(int x0, int y0, int x1, int y1, int width, int height);
/* The window at a point: a dialog before what it is in front of, the first
 * listed of several. NULL if there is none. */
const struct pick_window *pick_at(const struct pick_window *windows, size_t count,
	int x, int y);
/* A point or an edge at `at` of `from` pixels, among `to` of them: from the
 * pointer's logical pixels to the picture's and back. */
int pick_scale(int at, int from, int to);

/*
 * A box that has been drawn and is still to be changed, as the chooser has it
 * and the editor's crop: taken by an edge, a corner or its middle.
 */
enum {
	PICK_LEFT = 1,
	PICK_RIGHT = 2,
	PICK_TOP = 4,
	PICK_BOTTOM = 8,
	PICK_MOVE = 16,
};
/* What of the box is at a point, edges and corners as far as `reach` from them
 * either way: 0 for nothing. */
int pick_grip(struct pick_box box, int x, int y, int reach);
/* The cursor over a grip, or the crosshair away from one. */
enum seat_cursor pick_cursor(int of);
/* The box after what `grip` names has gone dx,dy: never less than a pixel, nor
 * past the picture's edges. */
struct pick_box pick_pull(struct pick_box box, int grip, int dx, int dy, int width, int height);

/* How a picture's pixels lie in memory. */
enum pick_format {
	PICK_XRGB8888, /* as a word, 0xXXRRGGBB: what everything here is turned into */
	PICK_XBGR8888,
	PICK_XRGB2101010,
	PICK_XBGR2101010,
	PICK_RGB888, /* three bytes, blue first */
	PICK_BGR888, /* three bytes, red first */
	/* Of a screen in HDR: the PQ curve and BT.2020's colours. */
	PICK_XRGB2101010_PQ,
	PICK_XBGR2101010_PQ,
};
size_t pick_format_bytes(enum pick_format format);
/* The same bits, on a screen in HDR. */
enum pick_format pick_format_pq(enum pick_format format);
/* How bright a screen in HDR shows the white of everything ordinary, in cd/m2:
 * said before a row of one is asked for, and 203 (BT.2408) until then. */
void pick_white(int white);
/* A row of `count` pixels as 0xffRRGGBB. What is brighter than white in HDR, or
 * of a colour that sRGB has not, is the nearest there is. */
void pick_row(uint32_t *out, const void *in, enum pick_format format, int count);

#endif

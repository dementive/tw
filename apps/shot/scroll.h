/*
 * All of a window that shows a part at a time: its wheel is turned, a picture
 * taken each time it has come to rest, and one tall one put together of them
 * (stitch.c).
 */
#ifndef TW_SHOT_SCROLL_H
#define TW_SHOT_SCROLL_H

#include <stdbool.h>
#include <stdint.h>

#include "pick.h"
#include "screens.h"

struct scrolled {
	int fd; /* the picture's memory, 0xffRRGGBB */
	int stride, width, height; /* in pixels, `width` of the `stride` being the picture */
	const char *said; /* what is to be told of it; NULL if it went to its end */
};

/*
 * `box` of the screen, in its pixels, with the wheel turned at x,y (logical, on
 * that screen) or, where that is not in it, in its middle. The mouse is put
 * back after. `window` is the window it is of, which has to stay where it is;
 * 0 if none is known. It starts at the top, or `from_here`; a key ends it, and
 * what there is by then is kept. False if there is nothing.
 */
bool scroll_take(struct screen *screen, uint32_t window, struct pick_box box, int x, int y,
	bool from_here, struct scrolled *out);

#endif

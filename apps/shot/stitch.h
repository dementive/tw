/*
 * One tall picture out of many of a window that is scrolled between them. Each
 * is laid where its content says it goes, and not where the wheel was meant to
 * take it: what cannot be placed is refused, so that the picture is never one
 * that was not there. No Wayland; unit tested.
 */
#ifndef TW_SHOT_STITCH_H
#define TW_SHOT_STITCH_H

#include <stdbool.h>
#include <stdint.h>

/* What a picture looks like, small enough to keep and quick to compare. All
 * zero is one not taken. */
struct sight {
	uint32_t *cells;
};
/* Of `width` x `height` pixels, `width` to a row. False without the memory. */
bool sight_take(struct sight *sight, const uint32_t *pixels, int width, int height);
/* How much of the picture differs, in thousandths. */
int sight_changed(const struct sight *a, const struct sight *b, int width, int height);
void sight_free(struct sight *sight);

enum stitch_result {
	STITCH_MOVED, /* laid below what there is */
	STITCH_SAME,  /* it did not move: the end, if it was asked to */
	STITCH_LOST,  /* it is not known where it goes; nothing was changed */
	STITCH_FULL,  /* no room for more */
};

struct stitch;

/* A page of pictures of `width` x `height`, `rows` tall at most. NULL without
 * the memory, which is only taken as it is filled. */
struct stitch *stitch_new(int width, int height, int rows);
/* Lays the next picture, which was scrolled down since the last: `*moved` is by
 * how much. The first is laid as it is. `expected` is what it should have moved
 * by, if that is known (else 0): it decides only between places that are as good
 * as each other, on a page that repeats itself. */
enum stitch_result stitch_add(struct stitch *stitch, const uint32_t *pixels, int expected,
	int *moved);
int stitch_rows(const struct stitch *stitch);
/* What stood still over the page (a header, a bar at the side) is there once,
 * and a scrollbar is cut off. The page is `*width` x `*height` 0xffRRGGBB, the
 * stitch's own width to a row, in the memory of `*fd`, which is the caller's
 * from then on; -1 on failure. The stitch is freed. */
int stitch_finish(struct stitch *stitch, int *width, int *height);

#endif

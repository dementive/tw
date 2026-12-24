/*
 * The editor: a picture in a window, to be cropped, drawn on, copied and saved.
 */
#ifndef TW_SHOT_EDIT_H
#define TW_SHOT_EDIT_H

#include <stdbool.h>
#include <stdint.h>

struct edit_picture {
	const uint32_t *pixels; /* 0xXXRRGGBB, `stride` to a row */
	int stride, width, height;
	bool only_here;   /* it cannot be taken again as easily: leaving asks */
	const char *said; /* to be told of it at first; or NULL */
};

/* Until it is left. True if it was with "Done", saved and copied. */
bool edit_run(const struct edit_picture *picture);

#endif

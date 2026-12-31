#ifndef TW_CLIP_BOX_H
#define TW_CLIP_BOX_H

#include <stdbool.h>
#include <stdint.h>

/* Clip one axis, widening before adding so even off-screen edges fit. */
static inline bool clip_axis(int *start, int *length, int limit) {
	int64_t end = (int64_t)*start + *length;
	if (*start < 0) {
		*start = 0;
	}
	if (end > limit) {
		end = limit;
	}
	if (end <= *start) {
		return false;
	}
	*length = (int)end - *start;
	return true;
}

#endif

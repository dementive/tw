#ifndef TW_WHITE_H
#define TW_WHITE_H

#include <stdbool.h>
#include "color-management-v1-client-protocol.h"

extern const struct wp_color_manager_v1_listener white_manager;

/* One outstanding enquiry per screen. Zero means SDR. */
struct white {
	bool pq;
	int reference;
	void (*done)(void *data, int value);
	void *data;
};

/* The caller owns the description until at least the callback. */
struct wp_image_description_v1 *white_read(struct white *white, struct wp_color_manager_v1 *manager,
	struct wl_output *screen,
	void (*done)(void *, int), void *data);

#endif

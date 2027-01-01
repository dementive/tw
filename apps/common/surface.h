/*
 * The surfaces of tw's apps: the globals each of them needs for one, and a
 * surface with its picture in shared memory at the screen's own scale. What it
 * is on the screen (a layer surface, a window, a lock surface) is the app's.
 */
#ifndef TW_SURFACE_H
#define TW_SURFACE_H

#include <stdbool.h>
#include <stdint.h>

#include "draw.h"

struct wl_buffer;
struct wl_registry;
struct wl_surface;
struct wp_fractional_scale_v1;
struct wp_viewport;

/* All zero is one that is not open. */
struct surface {
	struct wl_surface *wl; /* NULL: not open */
	/* Of the screen it is on, in 120ths; 0 while none has been said, which is
	 * 120. Kept when closed: the best guess for the next time. */
	uint32_t scale;
	struct wp_viewport *viewport;
	struct wp_fractional_scale_v1 *fractional;
	struct wl_buffer *buffer; /* the picture the compositor has */
	void (*rescaled)(void *data);
	void *data;
};

/* To be called with every global the registry announces: binds the compositor,
 * shared memory, viewports and fractional scales. True if it was one of those. */
bool surface_global(struct wl_registry *registry, uint32_t name, const char *interface,
	uint32_t version);
/* The compositor and shared memory are there. */
bool surface_globals(void);
/* Makes the wl_surface. The caller gives it its role and commits. `rescaled`
 * is called with `data` when the screen says another scale. */
void surface_open(struct surface *surface, void (*rescaled)(void *data), void *data);
uint32_t surface_scale(const struct surface *surface);
/* Logical pixels to the picture's. */
int surface_px(const struct surface *surface, int logical);
/* A single reusable frame, only while playing. If still in use, the
 * caller can present a normal one-shot picture without waiting. */
struct frame {
	struct picture picture;
	struct wl_buffer *buffer;
	bool busy;
};
struct picture *frame_get(struct frame *frame, int width, int height);
void frame_show(struct frame *frame, struct surface *surface, int width, int height);
void frame_drop(struct frame *frame);

/* Shows the picture, which is closed with it, at width x height logical pixels. */
void surface_show(struct surface *surface, struct picture *picture, int width, int height);
/*
 * Destroys the surface; its role is destroyed first, by the caller. Not to be
 * called while the compositor's events are being handled: libwayland (1.26)
 * loses a reference to a surface destroyed while an event naming it (the
 * keyboard or the pointer leaving) waits in the queue, and never frees it.
 */
void surface_close(struct surface *surface);
/* Lets go of the globals, so that surface_global() may start again. */
void surfaces_finish(void);

#endif

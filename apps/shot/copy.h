/* Puts a picture on the clipboard (ext-data-control) and leaves it with the
 * compositor, which keeps what was copied for when its program exits. */
#ifndef TW_SHOT_COPY_H
#define TW_SHOT_COPY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { copy_ms = 5000 }; /* as long as the compositor may take to read a picture */

struct wl_display;
struct wl_registry;
struct wl_seat;

/* To be called with every global. True if it was the one for this. */
bool copy_global(struct wl_registry *registry, uint32_t name, const char *interface,
	uint32_t version);
/* The bytes, of the type `mime`, are on the clipboard from now on; they must
 * stay until copy_leave() is done. False if the compositor has no way to. */
bool copy_offer(struct wl_seat *seat, const char *mime, const void *bytes, size_t size);
/* The same, for something that is said in several ways: four at most. */
struct copy_type {
	const char *mime;
	const void *bytes;
	size_t size;
};
bool copy_offer_types(struct wl_seat *seat, const struct copy_type *types, size_t count);
/* Waits, `limit_ms` at most, until the compositor has read them all, so that this
 * program can go. False if it did not, and they go with it. */
bool copy_leave(struct wl_display *display, int limit_ms);
/* Both, over a connection of its own: for the editor, whose window has another. */
bool copy_alone(const char *mime, const void *bytes, size_t size);

#endif

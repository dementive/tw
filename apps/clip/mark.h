/*
 * The signs that a recording goes on, none of which is in the picture: a dot
 * on a screen, a layer surface that lets the mouse through, and the Scroll
 * Lock light of the keyboards.
 */
#ifndef TW_CLIP_MARK_H
#define TW_CLIP_MARK_H

#include <stdbool.h>
#include <stdint.h>

struct wl_output;
struct wl_registry;

/* To be called with every global. True if it was one of these. */
bool mark_global(struct wl_registry *registry, uint32_t name, const char *interface,
	uint32_t version);
/* Shows a dot this large in a corner of a screen (plan_corner()), or in the
 * middle for -1; the one shown before goes. */
void mark_show(struct wl_output *output, int corner, int size, int margin, uint32_t color);
void mark_hide(void);
/* The light on or off, by asking logind, for half a second at most. */
void mark_light(bool on);

#endif

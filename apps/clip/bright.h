/* Whether a screen is in HDR (color-management-v1): its pictures are then not
 * for an ordinary video as they are. */
#ifndef TW_CLIP_BRIGHT_H
#define TW_CLIP_BRIGHT_H

#include <stdbool.h>
#include <stdint.h>

struct wl_display;
struct wl_output;
struct wl_registry;

bool bright_global(struct wl_registry *registry, uint32_t name, const char *interface,
	uint32_t version);
/* Asks and waits for the answer: how bright an HDR screen shows white, in
 * cd/m2, else 0, as with a compositor that knows no HDR (tw says that it does
 * only while a screen is in it). */
int bright_screen(struct wl_display *display, struct wl_output *output);

#endif

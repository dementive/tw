/*
 * What tw-shot lays over a screen: its own picture, or nothing at all, with a
 * shade around what is taken, a line, handles, and on top of it a word and a
 * bar of buttons. All but those two are single pixels the compositor
 * stretches: moving them draws nothing.
 */
#ifndef TW_SHOT_VEIL_H
#define TW_SHOT_VEIL_H

#include <stdbool.h>
#include <stdint.h>

#include "pick.h"
#include "screens.h"

struct wl_buffer;
struct wl_surface;

/* What draws words, for a program that has a font (hud.c). Without it there are
 * none. `scale` is the screen's, in 120ths; the size comes back in logical
 * pixels. */
struct veil_words {
	struct wl_buffer *(*word)(const char *text, int scale, int *width, int *height);
	struct wl_buffer *(*bar)(int bar, int hover, int scale, int *width, int *height);
};
extern const struct veil_words *veil_words;

/* How a screen is to look, in logical pixels. */
struct veil_look {
	struct pick_box box; /* what is taken; 0 wide: nothing yet */
	bool line, handles;
	char word[96]; /* "": none */
	int bar;       /* which one hud.c has; 0: none */
	int hover;     /* the button under the pointer; 0: none */
};

struct veil;

/* Covers the screen with its picture; or, `live`, leaves it as it is. `look` is asked how it is to
 * look now, at most once a frame. NULL if the compositor cannot. */
struct veil *veil_open(struct screen *screen, bool live,
	void (*look)(struct veil *veil, struct veil_look *look));
void veil_close(struct veil *veil);
/* The mouse goes through to what is below, from now on, but for the last pixel
 * at the bottom right: there it is over nothing. The keyboard stays. */
void veil_through(struct veil *veil);
struct screen *veil_screen(const struct veil *veil);
struct wl_surface *veil_surface(const struct veil *veil);
/* In logical pixels; 0 until it is shown. */
int veil_width(const struct veil *veil);
int veil_height(const struct veil *veil);
/* Something of its look may have changed. */
void veil_update(struct veil *veil);
/* It has been on the screen for a frame. */
bool veil_shown(const struct veil *veil);
/* Where the bar is, to tell what the pointer is on; 0 wide if there is none. */
struct pick_box veil_bar(const struct veil *veil);
/* The compositor took one away: its screen went. */
extern bool veil_closed;

struct pick_box veil_to_logical(const struct veil *veil, struct pick_box box);
struct pick_box veil_to_pixels(const struct veil *veil, struct pick_box box);

#endif

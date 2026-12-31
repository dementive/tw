/*
 * The connection to the compositor, its screens with their pictures, and the
 * windows on them. One per program.
 */
#ifndef TW_SHOT_SCREENS_H
#define TW_SHOT_SCREENS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "white.h"
#include "snapshot.h"
#include "grab.h"
#include "pick.h"

struct keys_app;
struct seat_app;

enum {
	windows_most = 256,
};

struct screen {
	struct capture_output monitor;
	uint32_t global;
	struct pick_box place; /* among the screens, logical; 0 wide if not said */
	/* What its colours are, if the compositor says and it is in HDR; else NULL. */
	struct wp_image_description_v1 *colors;
	struct white reading;
	struct grab grab;
	struct pick_window windows[windows_most]; /* in its pixels */
	size_t window_count;
};

/* What the compositor offers. Those after `shm` may be missing. */
extern struct wl_display *display;
extern struct wl_compositor *compositor;
extern struct wl_shm *shm;
extern struct wl_subcompositor *subcompositor;
extern struct wp_viewporter *viewporter;
extern struct wp_single_pixel_buffer_manager_v1 *pixels;
extern struct wp_color_manager_v1 *color_manager;
extern struct zwlr_layer_shell_v1 *layer_shell;
extern struct zwlr_virtual_pointer_manager_v1 *virtual_pointers;

extern struct screen *screens[screens_most];
extern size_t screen_count;
extern bool screen_lost; /* one of them went since */

/* Ends the program, saying why. */
_Noreturn void fail(const char *why);

/* Connects and finds the screens. `keys` may be NULL, for a program that hears
 * none. */
void screens_connect(const struct seat_app *seat, const struct keys_app *keys);
/* Asks what windows there are, and where. */
void screens_windows(void);
/* As of the last screens_windows(): tw says nothing of its windows, nor which
 * screen is in use, while the session is locked. */
bool screens_locked(void);
/* The screen in use. */
struct screen *screens_active(void);
/* The window with the focus, in the pixels of its screen; NULL if there is
 * none on a screen. */
const struct pick_window *screens_require_focused(struct screen **screen);
const struct pick_window *screens_focused(struct screen **screen);
/* Takes the picture of one screen, or with NULL of all: those that cannot be
 * taken are left out, and none at all is a failure. */
void screens_capture(struct screen *only);
/* Handles what the compositor and the keyboard say, waiting for it until then,
 * at most `ms` (-1: as long as it takes). */
void screens_wait(int ms);

#endif

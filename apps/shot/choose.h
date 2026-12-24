/*
 * Choosing what to take: every screen's picture shown on top of itself, and a
 * part of one drawn with the mouse, or a window clicked.
 */
#ifndef TW_SHOT_CHOOSE_H
#define TW_SHOT_CHOOSE_H

#include <stdbool.h>
#include <stdint.h>

#include "pick.h"
#include "screens.h"

struct keys_app;
struct seat_app;
struct wl_surface;

enum choose_end {
	CHOOSE_NONE,   /* Escape, a right click, a screen that went */
	CHOOSE_TAKE,   /* as it is, saved and copied */
	CHOOSE_EDIT,   /* into the editor */
	CHOOSE_SCROLL, /* all of it, scrolled through */
};

struct choice {
	enum choose_end end;
	struct screen *screen;
	struct pick_box box; /* in the screen's pixels */
	uint32_t window;     /* the window that was clicked; 0: a part, or the screen */
	int x, y;            /* the pointer on the screen, logical; -1 if it was not there */
	bool from_here;      /* scrolled from where it is, and not from its top */
};

/* What screens_connect() is to be given. */
extern const struct seat_app choose_seat;
extern const struct keys_app choose_keys;

/*
 * Shows the pictures that were taken and waits for the choice. Without `held`
 * the button let go is the choice. With it what was drawn or clicked stays, to
 * be moved, pulled at its edges, and then edited, taken or scrolled through.
 */
struct choice choose(bool held);

/* While set, hears of every key that is pressed, and of nothing else that is:
 * for a scrolling capture, which goes on with the same keyboard and mouse. */
extern void (*choose_pressed)(void);
/* Where the mouse was last seen, in the logical pixels of a surface. False if it
 * is not over it. */
bool choose_pointer(const struct wl_surface *surface, int *x, int *y);

/* The buttons of the bars (hud.c draws them), by their number from 1. */
enum {
	BAR_START = 1, /* nothing chosen yet */
	BAR_HELD = 2,
};
/* What the button of a bar at x,y does (0: none is there), and which it is. */
enum choose_do {
	DO_NOTHING,
	DO_EDIT,
	DO_TAKE,
	DO_SCROLL,
	DO_CANCEL,
};
extern int (*choose_button)(int bar, int x, int y, enum choose_do *what);

#endif

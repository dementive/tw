/*
 * The seat of tw's apps: the mouse and its cursor, and the keyboard asked
 * for on the app's behalf (keys.h takes it). Positions are logical pixels of
 * the surface the pointer is on. One per program.
 */
#ifndef TW_SEAT_H
#define TW_SEAT_H

#include <stdbool.h>
#include <stdint.h>

struct wl_keyboard;
struct wl_registry;
struct wl_seat;
struct wl_surface;

/* A cursor by name, which the compositor's theme draws, or none at all. */
enum seat_cursor {
	SEAT_CURSOR_DEFAULT,
	SEAT_CURSOR_POINTER, /* a hand */
	SEAT_CURSOR_TEXT,
	SEAT_CURSOR_RESIZE_COLUMN, /* between two columns */
	SEAT_CURSOR_CROSSHAIR,
	SEAT_CURSOR_NONE,
	SEAT_CURSOR_MOVE,
	SEAT_CURSOR_RESIZE_ROW,     /* between two rows */
	SEAT_CURSOR_RESIZE_FALLING, /* a corner: the upper left, the lower right */
	SEAT_CURSOR_RESIZE_RISING,  /* the other two */
};

struct seat_app {
	/* The seat's keyboard, once it has one. NULL: none is asked for. */
	void (*keyboard)(struct wl_keyboard *keyboard);
	/* The rest are optional. The pointer entered, or moved to another pixel. */
	void (*motion)(int x, int y);
	/* The pointer entered; motion() follows. */
	void (*entered)(void);
	void (*leave)(void);
	/* A button (BTN_LEFT ...) went down or up; seat_serial() is this one. */
	void (*button)(int x, int y, uint32_t button, bool pressed);
	/* The wheel or a finger scrolled over x,y, > 0 down. A wheel: `delta` is
	 * notches. A finger: one for every `finger_step` logical pixels. */
	void (*scroll)(int x, int y, int delta, bool wheel);
	/* The same sideways, > 0 right: a wheel tilted, two fingers across. */
	void (*sideways)(int x, int y, int delta, bool wheel);
	int finger_step; /* 0 is 1: the pixels themselves */
};

/* To be called with every global the registry announces: binds the seat and
 * the cursor shapes. True if it was one of those. */
bool seat_global(const struct seat_app *app, struct wl_registry *registry, uint32_t name,
	const char *interface, uint32_t version);
/* The seat, or NULL if the compositor has none that will do. */
struct wl_seat *seat_get(void);
/* The surface the pointer is on, or was last: for an app with several. */
struct wl_surface *seat_surface(void);
/* The keyboard has been asked for. */
bool seat_has_keyboard(void);
/* The cursor over the app's surfaces, from now on. */
void seat_cursor(enum seat_cursor shape);
/* The serial of the last key or button pressed, or of the keyboard coming: what
 * an activation token and the clipboard ask for. */
uint32_t seat_serial(void);
void seat_serial_set(uint32_t serial);
/* Lets go of everything, so that seat_global() may start again. */
void seat_finish(void);

#endif

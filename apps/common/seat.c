#define _GNU_SOURCE
#include <string.h>
#include <wayland-client.h>

#include "cursor-shape-v1-client-protocol.h"
#include "seat.h"

static const struct seat_app *app;
static struct wl_seat *seat;
static struct wl_keyboard *keyboard;
static struct wl_pointer *pointer;
static struct wp_cursor_shape_manager_v1 *cursor_shapes;
static struct wp_cursor_shape_device_v1 *cursor; /* the pointer's */
static uint32_t serial;

static struct wl_surface *over; /* may have been destroyed: only compared */
static int pointer_x = -1, pointer_y = -1;
static uint32_t enter_serial;
static enum seat_cursor shape;
static bool shape_sent; /* what the compositor has is `shape` */
static bool finger;     /* the scroll in progress is a distance, not notches */
static double pending[2]; /* a finger's pixels not yet handed on: down, across */

uint32_t seat_serial(void) {
	return serial;
}

void seat_serial_set(uint32_t to) {
	serial = to;
}

struct wl_seat *seat_get(void) {
	return seat;
}

struct wl_surface *seat_surface(void) {
	return over;
}

bool seat_has_keyboard(void) {
	return keyboard != NULL;
}

/* --- The cursor -------------------------------------------------------------- */

static void cursor_send(void) {
	static const enum wp_cursor_shape_device_v1_shape shapes[] = {
		[SEAT_CURSOR_DEFAULT] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT,
		[SEAT_CURSOR_POINTER] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER,
		[SEAT_CURSOR_TEXT] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT,
		[SEAT_CURSOR_RESIZE_COLUMN] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_COL_RESIZE,
		[SEAT_CURSOR_CROSSHAIR] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR,
		[SEAT_CURSOR_MOVE] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_MOVE,
		[SEAT_CURSOR_RESIZE_ROW] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ROW_RESIZE,
		[SEAT_CURSOR_RESIZE_FALLING] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE,
		[SEAT_CURSOR_RESIZE_RISING] = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE,
	};
	if (pointer == NULL || enter_serial == 0 || shape_sent) {
		return;
	}
	if (shape == SEAT_CURSOR_NONE) {
		wl_pointer_set_cursor(pointer, enter_serial, NULL, 0, 0);
		shape_sent = true;
		return;
	}
	/* A named cursor needs no cursor theme. */
	if (cursor == NULL && cursor_shapes != NULL) {
		cursor = wp_cursor_shape_manager_v1_get_pointer(cursor_shapes, pointer);
	}
	if (cursor != NULL) {
		wp_cursor_shape_device_v1_set_shape(cursor, enter_serial, shapes[shape]);
		shape_sent = true;
	}
}

void seat_cursor(enum seat_cursor to) {
	if (to != shape) {
		shape = to;
		shape_sent = false;
		cursor_send();
	}
}

/* --- The mouse --------------------------------------------------------------- */

static void pointer_enter(void *data, struct wl_pointer *from, uint32_t entered,
		struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y) {
	enter_serial = entered;
	over = surface;
	shape_sent = false; /* the cursor is ours to set on entering */
	pointer_x = wl_fixed_to_int(x);
	pointer_y = wl_fixed_to_int(y);
	cursor_send();
	if (app->entered != NULL) {
		app->entered();
	}
	if (app->motion != NULL) {
		app->motion(pointer_x, pointer_y);
	}
}

static void pointer_leave(void *data, struct wl_pointer *from, uint32_t left,
		struct wl_surface *surface) {
	pointer_x = pointer_y = -1;
	enter_serial = 0;
	pending[0] = pending[1] = 0;
	if (app->leave != NULL) {
		app->leave();
	}
}

static void pointer_motion(void *data, struct wl_pointer *from, uint32_t time,
		wl_fixed_t x, wl_fixed_t y) {
	int new_x = wl_fixed_to_int(x), new_y = wl_fixed_to_int(y);
	if (new_x != pointer_x || new_y != pointer_y) {
		pointer_x = new_x;
		pointer_y = new_y;
		if (app->motion != NULL) {
			app->motion(pointer_x, pointer_y);
		}
	}
}

static void pointer_button(void *data, struct wl_pointer *from, uint32_t pressed_serial,
		uint32_t time, uint32_t button, uint32_t state) {
	serial = pressed_serial;
	if (app->button != NULL) {
		app->button(pointer_x, pointer_y, button, state == WL_POINTER_BUTTON_STATE_PRESSED);
	}
}

/* What is called for a scroll along `axis`, or NULL. */
static void (*scroller(uint32_t axis))(int x, int y, int delta, bool wheel) {
	return axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? app->scroll : app->sideways;
}

/* A wheel's notches come as axis_discrete; the distance sent beside them is
 * left alone. A finger, or a trackpoint, sends only distances, many small ones:
 * they are added up. */
static void pointer_axis(void *data, struct wl_pointer *from, uint32_t time,
		uint32_t axis, wl_fixed_t value) {
	if (axis > WL_POINTER_AXIS_HORIZONTAL_SCROLL || !finger || scroller(axis) == NULL) {
		return;
	}
	int step = app->finger_step > 0 ? app->finger_step : 1;
	pending[axis] += wl_fixed_to_double(value);
	int whole = (int)(pending[axis] / step);
	if (whole != 0) {
		pending[axis] -= (double)whole * step;
		scroller(axis)(pointer_x, pointer_y, whole, false);
	}
}

static void pointer_axis_source(void *data, struct wl_pointer *from, uint32_t source) {
	finger = source == WL_POINTER_AXIS_SOURCE_FINGER ||
		source == WL_POINTER_AXIS_SOURCE_CONTINUOUS;
}

static void pointer_axis_discrete(void *data, struct wl_pointer *from, uint32_t axis,
		int32_t discrete) {
	if (axis <= WL_POINTER_AXIS_HORIZONTAL_SCROLL && discrete != 0 && scroller(axis) != NULL) {
		scroller(axis)(pointer_x, pointer_y, discrete, true);
	}
}

static void pointer_axis_stop(void *data, struct wl_pointer *from, uint32_t time,
		uint32_t axis) {
	if (axis <= WL_POINTER_AXIS_HORIZONTAL_SCROLL) {
		pending[axis] = 0;
	}
}

static void pointer_frame(void *data, struct wl_pointer *from) {
}

static const struct wl_pointer_listener pointer_listener = {
	.enter = pointer_enter,
	.leave = pointer_leave,
	.motion = pointer_motion,
	.button = pointer_button,
	.axis = pointer_axis,
	.frame = pointer_frame,
	.axis_source = pointer_axis_source,
	.axis_stop = pointer_axis_stop,
	.axis_discrete = pointer_axis_discrete,
};

/* --- The seat ---------------------------------------------------------------- */

static void seat_capabilities(void *data, struct wl_seat *from, uint32_t capabilities) {
	if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0 && keyboard == NULL &&
			app->keyboard != NULL) {
		keyboard = wl_seat_get_keyboard(from);
		app->keyboard(keyboard);
	}
	if ((capabilities & WL_SEAT_CAPABILITY_POINTER) != 0 && pointer == NULL) {
		pointer = wl_seat_get_pointer(from);
		wl_pointer_add_listener(pointer, &pointer_listener, NULL);
	}
}

static void seat_name(void *data, struct wl_seat *from, const char *name) {
}

static const struct wl_seat_listener seat_listener = {
	.capabilities = seat_capabilities,
	.name = seat_name,
};

bool seat_global(const struct seat_app *with, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	if (strcmp(interface, wl_seat_interface.name) == 0) {
		/* 5: the wheel's notches, and where a scroll comes from. */
		if (seat == NULL && version >= 5) {
			app = with;
			seat = wl_registry_bind(registry, name, &wl_seat_interface, 5);
			wl_seat_add_listener(seat, &seat_listener, NULL);
		}
		return true;
	}
	if (strcmp(interface, wp_cursor_shape_manager_v1_interface.name) == 0) {
		cursor_shapes = wl_registry_bind(registry, name,
			&wp_cursor_shape_manager_v1_interface, 1);
		return true;
	}
	return false;
}

void seat_finish(void) {
	struct wl_proxy *proxies[] = {
		(struct wl_proxy *)cursor, (struct wl_proxy *)pointer, (struct wl_proxy *)keyboard,
		(struct wl_proxy *)seat, (struct wl_proxy *)cursor_shapes,
	};
	/* Only our side of each: the compositor drops its own with the
	 * connection, and a request to some of these is an error at the
	 * versions bound. */
	for (size_t i = 0; i < sizeof(proxies) / sizeof(proxies[0]); i++) {
		if (proxies[i] != NULL) {
			wl_proxy_destroy(proxies[i]);
		}
	}
	cursor = NULL;
	pointer = NULL;
	keyboard = NULL;
	seat = NULL;
	cursor_shapes = NULL;
	serial = enter_serial = 0;
	pointer_x = pointer_y = -1;
	shape = SEAT_CURSOR_DEFAULT;
	shape_sent = finger = false;
	pending[0] = pending[1] = 0;
}

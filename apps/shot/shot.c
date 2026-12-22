/*
 * tw-shot: a picture of the screen, saved and on the clipboard.
 *
 *   tw-shot screen   the screen that has the focus
 *   tw-shot window   the window that has the focus, as the screen shows it
 *   tw-shot region   a part of a screen drawn with the mouse, or the window
 *                    that is clicked; Return takes the whole screen, Escape
 *                    or a right click none. Started again, it closes.
 *
 * -d says what it does on stderr. It saves a PNG in the pictures folder,
 * says its name on stdout, and ends with 0 only if a picture was taken and
 * saved, so that tw's key says so (src/config.h).
 *
 * For a region the screens are taken first and shown on top of themselves:
 * what is chosen is what was there when the key was pressed, and a menu that
 * closes meanwhile is in the picture. Nothing is drawn: each screen's picture
 * is the very memory it was captured in, and what covers the rest of it are
 * single pixels the compositor stretches.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "config.h"
#include "copy.h"
#include "encode.h"
#include "file.h"
#include "grab.h"
#include "keys.h"
#include "once.h"
#include "path.h"
#include "pick.h"
#include "say.h"
#include "seat.h"
#include "single-pixel-buffer-v1-client-protocol.h"
#include "tw-windows-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum {
	capture_seconds = 10, /* a screen that shows nothing by then never will */
	copy_ms = 5000,
	windows_most = 256,
	screens_most = 16,
	pieces = 8,           /* four of shade, four of line, around what is taken */
};

/* A single colour, stretched over a rectangle. */
struct piece {
	struct wl_surface *wl;
	struct wl_subsurface *sub;
	struct wp_viewport *viewport;
	struct pick_box box; /* where it is; 0 wide: not shown */
};

struct screen {
	struct wl_output *output;
	uint32_t global;
	char name[64];
	struct grab grab;
	struct pick_window windows[windows_most]; /* in its pixels */
	size_t window_count;

	/* The picture shown on top of it. */
	struct wl_surface *wl;
	struct zwlr_layer_surface_v1 *layer;
	struct wp_viewport *viewport;
	int width, height; /* logical; 0: not configured yet */
	struct piece pieces[pieces];
	struct wl_callback *frame; /* the last change is not on the screen yet */
	bool dirty;
};

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_subcompositor *subcompositor;
static struct wl_shm *shm;
static struct wp_viewporter *viewporter;
static struct wp_single_pixel_buffer_manager_v1 *pixels;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct tw_windows_v1 *windows;

static struct screen *screens[screens_most];
static size_t screen_count;

/* What tw said of the windows (tw-windows-v1.xml): each window's place comes
 * right after it. */
static char active_name[64];
static struct {
	uint32_t id, flags;
	char monitor[64];
} latest;
static struct screen *focused_screen;
static struct pick_box focused_box;
static bool windows_said;

/* The choice being made. */
static bool chosen, cancelled;
static struct screen *over; /* the screen with the mouse, or the one drawn on */
static int at_x, at_y;      /* the mouse there, in logical pixels */
static bool pressed, dragging;
static int from_x, from_y;
static struct screen *picture; /* what is taken, and of which screen */
static struct pick_box part;

static _Noreturn void fail(const char *why) {
	fprintf(stderr, "tw-shot: %s\n", why);
	exit(1);
}

/* --- The windows ------------------------------------------------------------- */

static struct screen *screen_named(const char *name) {
	for (size_t i = 0; i < screen_count; i++) {
		if (strcmp(screens[i]->name, name) == 0) {
			return screens[i];
		}
	}
	return NULL;
}

static void windows_monitor(void *data, struct tw_windows_v1 *proxy, const char *name,
		uint32_t shown) {
}

static void windows_window(void *data, struct tw_windows_v1 *proxy, uint32_t id,
		const char *monitor, uint32_t workspace, uint32_t flags, const char *app_id,
		const char *title) {
	latest.id = id;
	latest.flags = flags;
	snprintf(latest.monitor, sizeof(latest.monitor), "%s", monitor);
}

static void windows_place(void *data, struct tw_windows_v1 *proxy, uint32_t id,
		int32_t x, int32_t y, int32_t width, int32_t height) {
	struct screen *screen = id == latest.id ? screen_named(latest.monitor) : NULL;
	if (screen == NULL) {
		return;
	}
	struct pick_box box = {x, y, width, height};
	if ((latest.flags & TW_WINDOWS_V1_FLAGS_FOCUSED) != 0) {
		focused_screen = screen;
		focused_box = box;
	}
	if (screen->window_count < windows_most) {
		screen->windows[screen->window_count++] = (struct pick_window){
			.id = id,
			.floating = (latest.flags & TW_WINDOWS_V1_FLAGS_FLOATING) != 0,
			.box = box,
		};
	}
}

static void windows_active(void *data, struct tw_windows_v1 *proxy, const char *monitor) {
	snprintf(active_name, sizeof(active_name), "%s", monitor);
}

static void windows_done(void *data, struct tw_windows_v1 *proxy) {
	windows_said = true;
}

static void windows_levels(void *data, struct tw_windows_v1 *proxy) {
}

static const struct tw_windows_v1_listener windows_listener = {
	.monitor = windows_monitor,
	.window = windows_window,
	.done = windows_done,
	.levels_changed = windows_levels,
	.place = windows_place,
	.active = windows_active,
};

/* --- What is shown while choosing ---------------------------------------------- */

static struct pick_box to_logical(const struct screen *screen, struct pick_box box) {
	const struct grab *grab = &screen->grab;
	box = pick_clip(box, grab->width, grab->height);
	int x0 = pick_scale(box.x, grab->width, screen->width);
	int y0 = pick_scale(box.y, grab->height, screen->height);
	return (struct pick_box){x0, y0,
		pick_scale(box.x + box.width, grab->width, screen->width) - x0,
		pick_scale(box.y + box.height, grab->height, screen->height) - y0};
}

static struct pick_box to_pixels(const struct screen *screen, struct pick_box box) {
	const struct grab *grab = &screen->grab;
	int x0 = pick_scale(box.x, screen->width, grab->width);
	int y0 = pick_scale(box.y, screen->height, grab->height);
	return (struct pick_box){x0, y0,
		pick_scale(box.x + box.width, screen->width, grab->width) - x0,
		pick_scale(box.y + box.height, screen->height, grab->height) - y0};
}

static const struct pick_window *window_under(const struct screen *screen) {
	return pick_at(screen->windows, screen->window_count,
		pick_scale(at_x, screen->width, screen->grab.width),
		pick_scale(at_y, screen->height, screen->grab.height));
}

/* What would be taken now, in logical pixels: 0 wide if nothing. */
static struct pick_box choice(const struct screen *screen) {
	if (screen != over) {
		return (struct pick_box){0};
	}
	if (dragging) {
		return pick_between(from_x, from_y, at_x, at_y, screen->width, screen->height);
	}
	const struct pick_window *window = window_under(screen);
	return window != NULL ? to_logical(screen, window->box) : (struct pick_box){0};
}

/* True if it is not where it was. */
static bool piece_put(struct piece *piece, struct wl_buffer *color, struct pick_box box) {
	if (box.width <= 0 || box.height <= 0) {
		box = (struct pick_box){0};
	}
	if (memcmp(&box, &piece->box, sizeof(box)) == 0) {
		return false;
	}
	if (box.width == 0) {
		wl_surface_attach(piece->wl, NULL, 0, 0);
	} else {
		if (piece->box.width == 0) {
			wl_surface_attach(piece->wl, color, 0, 0);
			wl_surface_damage_buffer(piece->wl, 0, 0, INT32_MAX, INT32_MAX);
		}
		wp_viewport_set_destination(piece->viewport, box.width, box.height);
		wl_subsurface_set_position(piece->sub, box.x, box.y);
	}
	piece->box = box;
	wl_surface_commit(piece->wl);
	return true;
}

static void screen_show(struct screen *screen);

static void frame_done(void *data, struct wl_callback *callback, uint32_t time) {
	struct screen *screen = data;
	wl_callback_destroy(callback);
	screen->frame = NULL;
	if (screen->dirty) {
		screen_show(screen);
	}
}

static const struct wl_callback_listener frame_listener = {
	.done = frame_done,
};

static struct wl_buffer *color_buffer(uint32_t color) {
	uint32_t alpha = color >> 24;
	uint32_t parts[3];
	for (int i = 0; i < 3; i++) {
		parts[i] = (uint32_t)((uint64_t)(color >> (16 - 8 * i) & 0xff) * alpha * UINT32_MAX /
			(255 * 255));
	}
	return wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(pixels, parts[0], parts[1],
		parts[2], (uint32_t)((uint64_t)alpha * UINT32_MAX / 255));
}

/* Moves the shade and the line to around what would be taken, at most once a
 * frame however fast the mouse reports. */
static void screen_show(struct screen *screen) {
	static struct wl_buffer *shade, *line;
	if (screen->frame != NULL || screen->width == 0) {
		screen->dirty = true;
		return;
	}
	screen->dirty = false;
	if (shade == NULL) {
		shade = color_buffer(shade_color);
		line = color_buffer(line_color);
	}
	int width = screen->width, height = screen->height;
	struct pick_box box = choice(screen);
	int right = box.x + box.width, bottom = box.y + box.height;
	/* Above, below, left and right; with nothing to take, all is "below". */
	const struct pick_box shades[4] = {
		{0, 0, width, box.y},
		{0, bottom, width, height - bottom},
		{0, box.y, box.x, box.height},
		{right, box.y, width - right, box.height},
	};
	/* The line is outside what is taken, over the shade. */
	int thick = box.width > 0 ? line_width : 0;
	const struct pick_box lines[4] = {
		{box.x - thick, box.y - thick, box.width + 2 * thick, thick},
		{box.x - thick, bottom, box.width + 2 * thick, thick},
		{box.x - thick, box.y, thick, box.height},
		{right, box.y, thick, box.height},
	};
	bool changed = false;
	for (int i = 0; i < 4; i++) {
		changed |= piece_put(&screen->pieces[i], shade, shades[i]);
		changed |= piece_put(&screen->pieces[4 + i], line, pick_clip(lines[i], width, height));
	}
	if (!changed) {
		return;
	}
	screen->frame = wl_surface_frame(screen->wl);
	wl_callback_add_listener(screen->frame, &frame_listener, screen);
	wl_surface_commit(screen->wl);
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *layer, uint32_t serial,
		uint32_t width, uint32_t height) {
	struct screen *screen = data;
	zwlr_layer_surface_v1_ack_configure(layer, serial);
	bool first = screen->width == 0;
	if (width == 0 || height == 0) {
		return;
	}
	screen->width = (int)width;
	screen->height = (int)height;
	wp_viewport_set_destination(screen->viewport, screen->width, screen->height);
	if (first) {
		wl_surface_attach(screen->wl, screen->grab.buffer, 0, 0);
		wl_surface_damage_buffer(screen->wl, 0, 0, INT32_MAX, INT32_MAX);
		say("showing %s at %dx%d", screen->name, screen->width, screen->height);
	}
	screen_show(screen);
	wl_surface_commit(screen->wl); /* the answer, if nothing around it changed */
}

/* Its monitor went, with what was to be chosen from. */
static void layer_closed(void *data, struct zwlr_layer_surface_v1 *layer) {
	cancelled = true;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
	.configure = layer_configure,
	.closed = layer_closed,
};

static void screen_open(struct screen *screen) {
	screen->wl = wl_compositor_create_surface(compositor);
	screen->viewport = wp_viewporter_get_viewport(viewporter, screen->wl);
	struct wl_region *all = wl_compositor_create_region(compositor);
	wl_region_add(all, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_set_opaque_region(screen->wl, all);
	wl_region_destroy(all);
	struct wl_region *none = wl_compositor_create_region(compositor);
	for (size_t i = 0; i < pieces; i++) {
		struct piece *piece = &screen->pieces[i];
		piece->wl = wl_compositor_create_surface(compositor);
		piece->sub = wl_subcompositor_get_subsurface(subcompositor, piece->wl, screen->wl);
		piece->viewport = wp_viewporter_get_viewport(viewporter, piece->wl);
		/* The mouse is over the screen, whatever covers it. */
		wl_surface_set_input_region(piece->wl, none);
	}
	wl_region_destroy(none);
	screen->layer = zwlr_layer_shell_v1_get_layer_surface(layer_shell, screen->wl,
		screen->output, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "tw-shot");
	zwlr_layer_surface_v1_set_anchor(screen->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_exclusive_zone(screen->layer, -1);
	zwlr_layer_surface_v1_set_keyboard_interactivity(screen->layer,
		ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
	zwlr_layer_surface_v1_add_listener(screen->layer, &layer_listener, screen);
	wl_surface_commit(screen->wl);
}

static void screen_close(struct screen *screen) {
	if (screen->wl == NULL) {
		return;
	}
	if (screen->frame != NULL) {
		wl_callback_destroy(screen->frame);
		screen->frame = NULL;
	}
	zwlr_layer_surface_v1_destroy(screen->layer);
	for (size_t i = 0; i < pieces; i++) {
		wp_viewport_destroy(screen->pieces[i].viewport);
		wl_subsurface_destroy(screen->pieces[i].sub);
		wl_surface_destroy(screen->pieces[i].wl);
	}
	wp_viewport_destroy(screen->viewport);
	wl_surface_destroy(screen->wl);
	screen->wl = NULL;
}

/* --- The mouse and the keys ------------------------------------------------------ */

static void choose(struct screen *screen, struct pick_box box) {
	box = pick_clip(box, screen->grab.width, screen->grab.height);
	if (box.width > 0) {
		picture = screen;
		part = box;
		chosen = true;
	}
}

static void pointer_motion(int x, int y) {
	struct screen *before = over;
	/* With the button down the mouse stays with the screen it went down on,
	 * also past its edges. */
	for (size_t i = 0; i < screen_count && !pressed; i++) {
		if (screens[i]->wl == seat_surface()) {
			over = screens[i];
		}
	}
	at_x = x;
	at_y = y;
	if (pressed && !dragging && (abs(x - from_x) >= drag_threshold ||
			abs(y - from_y) >= drag_threshold)) {
		dragging = true;
	}
	if (before != NULL && before != over) {
		screen_show(before);
	}
	if (over != NULL) {
		screen_show(over);
	}
}

static void pointer_button(int x, int y, uint32_t button, bool down) {
	if (chosen || over == NULL || over->width == 0) {
		return;
	}
	if (button != BTN_LEFT) {
		cancelled = cancelled || (button == BTN_RIGHT && down);
		return;
	}
	if (down) {
		pressed = true;
		from_x = at_x;
		from_y = at_y;
		return;
	}
	if (!pressed) {
		return;
	}
	if (dragging) {
		choose(over, to_pixels(over, choice(over)));
	} else {
		const struct pick_window *window = window_under(over);
		if (window != NULL) {
			say("window %u", window->id);
			choose(over, window->box);
		}
	}
	pressed = dragging = false;
	screen_show(over);
}

static void key(xkb_keysym_t sym, const char *text, unsigned mods) {
	struct screen *screen = over != NULL ? over : focused_screen != NULL ? focused_screen :
		screens[0];
	switch (sym) {
	case XKB_KEY_Escape:
		cancelled = true;
		break;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
	case XKB_KEY_space:
		choose(screen, (struct pick_box){0, 0, screen->grab.width, screen->grab.height});
		break;
	}
}

static const struct keys_app keys_app = {.key = key};
static const struct seat_app no_input = {0}; /* the seat for its clipboard only */
static const struct seat_app *seat_app = &no_input;
static const struct seat_app region_input = {
	.keyboard = keys_listen,
	.motion = pointer_motion,
	.button = pointer_button,
};

/* --- The globals ----------------------------------------------------------------- */

static void output_geometry(void *data, struct wl_output *output, int32_t x, int32_t y,
		int32_t width, int32_t height, int32_t subpixel, const char *make, const char *model,
		int32_t transform) {
}

static void output_mode(void *data, struct wl_output *output, uint32_t flags,
		int32_t width, int32_t height, int32_t refresh) {
}

static void output_done(void *data, struct wl_output *output) {
}

static void output_scale(void *data, struct wl_output *output, int32_t factor) {
}

static void output_name(void *data, struct wl_output *output, const char *name) {
	struct screen *screen = data;
	snprintf(screen->name, sizeof(screen->name), "%s", name);
}

static void output_description(void *data, struct wl_output *output, const char *text) {
}

static const struct wl_output_listener output_listener = {
	.geometry = output_geometry,
	.mode = output_mode,
	.done = output_done,
	.scale = output_scale,
	.name = output_name,
	.description = output_description,
};

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	if (grab_global(registry, name, interface, version) ||
			copy_global(registry, name, interface, version) ||
			seat_global(seat_app, registry, name, interface, version)) {
		return;
	}
	if (strcmp(interface, wl_compositor_interface.name) == 0 && version >= 4) {
		compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_subcompositor_interface.name) == 0) {
		subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
		viewporter = wl_registry_bind(registry, name, &wp_viewporter_interface, 1);
	} else if (strcmp(interface, wp_single_pixel_buffer_manager_v1_interface.name) == 0) {
		pixels = wl_registry_bind(registry, name,
			&wp_single_pixel_buffer_manager_v1_interface, 1);
	} else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
		layer_shell = wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(interface, tw_windows_v1_interface.name) == 0 && version >= 3) {
		windows = wl_registry_bind(registry, name, &tw_windows_v1_interface, 3);
		tw_windows_v1_add_listener(windows, &windows_listener, NULL);
	} else if (strcmp(interface, wl_output_interface.name) == 0 && version >= 4 &&
			screen_count < screens_most) {
		struct screen *screen = calloc(1, sizeof(*screen));
		if (screen == NULL) {
			fail("out of memory");
		}
		screen->global = name;
		screen->output = wl_registry_bind(registry, name, &wl_output_interface, 4);
		wl_output_add_listener(screen->output, &output_listener, screen);
		screens[screen_count++] = screen;
	}
}

static void registry_remove(void *data, struct wl_registry *registry, uint32_t name) {
	for (size_t i = 0; i < screen_count; i++) {
		if (screens[i]->global == name && screens[i]->wl != NULL) {
			cancelled = true;
		}
	}
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_remove,
};

/* --- Taking it -------------------------------------------------------------------- */

/* Asks for the pictures of all screens, or of one, and waits for them. Of
 * several, those that cannot be taken are left out. */
static void capture(struct screen *only) {
	for (size_t i = 0; i < screen_count; i++) {
		if (only == NULL || screens[i] == only) {
			grab_begin(&screens[i]->grab, screens[i]->output, shm);
		}
	}
	for (;;) {
		size_t waiting = 0, ready = 0;
		for (size_t i = 0; i < screen_count; i++) {
			const struct grab *grab = &screens[i]->grab;
			bool asked = only == NULL || screens[i] == only;
			waiting += asked && !grab->ready && !grab->failed;
			ready += grab->ready;
		}
		if (waiting == 0) {
			if (ready == 0) {
				fail("the screen's picture could not be taken");
			}
			return;
		}
		if (wl_display_dispatch(display) < 0) {
			fail("the compositor is gone");
		}
	}
}

/* Shows the pictures and waits for a part of one to be chosen. */
static void choose_part(void) {
	if (subcompositor == NULL || viewporter == NULL || pixels == NULL || layer_shell == NULL) {
		fail("the compositor lacks something needed to choose a part of the screen");
	}
	seat_cursor(SEAT_CURSOR_CROSSHAIR);
	for (size_t i = 0; i < screen_count; i++) {
		if (screens[i]->grab.ready) {
			screen_open(screens[i]);
		}
	}
	while (!chosen && !cancelled) {
		while (wl_display_prepare_read(display) != 0) {
			wl_display_dispatch_pending(display);
		}
		wl_display_flush(display);
		struct pollfd fds[] = {
			{.fd = wl_display_get_fd(display), .events = POLLIN},
			{.fd = keys_fd(), .events = POLLIN},
		};
		if (poll(fds, LENGTH(fds), -1) < 0 && errno != EINTR) {
			wl_display_cancel_read(display);
			fail("poll");
		}
		if (fds[0].revents != 0) {
			if (wl_display_read_events(display) < 0) {
				fail("the compositor is gone");
			}
		} else {
			wl_display_cancel_read(display);
		}
		if (wl_display_dispatch_pending(display) < 0) {
			fail("the compositor is gone");
		}
		if (fds[1].revents != 0) {
			keys_repeat();
		}
	}
	/* The screen is the user's again before the picture is written. */
	for (size_t i = 0; i < screen_count; i++) {
		screen_close(screens[i]);
	}
	wl_display_flush(display);
}

static void part_row(uint32_t *out, int y, void *data) {
	const struct grab *grab = &picture->grab;
	size_t each = pick_format_bytes(grab->format);
	pick_row(out, grab->pixels + ((size_t)(part.y + y) * (size_t)grab->width +
		(size_t)part.x) * each, grab->format, part.width);
}

/* --- Saving it --------------------------------------------------------------------- */

/* The user's pictures folder, in a new string: the one named in
 * user-dirs.dirs, else ~/Pictures. NULL without a home. */
static char *pictures_folder(void) {
	const char *home = getenv("HOME"), *config = getenv("XDG_CONFIG_HOME");
	if (home == NULL || home[0] != '/') {
		return NULL;
	}
	char *base = config != NULL && config[0] == '/' ? strdup(config) : path_join(home, ".config");
	char *list = base != NULL ? path_join(base, "user-dirs.dirs") : NULL;
	FILE *in = list != NULL ? fopen(list, "re") : NULL;
	char *folder = NULL, *line = NULL;
	size_t room = 0;
	while (in != NULL && folder == NULL && getline(&line, &room, in) > 0) {
		folder = path_user_dir(line, "XDG_PICTURES_DIR", home);
	}
	if (in != NULL) {
		fclose(in);
	}
	free(line);
	free(list);
	free(base);
	return folder != NULL ? folder : path_join(home, "Pictures");
}

/* A new file for the picture, named after the time; its path in a new string.
 * It is made here, empty, so that no other can take the name. */
static char *file_new(const char *folder) {
	char name[256];
	time_t now = time(NULL);
	struct tm local;
	if (localtime_r(&now, &local) == NULL ||
			strftime(name, sizeof(name), file_name, &local) == 0) {
		return NULL;
	}
	for (int i = 1; i < 1000; i++) {
		char suffix[16] = "", *path;
		if (i > 1) {
			snprintf(suffix, sizeof(suffix), "-%d", i);
		}
		if (asprintf(&path, "%s/%s%s.png", folder, name, suffix) < 0) {
			return NULL;
		}
		int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (fd >= 0) {
			close(fd);
			return path;
		}
		free(path);
		if (errno != EEXIST) {
			return NULL;
		}
	}
	return NULL;
}

static bool save(const unsigned char *bytes, size_t size) {
	char *folder = pictures_folder();
	char *path = folder != NULL && file_make_path(folder, 0755) ? file_new(folder) : NULL;
	struct file_write file;
	bool ok = false;
	if (path != NULL) {
		if (file_write_open(&file, path, 0644)) {
			fwrite(bytes, 1, size, file.stream);
			ok = file_write_close(&file);
		}
		if (!ok) {
			unlink(path);
		}
	}
	if (ok) {
		printf("%s\n", path);
	} else {
		fprintf(stderr, "tw-shot: cannot save it in %s: %s\n",
			folder != NULL ? folder : "the pictures folder", strerror(errno));
	}
	free(path);
	free(folder);
	return ok;
}

/* --- The program ------------------------------------------------------------------- */

int main(int argc, char *argv[]) {
	int first = argc > 1 && strcmp(argv[1], "-d") == 0 ? 2 : 1;
	verbose = first == 2;
	const char *what = argc == first + 1 ? argv[first] : "";
	bool region = strcmp(what, "region") == 0, window = strcmp(what, "window") == 0;
	if (!region && !window && strcmp(what, "screen") != 0) {
		fprintf(stderr, "usage: tw-shot [-d] screen|window|region\n");
		return 1;
	}
	if (region && !only_one("tw-shot")) {
		return 1;
	}
	signal(SIGPIPE, SIG_IGN); /* a program that stops reading what is pasted */
	display = wl_display_connect(NULL);
	if (display == NULL) {
		fail("no Wayland display");
	}
	if (region) {
		seat_app = &region_input;
		if (!keys_open(&keys_app)) {
			fail("out of memory");
		}
	}
	alarm(capture_seconds);
	static struct wl_registry *registry; /* kept, as all of these, until the exit */
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	wl_display_roundtrip(display); /* the screens' names */
	if (compositor == NULL || shm == NULL || screen_count == 0 || !grab_globals()) {
		fail("the compositor gives no pictures of its screens");
	}
	if (windows != NULL) {
		tw_windows_v1_list(windows);
		while (!windows_said && wl_display_dispatch(display) >= 0) {
		}
	}
	if (focused_screen == NULL) {
		if (window) {
			fail("no window has the focus");
		}
		focused_screen = screen_named(active_name);
	} else if (screen_named(active_name) != NULL) {
		focused_screen = screen_named(active_name);
	}
	struct screen *active = focused_screen != NULL ? focused_screen : screens[0];

	capture(region ? NULL : active);
	alarm(0);
	if (region) {
		choose_part();
		if (!chosen) {
			say("cancelled");
			return 1;
		}
		only_one_done(); /* the next may be chosen while this one is written */
	} else if (window) {
		choose(active, focused_box);
	} else {
		choose(active, (struct pick_box){0, 0, active->grab.width, active->grab.height});
	}
	if (!chosen) {
		fail("the window is not on the screen");
	}

	size_t size = 0;
	unsigned char *png = png_encode(part_row, NULL, part.width, part.height, compression, &size);
	if (png == NULL) {
		fail("out of memory");
	}
	say("%dx%d at %d,%d of %s, %zu bytes", part.width, part.height, part.x, part.y,
		picture->name, size);
	/* On the clipboard first: writing to the disk may take longer. */
	bool copied = copy_offer(seat_get(), "image/png", png, size);
	wl_display_flush(display);
	bool saved = save(png, size);
	fflush(stdout);
	if (!copied || !copy_leave(display, copy_ms)) {
		fprintf(stderr, "tw-shot: it could not be left on the clipboard\n");
	}
	free(png);
	return saved ? 0 : 1;
}

#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "color-management-v1-client-protocol.h"
#include "copy.h"
#include "keys.h"
#include "once.h"
#include "say.h"
#include "screens.h"
#include "seat.h"
#include "single-pixel-buffer-v1-client-protocol.h"
#include "tw-windows-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

enum {
	capture_seconds = 10, /* a screen that shows nothing by then never will */
};

struct wl_display *display;
struct wl_compositor *compositor;
struct wl_shm *shm;
struct wl_subcompositor *subcompositor;
struct wp_viewporter *viewporter;
struct wp_single_pixel_buffer_manager_v1 *pixels;
struct wp_color_manager_v1 *color_manager;
struct zwlr_layer_shell_v1 *layer_shell;
struct zwlr_virtual_pointer_manager_v1 *virtual_pointers;
static struct zxdg_output_manager_v1 *places;
static int colors_awaited; /* screens that are still to say what theirs are */
static struct tw_windows_v1 *windows;
static struct wl_registry *registry;
static const struct seat_app *seat_app;
static bool has_keys;

struct screen *screens[screens_most];
size_t screen_count;
bool screen_lost;

/* What tw said of the windows (tw-windows-v1.xml): each window's place comes
 * right after it. */
static char active_name[64];
static struct {
	uint32_t id, flags;
	char monitor[64];
} latest;
static struct screen *focused_screen;
static struct pick_window focused;
static bool windows_said;

void fail(const char *why) {
	only_one_done();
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
	struct pick_window window = {
		.id = id,
		.floating = (latest.flags & TW_WINDOWS_V1_FLAGS_FLOATING) != 0,
		.box = {x, y, width, height},
	};
	if ((latest.flags & TW_WINDOWS_V1_FLAGS_FOCUSED) != 0) {
		focused_screen = screen;
		focused = window;
	}
	if (screen->window_count < windows_most) {
		screen->windows[screen->window_count++] = window;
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

void screens_windows(void) {
	if (windows == NULL) {
		return;
	}
	for (size_t i = 0; i < screen_count; i++) {
		screens[i]->window_count = 0;
	}
	focused_screen = NULL;
	active_name[0] = '\0';
	windows_said = false;
	tw_windows_v1_list(windows);
	while (!windows_said) {
		if (wl_display_dispatch(display) < 0) {
			fail("the compositor is gone");
		}
	}
}

bool screens_locked(void) {
	return windows != NULL && active_name[0] == '\0';
}

struct screen *screens_active(void) {
	struct screen *active = screen_named(active_name);
	return active != NULL ? active : focused_screen != NULL ? focused_screen : screens[0];
}

const struct pick_window *screens_focused(struct screen **screen) {
	*screen = focused_screen;
	return focused_screen != NULL ? &focused : NULL;
}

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

static void place_position(void *data, struct zxdg_output_v1 *place, int32_t x, int32_t y) {
	struct screen *screen = data;
	screen->place.x = x;
	screen->place.y = y;
}

static void place_size(void *data, struct zxdg_output_v1 *place, int32_t width, int32_t height) {
	struct screen *screen = data;
	screen->place.width = width;
	screen->place.height = height;
}

static void place_done(void *data, struct zxdg_output_v1 *place) {
}

static void place_name(void *data, struct zxdg_output_v1 *place, const char *name) {
}

static const struct zxdg_output_v1_listener place_listener = {
	.logical_position = place_position,
	.logical_size = place_size,
	.done = place_done,
	.name = place_name,
	.description = place_name,
};

/* Which colours a screen has, which only a compositor with one in HDR says: tw
 * offers this while it has. Of what is said, the curve and the white matter. */
struct colors {
	struct screen *screen;
	bool pq;
	int white;
};

static void colors_numbers(void *data, struct wp_image_description_info_v1 *info, int32_t r_x,
		int32_t r_y, int32_t g_x, int32_t g_y, int32_t b_x, int32_t b_y, int32_t w_x, int32_t w_y) {
}

static void colors_number(void *data, struct wp_image_description_info_v1 *info, uint32_t number) {
}

static void colors_profile(void *data, struct wp_image_description_info_v1 *info, int32_t fd,
		uint32_t size) {
	close(fd);
}

static void colors_curve(void *data, struct wp_image_description_info_v1 *info, uint32_t curve) {
	struct colors *colors = data;
	colors->pq = curve == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ;
}

static void colors_light(void *data, struct wp_image_description_info_v1 *info, uint32_t least,
		uint32_t most, uint32_t white) {
	struct colors *colors = data;
	colors->white = (int)white;
}

static void colors_target(void *data, struct wp_image_description_info_v1 *info, uint32_t least,
		uint32_t most) {
}

static void colors_done(void *data, struct wp_image_description_info_v1 *info) {
	struct colors *colors = data;
	struct screen *screen = colors->screen;
	wp_image_description_info_v1_destroy(info);
	if (colors->pq) {
		screen->grab.white = colors->white > 0 ? colors->white : 203;
		pick_white(screen->grab.white);
		say("%s is in HDR, white at %d", screen->name, screen->grab.white);
	} else {
		wp_image_description_v1_destroy(screen->colors);
		screen->colors = NULL;
	}
	free(colors);
	colors_awaited--;
}

static const struct wp_image_description_info_v1_listener info_listener = {
	.done = colors_done,
	.icc_file = colors_profile,
	.primaries = colors_numbers,
	.primaries_named = colors_number,
	.tf_power = colors_number,
	.tf_named = colors_curve,
	.luminances = colors_light,
	.target_primaries = colors_numbers,
	.target_luminance = colors_target,
	.target_max_cll = colors_number,
	.target_max_fall = colors_number,
};

static void colors_failed(void *data, struct wp_image_description_v1 *description,
		uint32_t cause, const char *text) {
	struct screen *screen = data;
	wp_image_description_v1_destroy(description);
	screen->colors = NULL;
	colors_awaited--;
}

static void colors_ready(void *data, struct wp_image_description_v1 *description,
		uint32_t identity) {
	struct colors *colors = calloc(1, sizeof(*colors));
	if (colors == NULL) {
		fail("out of memory");
	}
	colors->screen = data;
	wp_image_description_info_v1_add_listener(
		wp_image_description_v1_get_information(description), &info_listener, colors);
}

static void colors_ready2(void *data, struct wp_image_description_v1 *description,
		uint32_t identity_hi, uint32_t identity_lo) {
	colors_ready(data, description, identity_lo);
}

static const struct wp_image_description_v1_listener colors_listener = {
	.failed = colors_failed,
	.ready = colors_ready,
	.ready2 = colors_ready2,
};

static void colors_ask(struct screen *screen) {
	struct wp_color_management_output_v1 *output =
		wp_color_manager_v1_get_output(color_manager, screen->output);
	screen->colors = wp_color_management_output_v1_get_image_description(output);
	wp_image_description_v1_add_listener(screen->colors, &colors_listener, screen);
	wp_color_management_output_v1_destroy(output);
	colors_awaited++;
}

static void manager_says(void *data, struct wp_color_manager_v1 *manager, uint32_t what) {
}

static void manager_done(void *data, struct wp_color_manager_v1 *manager) {
}

static const struct wp_color_manager_v1_listener manager_listener = {
	.supported_intent = manager_says,
	.supported_feature = manager_says,
	.supported_tf_named = manager_says,
	.supported_primaries_named = manager_says,
	.done = manager_done,
};

static void registry_global(void *data, struct wl_registry *from, uint32_t name,
		const char *interface, uint32_t version) {
	if (grab_global(from, name, interface, version) ||
			copy_global(from, name, interface, version) ||
			seat_global(seat_app, from, name, interface, version)) {
		return;
	}
	if (strcmp(interface, wl_compositor_interface.name) == 0 && version >= 4) {
		compositor = wl_registry_bind(from, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_subcompositor_interface.name) == 0) {
		subcompositor = wl_registry_bind(from, name, &wl_subcompositor_interface, 1);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(from, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
		viewporter = wl_registry_bind(from, name, &wp_viewporter_interface, 1);
	} else if (strcmp(interface, wp_single_pixel_buffer_manager_v1_interface.name) == 0) {
		pixels = wl_registry_bind(from, name,
			&wp_single_pixel_buffer_manager_v1_interface, 1);
	} else if (strcmp(interface, wp_color_manager_v1_interface.name) == 0) {
		color_manager = wl_registry_bind(from, name, &wp_color_manager_v1_interface, 1);
		wp_color_manager_v1_add_listener(color_manager, &manager_listener, NULL);
	} else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
		layer_shell = wl_registry_bind(from, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name) == 0) {
		virtual_pointers = wl_registry_bind(from, name,
			&zwlr_virtual_pointer_manager_v1_interface, 1);
	} else if (strcmp(interface, zxdg_output_manager_v1_interface.name) == 0) {
		places = wl_registry_bind(from, name, &zxdg_output_manager_v1_interface, 1);
	} else if (strcmp(interface, tw_windows_v1_interface.name) == 0 && version >= 3) {
		windows = wl_registry_bind(from, name, &tw_windows_v1_interface, 3);
		tw_windows_v1_add_listener(windows, &windows_listener, NULL);
	} else if (strcmp(interface, wl_output_interface.name) == 0 && version >= 4 &&
			screen_count < screens_most) {
		struct screen *screen = calloc(1, sizeof(*screen));
		if (screen == NULL) {
			fail("out of memory");
		}
		screen->global = name;
		screen->output = wl_registry_bind(from, name, &wl_output_interface, 4);
		wl_output_add_listener(screen->output, &output_listener, screen);
		screens[screen_count++] = screen;
	}
}

static void registry_remove(void *data, struct wl_registry *from, uint32_t name) {
	for (size_t i = 0; i < screen_count; i++) {
		screen_lost = screen_lost || screens[i]->global == name;
	}
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_remove,
};

void screens_connect(const struct seat_app *seat, const struct keys_app *keys) {
	display = wl_display_connect(NULL);
	if (display == NULL) {
		fail("no Wayland display");
	}
	seat_app = seat;
	has_keys = keys != NULL;
	if (has_keys && !keys_open(keys)) {
		fail("out of memory");
	}
	alarm(capture_seconds);
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (places != NULL && virtual_pointers != NULL && has_keys) {
		/* Where each is among the others: for the pointer, which is put
		 * somewhere on all of them together. */
		for (size_t i = 0; i < screen_count; i++) {
			struct zxdg_output_v1 *place =
				zxdg_output_manager_v1_get_xdg_output(places, screens[i]->output);
			zxdg_output_v1_add_listener(place, &place_listener, screens[i]);
		}
	}
	for (size_t i = 0; i < screen_count && color_manager != NULL; i++) {
		colors_ask(screens[i]);
	}
	wl_display_roundtrip(display); /* the screens' names */
	while (colors_awaited > 0 && wl_display_dispatch(display) >= 0) {
	}
	if (compositor == NULL || shm == NULL || screen_count == 0 || !grab_globals()) {
		fail("the compositor gives no pictures of its screens");
	}
	alarm(0);
}

/* --- Pictures and waiting ----------------------------------------------------------- */

void screens_capture(struct screen *only) {
	if (screens_locked()) {
		fail("the session is locked");
	}
	alarm(capture_seconds);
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
			alarm(0);
			return;
		}
		if (wl_display_dispatch(display) < 0) {
			fail("the compositor is gone");
		}
	}
}

void screens_wait(int ms) {
	while (wl_display_prepare_read(display) != 0) {
		if (wl_display_dispatch_pending(display) < 0) {
			fail("the compositor is gone");
		}
		ms = 0; /* something was said already */
	}
	wl_display_flush(display);
	struct pollfd fds[] = {
		{.fd = wl_display_get_fd(display), .events = POLLIN},
		{.fd = has_keys ? keys_fd() : -1, .events = POLLIN},
	};
	if (poll(fds, 2, ms) < 0 && errno != EINTR) {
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

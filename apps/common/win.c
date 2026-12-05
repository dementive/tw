#define _GNU_SOURCE
#include <errno.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <wayland-client.h>

#include "content-type-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "keys.h"
#include "seat.h"
#include "viewporter-client-protocol.h"
#include "win.h"
#include "xdg-shell-client-protocol.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

static const struct win_app *app;
static bool verbose;

static void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *format, ...) {
	if (verbose) {
		va_list args;
		va_start(args, format);
		vfprintf(stderr, format, args);
		va_end(args);
		fputc('\n', stderr);
	}
}

static struct wl_display *display;
static struct wl_registry *registry;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm_base;
static struct wp_viewporter *viewporter;
static struct wp_fractional_scale_manager_v1 *scale_manager;
static struct zwp_idle_inhibit_manager_v1 *inhibit_manager;
static struct zwp_idle_inhibitor_v1 *inhibitor;
static struct wp_content_type_manager_v1 *content_manager;
static struct wp_content_type_v1 *content_type;
static bool want_inhibit, want_video, want_fullscreen;
static struct wl_data_device_manager *data_manager;
static struct wl_data_device *data_device;

static struct wl_surface *surface;
static struct xdg_surface *xdg_surface;
static struct xdg_toplevel *toplevel;
static struct wp_viewport *viewport;
static struct wp_fractional_scale_v1 *fractional;
static struct wl_buffer *buffer;
static bool configured, dirty, running, closing;
static int width, height; /* logical, as the compositor sized the window */
static uint32_t scale = 120;
static int timer_fd = -1;

int win_px(int logical) {
	return (logical * (int)scale + 60) / 120;
}

int win_scale(void) {
	return (int)scale;
}

void win_redraw(void) {
	dirty = true;
}

void win_quit(void) {
	running = false;
}

void win_timer(int ms) {
	struct itimerspec spec = {.it_value = {ms / 1000, (long)(ms % 1000) * 1000000}};
	if (timer_fd >= 0) {
		timerfd_settime(timer_fd, 0, &spec, NULL);
	}
}

void win_inhibit(bool on) {
	want_inhibit = on;
	if (surface == NULL || inhibit_manager == NULL) {
		return;
	}
	if (on && inhibitor == NULL) {
		inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(inhibit_manager, surface);
	} else if (!on && inhibitor != NULL) {
		zwp_idle_inhibitor_v1_destroy(inhibitor);
		inhibitor = NULL;
	}
	if (display != NULL) {
		wl_display_flush(display);
	}
}

void win_content_video(bool on) {
	want_video = on;
	if (surface == NULL || content_manager == NULL) {
		return;
	}
	if (content_type == NULL) {
		content_type = wp_content_type_manager_v1_get_surface_content_type(content_manager, surface);
	}
	wp_content_type_v1_set_content_type(content_type, on ? WP_CONTENT_TYPE_V1_TYPE_VIDEO : WP_CONTENT_TYPE_V1_TYPE_NONE);
	if (display != NULL) {
		wl_display_flush(display);
	}
}

void win_fullscreen(bool on) {
	want_fullscreen = on;
	if (toplevel == NULL) {
		return;
	}
	if (on) {
		xdg_toplevel_set_fullscreen(toplevel, NULL);
	} else {
		xdg_toplevel_unset_fullscreen(toplevel);
	}
}

bool win_is_fullscreen(void) {
	return want_fullscreen;
}

void win_title(const char *title) {
	if (toplevel != NULL) {
		xdg_toplevel_set_title(toplevel, title);
	}
}

/* --- The picture ------------------------------------------------------------- */

static void paint(void) {
	dirty = false;
	if (!configured) {
		return;
	}
	font_open(app->font, verbose); /* once */
	struct picture picture;
	if (!picture_open(&picture, win_px(width), win_px(height))) {
		fprintf(stderr, "%s: no memory for the picture\n", program_invocation_short_name);
		running = false;
		return;
	}
	app->draw(&picture, width, height);
	struct wl_buffer *drawn = picture_close(&picture, shm);
	wl_surface_attach(surface, drawn, 0, 0);
	if (viewport != NULL) {
		wp_viewport_set_destination(viewport, width, height);
	}
	wl_surface_damage_buffer(surface, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_commit(surface);
	if (buffer != NULL) {
		wl_buffer_destroy(buffer);
	}
	buffer = drawn;
	say("draw %dx%d", win_px(width), win_px(height));
}

static void wm_ping(void *data, struct xdg_wm_base *base, uint32_t serial) {
	xdg_wm_base_pong(base, serial);
}

static const struct xdg_wm_base_listener wm_listener = {
	.ping = wm_ping,
};

static void surface_configure(void *data, struct xdg_surface *from, uint32_t serial) {
	xdg_surface_ack_configure(from, serial);
	if (!configured) {
		configured = true;
		dirty = true;
	}
}

static const struct xdg_surface_listener surface_listener = {
	.configure = surface_configure,
};

static void toplevel_configure(void *data, struct xdg_toplevel *from, int32_t new_width,
		int32_t new_height, struct wl_array *states) {
	/* 0 is "your choice": keep the size the window has. */
	if (new_width > 0 && new_height > 0 && (new_width != width || new_height != height)) {
		width = new_width;
		height = new_height;
		dirty = true;
		if (app->resize != NULL) {
			app->resize(width, height);
		}
		say("size %dx%d", width, height);
	}
}

/* Acted on once the events read with this one are handled, as box.c does:
 * events about the surface may be waiting behind it. */
static void toplevel_close(void *data, struct xdg_toplevel *from) {
	closing = true;
}

static void toplevel_bounds(void *data, struct xdg_toplevel *from, int32_t w, int32_t h) {
}

static void toplevel_capabilities(void *data, struct xdg_toplevel *from, struct wl_array *caps) {
}

static const struct xdg_toplevel_listener toplevel_listener = {
	.configure = toplevel_configure,
	.close = toplevel_close,
	.configure_bounds = toplevel_bounds,
	.wm_capabilities = toplevel_capabilities,
};

static void scale_preferred(void *data, struct wp_fractional_scale_v1 *object, uint32_t value) {
	if (value != scale && value != 0) {
		scale = value;
		dirty = true;
	}
}

static const struct wp_fractional_scale_v1_listener scale_listener = {
	.preferred_scale = scale_preferred,
};

void win_open(void) {
	surface = wl_compositor_create_surface(compositor);
	xdg_surface = xdg_wm_base_get_xdg_surface(wm_base, surface);
	xdg_surface_add_listener(xdg_surface, &surface_listener, NULL);
	toplevel = xdg_surface_get_toplevel(xdg_surface);
	xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
	xdg_toplevel_set_app_id(toplevel, app->app_id);
	xdg_toplevel_set_title(toplevel, app->title);
	xdg_toplevel_set_min_size(toplevel, 480, 320);
	width = app->width;
	height = app->height;
	if (viewporter != NULL && scale_manager != NULL) {
		viewport = wp_viewporter_get_viewport(viewporter, surface);
		fractional = wp_fractional_scale_manager_v1_get_fractional_scale(scale_manager, surface);
		wp_fractional_scale_v1_add_listener(fractional, &scale_listener, NULL);
	}
	if (want_fullscreen) {
		xdg_toplevel_set_fullscreen(toplevel, NULL);
	}
	win_inhibit(want_inhibit);
	win_content_video(want_video);
	wl_surface_commit(surface);
}

/* --- Keys and the mouse ------------------------------------------------------ */

_Static_assert(WIN_CTRL == (int)KEYS_CTRL && WIN_ALT == (int)KEYS_ALT &&
	WIN_SHIFT == (int)KEYS_SHIFT, "what is held is handed on as it is");
_Static_assert(WIN_CURSOR_DEFAULT == (int)SEAT_CURSOR_DEFAULT &&
	WIN_CURSOR_POINTER == (int)SEAT_CURSOR_POINTER && WIN_CURSOR_TEXT == (int)SEAT_CURSOR_TEXT &&
	WIN_CURSOR_RESIZE_COLUMN == (int)SEAT_CURSOR_RESIZE_COLUMN, "the cursors are the seat's");

static void key(xkb_keysym_t sym, const char *text, unsigned mods) {
	app->key(sym, text, mods);
}

static void keyboard_entered(void) {
	say("keyboard");
}

static const struct keys_app keys = {
	.key = key,
	.entered = keyboard_entered,
};

void win_cursor(enum win_cursor shape) {
	seat_cursor((enum seat_cursor)shape);
}

static void motion(int x, int y) {
	app->motion(x, y, keys_mods());
}

static void leave(void) {
	app->motion(-1, -1, 0);
}

static void button(int x, int y, uint32_t which, bool pressed) {
	app->button(x, y, which, pressed, keys_mods());
}

static void scroll(int x, int y, int delta, bool wheel) {
	app->scroll(x, y, delta, wheel, keys_mods());
}

static const struct seat_app seat = {
	.keyboard = keys_listen,
	.motion = motion,
	.leave = leave,
	.button = button,
	.scroll = scroll,
};

/* --- The clipboard ------------------------------------------------------------ */

struct offer {
	char **types;
	size_t count;
};

static struct wl_data_offer *selection; /* what the clipboard has, if anything */
static struct wl_data_source *source;   /* the clipboard when it is ours */
static struct win_mime *given;          /* what `source` offers */
static size_t given_count;

static void given_free(void) {
	for (size_t i = 0; i < given_count; i++) {
		free((char *)given[i].type);
		free((char *)given[i].data);
	}
	free(given);
	given = NULL;
	given_count = 0;
}

static void offer_mime(void *data, struct wl_data_offer *from, const char *type) {
	struct offer *offer = data;
	char **grown = realloc(offer->types, (offer->count + 1) * sizeof(*grown));
	char *copy = strdup(type);
	if (grown == NULL || copy == NULL) {
		free(copy);
		return;
	}
	offer->types = grown;
	offer->types[offer->count++] = copy;
}

static const struct wl_data_offer_listener offer_listener = {
	.offer = offer_mime,
};

static void offer_drop(struct wl_data_offer *from) {
	struct offer *offer = wl_data_offer_get_user_data(from);
	for (size_t i = 0; offer != NULL && i < offer->count; i++) {
		free(offer->types[i]);
	}
	if (offer != NULL) {
		free(offer->types);
		free(offer);
	}
	wl_data_offer_destroy(from);
}

static void device_data_offer(void *data, struct wl_data_device *from, struct wl_data_offer *made) {
	/* The record of its types is the listener's data, and is got back with
	 * wl_data_offer_get_user_data(). */
	struct offer *offer = calloc(1, sizeof(*offer));
	wl_data_offer_add_listener(made, &offer_listener, offer);
}

static void device_selection(void *data, struct wl_data_device *from, struct wl_data_offer *offer) {
	if (selection != NULL) {
		offer_drop(selection);
	}
	selection = offer;
}

/* Drag and drop is not taken yet: the offers that come with it are let go. */
static void device_enter(void *data, struct wl_data_device *from, uint32_t serial,
		struct wl_surface *entered, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer) {
	if (offer != NULL) {
		offer_drop(offer);
	}
}

static void device_leave(void *data, struct wl_data_device *from) {
}

static void device_motion(void *data, struct wl_data_device *from, uint32_t time, wl_fixed_t x,
		wl_fixed_t y) {
}

static void device_drop(void *data, struct wl_data_device *from) {
}

static const struct wl_data_device_listener device_listener = {
	.data_offer = device_data_offer,
	.enter = device_enter,
	.leave = device_leave,
	.motion = device_motion,
	.drop = device_drop,
	.selection = device_selection,
};

static void source_target(void *data, struct wl_data_source *from, const char *type) {
}

static void source_send(void *data, struct wl_data_source *from, const char *type, int32_t fd) {
	for (size_t i = 0; i < given_count; i++) {
		if (strcmp(given[i].type, type) == 0) {
			const char *at = given[i].data;
			size_t left = strlen(at);
			while (left > 0) {
				ssize_t wrote = write(fd, at, left);
				if (wrote <= 0) {
					break;
				}
				at += wrote;
				left -= (size_t)wrote;
			}
		}
	}
	close(fd);
}

static void source_cancelled(void *data, struct wl_data_source *from) {
	/* Another program took the clipboard. */
	if (from == source) {
		source = NULL;
		given_free();
	}
	wl_data_source_destroy(from);
}

static void source_nothing(void *data, struct wl_data_source *from) {
}

static void source_action(void *data, struct wl_data_source *from, uint32_t action) {
}

static const struct wl_data_source_listener source_listener = {
	.target = source_target,
	.send = source_send,
	.cancelled = source_cancelled,
	.dnd_drop_performed = source_nothing,
	.dnd_finished = source_nothing,
	.action = source_action,
};

bool win_clipboard_set(const struct win_mime *types, size_t count) {
	if (data_manager == NULL || data_device == NULL || count == 0) {
		return false;
	}
	struct win_mime *copy = calloc(count, sizeof(*copy));
	if (copy == NULL) {
		return false;
	}
	for (size_t i = 0; i < count; i++) {
		copy[i].type = strdup(types[i].type);
		copy[i].data = strdup(types[i].data);
	}
	struct wl_data_source *made = wl_data_device_manager_create_data_source(data_manager);
	wl_data_source_add_listener(made, &source_listener, NULL);
	for (size_t i = 0; i < count; i++) {
		wl_data_source_offer(made, copy[i].type);
	}
	/* The old source is cancelled by the compositor when this one is set. */
	given_free();
	given = copy;
	given_count = count;
	source = made;
	wl_data_device_set_selection(data_device, made, seat_serial());
	wl_display_flush(display);
	return true;
}

void win_clipboard_clear(void) {
	if (source != NULL && data_device != NULL) {
		wl_data_device_set_selection(data_device, NULL, seat_serial());
		wl_data_source_destroy(source);
		source = NULL;
		given_free();
		wl_display_flush(display);
	}
}

bool win_clipboard_has(const char *type) {
	if (source != NULL) {
		for (size_t i = 0; i < given_count; i++) {
			if (strcmp(given[i].type, type) == 0) {
				return true;
			}
		}
		return false;
	}
	struct offer *offer = selection != NULL ? wl_data_offer_get_user_data(selection) : NULL;
	for (size_t i = 0; offer != NULL && i < offer->count; i++) {
		if (strcmp(offer->types[i], type) == 0) {
			return true;
		}
	}
	return false;
}

char *win_clipboard_get(const char *type, size_t *length) {
	*length = 0;
	if (!win_clipboard_has(type)) {
		return NULL;
	}
	if (source != NULL) {
		for (size_t i = 0; i < given_count; i++) {
			if (strcmp(given[i].type, type) == 0) {
				*length = strlen(given[i].data);
				return strdup(given[i].data);
			}
		}
		return NULL;
	}
	int fds[2];
	if (pipe2(fds, O_CLOEXEC) != 0) {
		return NULL;
	}
	wl_data_offer_receive(selection, type, fds[1]);
	close(fds[1]);
	wl_display_flush(display);
	char *text = NULL;
	size_t used = 0, room = 0;
	for (;;) {
		struct pollfd wait = {fds[0], POLLIN, 0};
		/* The owner has a second to answer: a program that does not is not
		 * waited for. */
		if (poll(&wait, 1, 1000) <= 0) {
			free(text);
			text = NULL;
			break;
		}
		if (used + 4096 + 1 > room) {
			room = room == 0 ? 8192 : room * 2;
			char *grown = realloc(text, room);
			if (grown == NULL) {
				free(text);
				text = NULL;
				break;
			}
			text = grown;
		}
		ssize_t got = read(fds[0], text + used, room - used - 1);
		if (got <= 0) {
			break;
		}
		used += (size_t)got;
		if (used > (size_t)16 << 20) {
			break; /* a list of files is never this long */
		}
	}
	close(fds[0]);
	if (text != NULL) {
		text[used] = '\0';
		*length = used;
	}
	return text;
}

/* --- The connection ---------------------------------------------------------- */

static void registry_global(void *data, struct wl_registry *from, uint32_t name,
		const char *interface, uint32_t version) {
	if (strcmp(interface, wl_compositor_interface.name) == 0 && version >= 4) {
		compositor = wl_registry_bind(from, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(from, name, &wl_shm_interface, 1);
	} else if (seat_global(&seat, from, name, interface, version)) {
		return;
	} else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
		wm_base = wl_registry_bind(from, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
	} else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
		viewporter = wl_registry_bind(from, name, &wp_viewporter_interface, 1);
	} else if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0) {
		scale_manager = wl_registry_bind(from, name,
			&wp_fractional_scale_manager_v1_interface, 1);
	} else if (strcmp(interface, zwp_idle_inhibit_manager_v1_interface.name) == 0) {
		inhibit_manager = wl_registry_bind(from, name, &zwp_idle_inhibit_manager_v1_interface, 1);
	} else if (strcmp(interface, wp_content_type_manager_v1_interface.name) == 0) {
		content_manager = wl_registry_bind(from, name, &wp_content_type_manager_v1_interface, 1);
	} else if (strcmp(interface, wl_data_device_manager_interface.name) == 0) {
		data_manager = wl_registry_bind(from, name, &wl_data_device_manager_interface, 3);
	} else if (app->global != NULL) {
		app->global(from, name, interface, version);
	}
}

static void registry_global_remove(void *data, struct wl_registry *from, uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

bool win_connect(const struct win_app *with, bool say_more) {
	app = with;
	verbose = say_more;
	bool keys_ready = keys_open(&keys);
	timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	display = wl_display_connect(NULL);
	if (display == NULL) {
		fprintf(stderr, "%s: no Wayland compositor\n", program_invocation_short_name);
		return false;
	}
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	if (wl_display_roundtrip(display) < 0 || compositor == NULL || shm == NULL ||
			seat_get() == NULL || wm_base == NULL || !keys_ready) {
		fprintf(stderr, "%s: this compositor is missing a Wayland interface\n",
			program_invocation_short_name);
		return false;
	}
	if (data_manager != NULL) {
		data_device = wl_data_device_manager_get_data_device(data_manager, seat_get());
		wl_data_device_add_listener(data_device, &device_listener, NULL);
	}
	/* Seat capabilities arrive with the first roundtrip's events; the keymap
	 * and the repeat settings with the next. */
	wl_display_roundtrip(display);
	return true;
}

bool win_roundtrip(void) {
	return wl_display_roundtrip(display) >= 0;
}

static struct {
	int fd;
	void (*ready)(void);
} watched[12];

void win_watch(int fd, void (*ready)(void)) {
	for (size_t i = 0; i < LENGTH(watched); i++) {
		if (watched[i].ready != NULL && watched[i].fd == fd) {
			watched[i].ready = ready;
			return;
		}
	}
	for (size_t i = 0; ready != NULL && i < LENGTH(watched); i++) {
		if (watched[i].ready == NULL) {
			watched[i].fd = fd;
			watched[i].ready = ready;
			return;
		}
	}
}

void win_run(void) {
	running = true;
	while (running) {
		if (dirty) {
			paint();
		}
		if (wl_display_flush(display) < 0 && errno != EAGAIN) {
			break;
		}
		struct pollfd fds[3 + LENGTH(watched)] = {
			{wl_display_get_fd(display), POLLIN, 0},
			{keys_fd(), POLLIN, 0},
			{timer_fd, POLLIN, 0},
		};
		for (size_t i = 0; i < LENGTH(watched); i++) {
			fds[3 + i] = (struct pollfd){watched[i].ready != NULL ? watched[i].fd : -1, POLLIN, 0};
		}
		/* Idle is a poll with no timeout: zero wakeups. */
		if (poll(fds, LENGTH(fds), -1) < 0) {
			if (errno == EINTR) {
				continue;
			}
			break;
		}
		if (fds[0].revents != 0 && wl_display_dispatch(display) < 0) {
			break;
		}
		if (closing) {
			closing = false;
			if (app->closed != NULL) {
				app->closed();
			} else {
				running = false;
			}
		}
		uint64_t fired;
		if ((fds[1].revents & POLLIN) != 0 && running) {
			keys_repeat();
		}
		if ((fds[2].revents & POLLIN) != 0 &&
				read(timer_fd, &fired, sizeof(fired)) == sizeof(fired) && app->timer != NULL) {
			app->timer();
		}
		for (size_t i = 0; i < LENGTH(watched); i++) {
			if (fds[3 + i].revents != 0 && watched[i].ready != NULL && running) {
				watched[i].ready();
			}
		}
	}
}

void win_disconnect(void) {
	if (display != NULL) {
		if (source != NULL) {
			wl_data_source_destroy(source);
			source = NULL;
		}
		if (selection != NULL) {
			offer_drop(selection);
			selection = NULL;
		}
		given_free();
		struct wl_proxy *proxies[] = {
			(struct wl_proxy *)buffer, (struct wl_proxy *)fractional, (struct wl_proxy *)viewport,
			(struct wl_proxy *)toplevel, (struct wl_proxy *)xdg_surface,
			(struct wl_proxy *)surface,
			(struct wl_proxy *)inhibitor, (struct wl_proxy *)content_type, (struct wl_proxy *)inhibit_manager,
			(struct wl_proxy *)content_manager,
			(struct wl_proxy *)data_device, (struct wl_proxy *)data_manager,
			(struct wl_proxy *)compositor,
			(struct wl_proxy *)shm, (struct wl_proxy *)wm_base, (struct wl_proxy *)viewporter,
			(struct wl_proxy *)scale_manager, (struct wl_proxy *)registry,
		};
		/* Only our side of each: the compositor drops its own with the
		 * connection. */
		seat_finish();
		for (size_t i = 0; i < LENGTH(proxies); i++) {
			if (proxies[i] != NULL) {
				wl_proxy_destroy(proxies[i]);
			}
		}
		wl_display_flush(display);
		wl_display_disconnect(display);
		display = NULL;
	}
	keys_close();
	if (timer_fd >= 0) {
		close(timer_fd);
	}
	timer_fd = -1;
	font_close();
}

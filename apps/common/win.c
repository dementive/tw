#define _GNU_SOURCE
#include <errno.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "content-type-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "keys.h"
#include "say.h"
#include "seat.h"
#include "surface.h"
#include "win.h"
#include "xdg-shell-client-protocol.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

static const struct win_app *app;

static struct wl_display *display;
static struct wl_registry *registry;
static struct xdg_wm_base *wm_base;
static struct zwp_idle_inhibit_manager_v1 *inhibit_manager;
static struct zwp_idle_inhibitor_v1 *inhibitor;
static struct wp_content_type_manager_v1 *content_manager;
static struct wp_content_type_v1 *content_type;
static bool want_inhibit, want_video, want_fullscreen;
static bool told_fullscreen; /* as the compositor last had it */
static struct wl_data_device_manager *data_manager;
static struct wl_data_device *data_device;

static struct surface window;
static struct xdg_surface *xdg_surface;
static struct xdg_toplevel *toplevel;
static bool configured, dirty, running, closing;
static bool suspended; /* nobody can see the window, the compositor says */
static bool painted;   /* a picture has been shown: the window is mapped */
static int width, height; /* logical, as the compositor sized the window */
static int timer_fd = -1;

int win_px(int logical) {
	return surface_px(&window, logical);
}

int win_scale(void) {
	return (int)surface_scale(&window);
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
	if (window.wl == NULL || inhibit_manager == NULL) {
		return;
	}
	if (on && inhibitor == NULL) {
		inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(inhibit_manager, window.wl);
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
	if (window.wl == NULL || content_manager == NULL) {
		return;
	}
	if (content_type == NULL) {
		content_type = wp_content_type_manager_v1_get_surface_content_type(content_manager,
			window.wl);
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

/* A title is text for the compositor, which drops the connection of a client
 * that sends it anything else: a file name is any bytes but "/" and NUL, so a
 * byte that is not UTF-8 is sent as U+FFFD instead, and a name too long for a
 * message is cut at a character. */
static char *title_clean(const char *title) {
	enum { most = 1000 };
	char *clean = malloc(strlen(title) * 3 + 1);
	if (clean == NULL) {
		return NULL;
	}
	size_t used = 0;
	for (const unsigned char *at = (const unsigned char *)title; *at != '\0';) {
		size_t length = at[0] < 0x80 ? 1 : at[0] >= 0xc2 && at[0] < 0xe0 ? 2 : at[0] >= 0xe0 && at[0] < 0xf0 ? 3 :
			at[0] >= 0xf0 && at[0] < 0xf5 ? 4 : 0;
		bool good = length > 0;
		for (size_t i = 1; good && i < length; i++) {
			good = (at[i] & 0xc0) == 0x80; /* a NUL ends the string, and is not one of these */
		}
		if (good && length == 3) {
			good = (at[0] != 0xe0 || at[1] >= 0xa0) && (at[0] != 0xed || at[1] < 0xa0); /* not overlong, not a surrogate */
		} else if (good && length == 4) {
			good = (at[0] != 0xf0 || at[1] >= 0x90) && (at[0] != 0xf4 || at[1] < 0x90);
		}
		size_t put = good ? length : 3;
		if (used + put > most) {
			break;
		}
		memcpy(clean + used, good ? (const char *)at : "\xef\xbf\xbd", put);
		used += put;
		at += good ? length : 1;
	}
	clean[used] = '\0';
	return clean;
}

void win_title(const char *title) {
	char *clean = toplevel != NULL ? title_clean(title) : NULL;
	if (clean != NULL) {
		xdg_toplevel_set_title(toplevel, clean);
	}
	free(clean);
}

/* --- The picture ------------------------------------------------------------- */

static void paint(void) {
	/* A window nobody sees stays to be painted until somebody does; but for the
	 * first picture, without which it would never be shown. */
	if (suspended && painted) {
		return;
	}
	dirty = false;
	if (!configured) {
		return;
	}
	font_open(app->font); /* once */
	struct picture picture;
	if (!picture_open(&picture, win_px(width), win_px(height))) {
		fprintf(stderr, "%s: no memory for the picture\n", program_invocation_short_name);
		running = false;
		return;
	}
	app->draw(&picture, width, height);
	surface_show(&window, &picture, width, height);
	painted = true;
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
	/* Full screen as the compositor has it: it also puts a window there, and
	 * takes it out, by itself. */
	bool full = false, hidden = false;
	const uint32_t *state;
	wl_array_for_each(state, states) {
		full = full || *state == XDG_TOPLEVEL_STATE_FULLSCREEN;
		hidden = hidden || *state == XDG_TOPLEVEL_STATE_SUSPENDED;
	}
	if (hidden != suspended) {
		suspended = hidden;
		say("suspended %s", hidden ? "on" : "off");
		if (app->suspended != NULL) {
			app->suspended(hidden);
		}
	}
	if (full != told_fullscreen) {
		/* (Only a change: one sent before our own asking arrived is not.) */
		told_fullscreen = want_fullscreen = full;
		say("fullscreen %s", full ? "on" : "off");
	}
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

static void rescaled(void *data) {
	dirty = true;
}

void win_open(void) {
	surface_open(&window, rescaled, NULL);
	xdg_surface = xdg_wm_base_get_xdg_surface(wm_base, window.wl);
	xdg_surface_add_listener(xdg_surface, &surface_listener, NULL);
	toplevel = xdg_surface_get_toplevel(xdg_surface);
	xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
	xdg_toplevel_set_app_id(toplevel, app->app_id);
	xdg_toplevel_set_title(toplevel, app->title);
	xdg_toplevel_set_min_size(toplevel, 480, 320);
	width = app->width;
	height = app->height;
	if (want_fullscreen) {
		xdg_toplevel_set_fullscreen(toplevel, NULL);
	}
	win_inhibit(want_inhibit);
	win_content_video(want_video);
	wl_surface_commit(window.wl);
}

/* --- Keys and the mouse ------------------------------------------------------ */

_Static_assert(WIN_CTRL == (int)KEYS_CTRL && WIN_ALT == (int)KEYS_ALT &&
	WIN_SHIFT == (int)KEYS_SHIFT, "what is held is handed on as it is");
_Static_assert(WIN_CURSOR_DEFAULT == (int)SEAT_CURSOR_DEFAULT &&
	WIN_CURSOR_POINTER == (int)SEAT_CURSOR_POINTER && WIN_CURSOR_TEXT == (int)SEAT_CURSOR_TEXT &&
	WIN_CURSOR_RESIZE_COLUMN == (int)SEAT_CURSOR_RESIZE_COLUMN &&
	WIN_CURSOR_RESIZE_RISING == (int)SEAT_CURSOR_RESIZE_RISING, "the cursors are the seat's");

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
	if (app->left != NULL) {
		app->left();
	}
	app->motion(-1, -1, 0);
}

static void button(int x, int y, uint32_t which, bool pressed) {
	app->button(x, y, which, pressed, keys_mods());
}

static void scroll(int x, int y, int delta, bool wheel) {
	app->scroll(x, y, delta, wheel, keys_mods());
}

static void sideways(int x, int y, int delta, bool wheel) {
	if (app->sideways != NULL) {
		app->sideways(x, y, delta, wheel, keys_mods());
	}
}

static const struct seat_app seat = {
	.keyboard = keys_listen,
	.motion = motion,
	.leave = leave,
	.button = button,
	.scroll = scroll,
	.sideways = sideways,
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
	if (grown == NULL) {
		return;
	}
	offer->types = grown; /* the old place is gone, whatever comes next */
	char *copy = strdup(type);
	if (copy == NULL) {
		return;
	}
	offer->types[offer->count++] = copy;
}

/* What a dragged offer says about itself: nothing is taken (device_enter()),
 * but a listener must have every event of the version bound. */
static void offer_source_actions(void *data, struct wl_data_offer *from, uint32_t actions) {
}

static void offer_action(void *data, struct wl_data_offer *from, uint32_t action) {
}

static const struct wl_data_offer_listener offer_listener = {
	.offer = offer_mime,
	.source_actions = offer_source_actions,
	.action = offer_action,
};

/* A paste: how long the program that has the clipboard may say nothing and
 * take in all, and the most that is taken. */
enum { paste_silence_ms = 1000, paste_ms = 3000 };
static const size_t paste_max = (size_t)16 << 20;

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

static struct wl_data_offer *dragged; /* of a drag over the window */

static void dragged_drop(void) {
	if (dragged != NULL) {
		offer_drop(dragged);
		dragged = NULL;
	}
}

/* Drag and drop is not taken yet: the offer is never accepted. It is kept
 * until the drag has left, as destroying it before ends the whole drag. */
static void device_enter(void *data, struct wl_data_device *from, uint32_t serial,
		struct wl_surface *entered, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer) {
	dragged_drop();
	dragged = offer;
	say("drag entered");
}

static void device_leave(void *data, struct wl_data_device *from) {
	dragged_drop();
	say("drag left");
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

/* What is being handed to programs that asked for the clipboard: written as
 * each takes it, beside everything else, so that one that stops reading holds
 * nothing up. Past these, the one waiting longest is given up. */
static struct sending {
	int fd;
	char *data; /* NULL for a free place */
	size_t length, at;
	unsigned long since;
} sending[4];
static unsigned long sent;

static void sending_end(struct sending *one) {
	close(one->fd);
	free(one->data);
	one->data = NULL;
}

/* Writes what the reader takes now; over when it has all or has gone. */
static void sending_write(struct sending *one) {
	while (one->at < one->length) {
		ssize_t wrote = write(one->fd, one->data + one->at, one->length - one->at);
		if (wrote < 0 && errno == EINTR) {
			continue;
		}
		if (wrote < 0 && errno == EAGAIN) {
			return;
		}
		if (wrote <= 0) {
			break;
		}
		one->at += (size_t)wrote;
	}
	sending_end(one);
}

static void send_to(int fd, const char *text) {
	char *copy = strdup(text);
	if (copy == NULL || fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) != 0) {
		free(copy);
		close(fd);
		return;
	}
	struct sending *place = &sending[0];
	for (size_t i = 0; i < LENGTH(sending) && place->data != NULL; i++) {
		if (sending[i].data == NULL || sending[i].since < place->since) {
			place = &sending[i];
		}
	}
	if (place->data != NULL) {
		sending_end(place);
	}
	*place = (struct sending){fd, copy, strlen(copy), 0, ++sent};
	sending_write(place);
}

/* Before leaving: what is still being read is finished, and a reader that
 * takes nothing for half a second is left. */
static void sending_finish(void) {
	for (size_t i = 0; i < LENGTH(sending); i++) {
		while (sending[i].data != NULL) {
			struct pollfd wait = {sending[i].fd, POLLOUT, 0};
			if (poll(&wait, 1, 500) <= 0) {
				sending_end(&sending[i]);
			} else {
				sending_write(&sending[i]);
			}
		}
	}
}

static void source_send(void *data, struct wl_data_source *from, const char *type, int32_t fd) {
	for (size_t i = 0; i < given_count; i++) {
		if (strcmp(given[i].type, type) == 0) {
			send_to(fd, given[i].data);
			return;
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
	bool whole = false;
	struct timespec started;
	clock_gettime(CLOCK_MONOTONIC, &started);
	for (;;) {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		long left = paste_ms - (now.tv_sec - started.tv_sec) * 1000 -
			(now.tv_nsec - started.tv_nsec) / 1000000;
		struct pollfd wait = {fds[0], POLLIN, 0};
		/* A program that does not answer, or hands it over too slowly, is not
		 * waited for. */
		if (left <= 0 || poll(&wait, 1, (int)(left < paste_silence_ms ? left : paste_silence_ms)) <= 0) {
			break;
		}
		if (used + 4096 + 1 > room) {
			room = room == 0 ? 8192 : room * 2;
			char *grown = realloc(text, room);
			if (grown == NULL) {
				break;
			}
			text = grown;
		}
		ssize_t got = read(fds[0], text + used, room - used - 1);
		if (got <= 0) {
			whole = got == 0;
			break;
		}
		used += (size_t)got;
		if (used > paste_max) {
			break;
		}
	}
	close(fds[0]);
	if (!whole || text == NULL) {
		say("the clipboard could not be read");
		free(text); /* never a part of it */
		return NULL;
	}
	text[used] = '\0';
	*length = used;
	return text;
}

/* --- The connection ---------------------------------------------------------- */

static void registry_global(void *data, struct wl_registry *from, uint32_t name,
		const char *interface, uint32_t version) {
	if (surface_global(from, name, interface, version) ||
			seat_global(&seat, from, name, interface, version)) {
		return;
	}
	if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
		/* Version 6 is the first with the `suspended` state. */
		wm_base = wl_registry_bind(from, name, &xdg_wm_base_interface,
			version < 6 ? version : 6);
		xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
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

bool win_connect(const struct win_app *with) {
	/* A program that stops reading the clipboard is a write that fails, not
	 * the end of this one. Those started from here get the signal back. */
	signal(SIGPIPE, SIG_IGN);
	app = with;
	bool keys_ready = keys_open(&keys);
	timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	display = wl_display_connect(NULL);
	if (display == NULL) {
		fprintf(stderr, "%s: no Wayland compositor\n", program_invocation_short_name);
		return false;
	}
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	if (wl_display_roundtrip(display) < 0 || !surface_globals() ||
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
		struct pollfd fds[3 + LENGTH(watched) + LENGTH(sending)] = {
			{wl_display_get_fd(display), POLLIN, 0},
			{keys_fd(), POLLIN, 0},
			{timer_fd, POLLIN, 0},
		};
		for (size_t i = 0; i < LENGTH(watched); i++) {
			fds[3 + i] = (struct pollfd){watched[i].ready != NULL ? watched[i].fd : -1, POLLIN, 0};
		}
		struct pollfd *readers = &fds[3 + LENGTH(watched)];
		for (size_t i = 0; i < LENGTH(sending); i++) {
			readers[i] = (struct pollfd){sending[i].data != NULL ? sending[i].fd : -1, POLLOUT, 0};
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
		for (size_t i = 0; i < LENGTH(sending); i++) {
			if (readers[i].revents != 0 && sending[i].data != NULL) {
				sending_write(&sending[i]);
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
		dragged_drop();
		given_free();
		/* The window from the top down: what hangs on the surface first. */
		if (inhibitor != NULL) {
			zwp_idle_inhibitor_v1_destroy(inhibitor);
		}
		if (content_type != NULL) {
			wp_content_type_v1_destroy(content_type);
		}
		if (toplevel != NULL) {
			xdg_toplevel_destroy(toplevel);
			xdg_surface_destroy(xdg_surface);
		}
		surface_close(&window);
		inhibitor = NULL;
		content_type = NULL;
		toplevel = NULL;
		xdg_surface = NULL;
		struct wl_proxy *proxies[] = {
			(struct wl_proxy *)inhibit_manager, (struct wl_proxy *)content_manager,
			(struct wl_proxy *)data_device, (struct wl_proxy *)data_manager,
			(struct wl_proxy *)wm_base, (struct wl_proxy *)registry,
		};
		/* Only our side of each: the compositor drops its own with the
		 * connection. */
		seat_finish();
		surfaces_finish();
		for (size_t i = 0; i < LENGTH(proxies); i++) {
			if (proxies[i] != NULL) {
				wl_proxy_destroy(proxies[i]);
			}
		}
		wl_display_flush(display);
		wl_display_disconnect(display);
		display = NULL;
	}
	sending_finish();
	keys_close();
	if (timer_fd >= 0) {
		close(timer_fd);
	}
	timer_fd = -1;
	font_close();
}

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
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "frontend.h"
#include "length.h"
#include "watch.h"
#include "monotonic.h"
#include "content-type-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "keys.h"
#include "say.h"
#include "seat.h"
#include "surface.h"
#include "win.h"
#include "xdg-shell-client-protocol.h"

static const struct win_app *app;

static struct xdg_wm_base *wm_base;
static struct zwp_idle_inhibit_manager_v1 *inhibit_manager;
static struct zwp_idle_inhibitor_v1 *inhibitor;
static struct wp_content_type_manager_v1 *content_manager;
static struct wp_content_type_v1 *content_type;
static bool want_video, want_fullscreen;
static bool told_fullscreen; /* as the compositor last had it */
static struct wl_data_device_manager *data_manager;
static struct wl_data_device *data_device;

static struct surface window;
static struct frame playback, second;
static struct wl_callback *pending;

static struct xdg_surface *xdg_surface;
static struct xdg_toplevel *toplevel;
static bool configured, dirty, running, closing, held;
static bool suspended; /* nobody can see the window, the compositor says */
static bool painted;   /* a picture has been shown: the window is mapped */
static int width, height; /* logical, as the compositor sized the window */

int win_px(int logical) {
	return surface_px(&window, logical);
}

int win_scale(void) {
	return (int)surface_scale(&window);
}

struct wl_surface *win_surface(void) {
	return window.wl;
}

void win_hold(bool hold) {
	held = hold;
}

void win_redraw(void) {
	dirty = true;
}

void win_quit(void) {
	running = false;
}

void win_timer(int ms) {
	timer_after(timer_fd, ms);
}

static void video_apply(bool on) {
	if (on && inhibit_manager != NULL) {
		inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(inhibit_manager, window.wl);
	} else if (inhibitor != NULL) {
		zwp_idle_inhibitor_v1_destroy(inhibitor);
		inhibitor = NULL;
	}
	if (content_manager != NULL) {
		if (content_type == NULL && on) {
			content_type = wp_content_type_manager_v1_get_surface_content_type(content_manager, window.wl);
		}
		if (content_type != NULL) {
			wp_content_type_v1_set_content_type(content_type,
				on ? WP_CONTENT_TYPE_V1_TYPE_VIDEO : WP_CONTENT_TYPE_V1_TYPE_NONE);
		}
	}
}

void win_video(bool on) {
	if (on == want_video) {
		return;
	}
	want_video = on;
	if (window.wl != NULL) {
		video_apply(on);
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

static void frame_done(void *data, struct wl_callback *callback, uint32_t time) {
	wl_callback_destroy(callback);
	pending = NULL;
}

static const struct wl_callback_listener frame_listener = {.done = frame_done};

static void frames_drop(void) {
	if (pending) {
		wl_callback_destroy(pending);
		pending = NULL;
	}
	frame_drop(&playback);
	frame_drop(&second);
}

static void paint(void) {
	/* A window nobody sees stays to be painted until somebody does; but for the
	 * first picture, without which it would never be shown. */
	if (pending || ((held || suspended) && painted)) {
		return;
	}
	dirty = false;
	if (!configured) {
		return;
	}
	struct picture once;
	bool fresh = true;
	struct frame *frame = &playback;
	struct picture *picture = NULL;
	/* The first frame starts the pty and contains no output yet. Let
	 * that buffer go when the first actual content replaces it. */
	if ((app->draw_frame && painted) || want_video) {
		if (app->draw_frame && playback.busy) {
			frame = &second;
		}
		picture = frame_get(frame, win_px(width), win_px(height), &fresh);
	}
	if (picture) {
		font_open(app->font);
	} else {
		if (!frontend_picture(&once, app->font, win_px(width), win_px(height))) {
			running = false;
			return;
		}
		picture = &once;
	}
	int top = 0, bottom = picture->height;
	if (app->draw_frame) {
		int slot = picture == &once ? 2 : frame == &second ? 1 : 0;
		app->draw_frame(picture, slot, fresh, &top, &bottom);
		pending = wl_surface_frame(window.wl);
		wl_callback_add_listener(pending, &frame_listener, NULL);
	} else {
		if (!fresh) {
			memset(picture->pixels, 0, picture->size);
		}
		app->draw(picture, width, height);
	}
	if (picture == &once) {
		surface_show(&window, picture, width, height);
	} else {
		frame_show(frame, &window, width, height, top, bottom);
	}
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
	if (want_video) {
		video_apply(true);
	}
	wl_surface_commit(window.wl);
}

/* --- Keys and the mouse ------------------------------------------------------ */

void win_cursor(enum seat_cursor shape) {
	seat_cursor(shape);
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

static void formats_free(struct win_mime *types, size_t count) {
	for (size_t i = 0; i < count; i++) {
		free((char *)types[i].type);
		free((char *)types[i].data);
	}
	free(types);
}

static void given_free(void) {
	formats_free(given, given_count);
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

void win_send(int fd, const char *text) {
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

/* Give all outstanding readers together half a second at shutdown. */
static void sending_finish(void) {
	long long until = now_ms() + 500;
	for (size_t i = 0; i < LENGTH(sending); i++) {
		while (sending[i].data != NULL) {
			struct pollfd wait = {sending[i].fd, POLLOUT, 0};
			long long left = until - now_ms();
			if (left <= 0 || poll(&wait, 1, (int)left) <= 0) {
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
			win_send(fd, given[i].data);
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

bool win_text_set(const char *text) {
	const struct win_mime types[] = {{"text/plain;charset=utf-8", text}, {"text/plain", text}};
	return win_clipboard_set(types, LENGTH(types));
}

char *win_text_get(size_t *length) {
	char *text = win_clipboard_get("text/plain;charset=utf-8", length);
	return text != NULL ? text : win_clipboard_get("text/plain", length);
}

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
		if (!copy[i].type || !copy[i].data) {
			formats_free(copy, i + 1);
			return false;
		}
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
	return win_receive(fds[0], length);
}

char *win_receive(int fd, size_t *length) {
	*length = 0;
	wl_display_flush(display);
	char *text = NULL;
	size_t used = 0, room = 0;
	bool whole = false;
	long long until = now_ms() + paste_ms;
	for (;;) {
		long long left = until - now_ms();
		struct pollfd wait = {fd, POLLIN, 0};
		/* A program that does not answer, or hands it over too slowly, is not
		 * waited for. */
		if (left <= 0 || poll(&wait, 1, (int)(left < paste_silence_ms ? left : paste_silence_ms)) <= 0) {
			break;
		}
		if (used + 1 >= room) {
			room = room == 0 ? 8192 : room * 2;
			/* One extra byte distinguishes EOF at the limit from overflow. */
			if (room > paste_max + 2) {
				room = paste_max + 2;
			}
			char *grown = realloc(text, room);
			if (grown == NULL) {
				break;
			}
			text = grown;
		}
		ssize_t got = read(fd, text + used, room - used - 1);
		if (got <= 0) {
			whole = got == 0;
			break;
		}
		used += (size_t)got;
		if (used > paste_max) {
			break;
		}
	}
	close(fd);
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
	if (frontend_global(&seat, from, name, interface, version)) {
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

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

bool win_connect(const struct win_app *with) {
	/* A program that stops reading the clipboard is a write that fails, not
	 * the end of this one. Those started from here get the signal back. */
	signal(SIGPIPE, SIG_IGN);
	app = with;
	static struct keys_app keys;
	keys = (struct keys_app){.key = app->key, .entered = say_keyboard,
		.released = app->released, .keyboard_left = app->keyboard_left};
	if (!frontend_connect(&keys, &registry_listener)) {
		return false;
	}
	if (wm_base == NULL) {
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

static struct watch watched[12];

void win_watch(int fd, void (*ready)(void)) {
	watch_set(WATCHES(watched), fd, ready);
}

void win_writable(int fd, bool on) {
	for (size_t i = 0; i < LENGTH(watched); i++) {
		if (watched[i].ready != NULL && watched[i].fd == fd) {
			watched[i].writable = on;
			return;
		}
	}
}

void win_run(void) {
	running = true;
	while (running) {
		if ((!want_video && !app->draw_frame) || suspended) {
			frames_drop();
		}
		if (dirty) {
			paint();
			if (!running) {
				break;
			}
		}
		struct pollfd fds[watch_base + LENGTH(watched) + LENGTH(sending)];
		struct pollfd *readers = &fds[watch_base + LENGTH(watched)];
		for (size_t i = 0; i < LENGTH(sending); i++) {
			readers[i] = (struct pollfd){sending[i].data != NULL ? sending[i].fd : -1, POLLOUT, 0};
		}
		/* Idle is a poll with no timeout: zero wakeups. */
		int ready = watch_wait(display, timer_fd, WATCHES(watched), fds, LENGTH(fds));
		if (ready < 0) {
			break;
		}
		if (ready == 0) {
			continue;
		}
		if (closing) {
			closing = false;
			if (app->closed != NULL) {
				app->closed();
			} else {
				running = false;
			}
		}
		watch_dispatch(WATCHES(watched), fds, &running, app->timer);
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
		frames_drop();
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
		frontend_disconnect(proxies, LENGTH(proxies));
	}
	sending_finish();
	frontend_finish();
}

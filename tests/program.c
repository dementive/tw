/*
 * A program with two windows, "a" and "b", for the agent's tests: the user is
 * in the one while the agent works in the other. It says what reaches it, a
 * line each, with the window's name in front:
 *
 *   a keyboard enter <keys held> | a keyboard leave | a mods <mask> (when others
 *   than Shift change) | a text <letters> (as they are typed, at every pause) | a key
 *   <keysym's name> (one that writes nothing, with the modifiers held in front
 *   as ctrl+)
 *   a pointer enter | a pointer leave | a press <button> <x>,<y> [ctrl+] | a
 *   release <button> | a wheel <axis> <pixels>
 *
 * The windows are of the colours 204060 and 602040, each with a square of
 * ff0000 at its top left, 100 wide, and beside that one of lines black and
 * white, a pixel each. And it does what it is asked, by either window:
 *
 *   right button  opens a menu there, 200x100 of 00a000, that asks for the seat:
 *                 "menu open", "menu press", "menu done" when it is to close
 *   middle button pastes the selection: "a selection <text>", or "nothing"
 *   ctrl+c, ctrl+s  copies the text "copied in a"; selects "selected in a"
 *   ctrl+e, ctrl+k  gives the source it copied with last once more, which no
 *                 program should; destroys it. ctrl+j is ctrl+e with the serial
 *                 of the last key in the window "b"
 *   ctrl+i        makes a new source with the last serial from window "b"
 *   ctrl+v        pastes: "a pasted <text>", or "nothing"; a long one is
 *                 "a pasted <number> letters"
 *   ctrl+h        the same, but it begins to read only 400 ms later
 *   ctrl+o        opens a window "c"; ctrl+d a dialog "d" of that window
 *   ctrl+r        draws all of the window every 20 ms for 400 ms
 *   ctrl+b        draws a caret every 60 ms from then on
 *   ctrl+f        draws ten times, each when it is told to: "a drew"
 *   ctrl+w        asks for the focus for the other window, with a token made
 *                 of that key
 *   ctrl+q        closes the window
 *   ctrl+F9 to F12  opens, moves, lowers or removes a subsurface
 *   with Shift too, the same 100 ms later and for the last event there was by
 *                 then, as a program does that has much to do
 *   Insert        pastes, as ctrl+v; so does the left button at the top, 500 or
 *                 more from the left
 *   other keys    draw the window once
 *
 * --drag: a press begins a drag and drop: "drag cancelled", or "drag begun".
 * --one: has the window "a" alone.
 * --toolkit: pastes what it copied itself without a look at what it is
 * offered, as GTK and Firefox do, for as long as it is not told that it is over.
 * --app: says that it is the window the user speaks to the agent in.
 * --shy: gives up its pointer at the first press.
 * --calls <pipe>: each line of it is a token of another program's, with which
 * it opens a window "c".
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "primary-selection-unstable-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_subcompositor *subcompositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct xdg_wm_base *wm_base;
static struct xdg_activation_v1 *activation;
static struct wl_data_device_manager *data_manager;
static struct wl_data_device *data_device;
static struct zwp_primary_selection_device_manager_v1 *primary_manager;
static struct zwp_primary_selection_device_v1 *primary_device;
static struct xkb_context *context;
static struct xkb_keymap *keymap;
static struct xkb_state *state;

static struct window {
	char name;
	uint32_t colour;
	struct wl_surface *surface;
	struct xdg_surface *xdg_surface;
	struct xdg_toplevel *toplevel;
	struct xdg_popup *popup;
	struct wl_buffer *buffer;
	struct wl_surface *layer;
	struct wl_subsurface *subsurface;
	uint32_t *pixels;
	size_t size;
	int width, height;
	bool configured;
	int frames;        /* still to draw when told */
	int64_t restless;  /* until then */
	bool caret, caret_on;
} all[8];
static struct window *pointed, *typed;
static double pointer_x, pointer_y;
static uint32_t held_mods;
static char written[1024]; /* text that has not been said yet */
static int64_t written_at, caret_at; /* when the last of it came, and when a caret was drawn last */
static bool drags, shy, toolkit;
static bool app;
static const char *text_last; /* what is in source_last */

static struct wl_pointer *mouse;
static struct wl_data_source *source_last;
static uint32_t last_serial, serial_b;
static int calls = -1;

/* A command that waits for its moment. */
static struct {
	struct window *window; /* or NULL */
	xkb_keysym_t sym;
	int64_t at;
} later;

static struct wl_data_offer *copied;
static struct zwp_primary_selection_offer_v1 *selected;

static int64_t now_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* What was typed first, so that all stands in the order it came. */
static void say_written(void) {
	if (written[0] != '\0') {
		printf("%c text %s\n", typed != NULL ? typed->name : '?', written);
		written[0] = '\0';
	}
}
#define say(...) (say_written(), printf(__VA_ARGS__))

static struct window *window_of(const struct wl_surface *surface) {
	for (size_t i = 0; i < 8; i++) {
		if (surface != NULL && all[i].surface == surface) {
			return &all[i];
		}
	}
	return NULL;
}

static void draw(struct window *window, bool caret);

static void frame_done(void *data, struct wl_callback *callback, uint32_t time) {
	struct window *window = data;
	wl_callback_destroy(callback);
	if (window->surface != NULL && window->frames > 0) {
		if (--window->frames == 0) {
			say("%c drew\n", window->name);
		} else {
			draw(window, false);
		}
	}
}
static const struct wl_callback_listener frame_listener = {.done = frame_done};

/* All of the window, or only its caret. */
static void draw(struct window *window, bool caret) {
	int width = window->width, height = window->height;
	size_t size = (size_t)width * (size_t)height * 4;
	if (window->pixels == NULL || window->size != size) {
		if (window->pixels != NULL) {
			munmap(window->pixels, window->size);
			wl_buffer_destroy(window->buffer);
		}
		int fd = memfd_create("tw-test-program", MFD_CLOEXEC);
		if (ftruncate(fd, (off_t)size) != 0) {
			exit(1);
		}
		window->size = size;
		window->pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
		window->buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4,
			WL_SHM_FORMAT_XRGB8888);
		wl_shm_pool_destroy(pool);
		close(fd);
		for (int y = 0; y < height; y++) {
			for (int x = 0; x < width; x++) {
				window->pixels[y * width + x] = window->popup != NULL || y >= 100 || x >= 200 ?
					window->colour : x < 100 ? 0xff0000 : x % 2 == 0 ? 0 : 0xffffff;
			}
		}
	}
	if (caret) {
		window->caret_on = !window->caret_on;
		for (int y = 150; y < 170 && y < height; y++) {
			window->pixels[y * width + 50] = window->caret_on ? 0xffffff : window->colour;
		}
	}
	if (window->frames > 0) {
		wl_callback_add_listener(wl_surface_frame(window->surface), &frame_listener, window);
	}
	wl_surface_attach(window->surface, window->buffer, 0, 0);
	if (caret) {
		wl_surface_damage_buffer(window->surface, 50, 150, 1, 20);
	} else {
		wl_surface_damage_buffer(window->surface, 0, 0, width, height);
	}
	wl_surface_commit(window->surface);
}

static void surface_configure(void *data, struct xdg_surface *xdg_surface, uint32_t serial) {
	struct window *window = data;
	xdg_surface_ack_configure(xdg_surface, serial);
	draw(window, false);
	if (!window->configured) {
		window->configured = true;
		say("%c mapped\n", window->name);
	}
}
static const struct xdg_surface_listener surface_listener = {.configure = surface_configure};

static void layer_close(struct window *window) {
	if (window->layer != NULL) {
		wl_subsurface_destroy(window->subsurface);
		wl_surface_destroy(window->layer);
		window->subsurface = NULL;
		window->layer = NULL;
	}
}

static void layer_open(struct window *window) {
	if (window->layer != NULL) {
		return;
	}
	enum { size = 10, bytes = size * size * 4 };
	int fd = memfd_create("tw-test-subsurface", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, bytes) != 0) {
		exit(1);
	}
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, bytes);
	close(fd);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, size, size, size * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	window->layer = wl_compositor_create_surface(compositor);
	window->subsurface = wl_subcompositor_get_subsurface(subcompositor, window->layer, window->surface);
	wl_subsurface_set_position(window->subsurface, 20, 20);
	wl_surface_attach(window->layer, buffer, 0, 0);
	wl_surface_damage_buffer(window->layer, 0, 0, size, size);
	wl_surface_commit(window->layer);
	wl_surface_commit(window->surface);
	wl_buffer_destroy(buffer);
}

static void window_close(struct window *window) {
	layer_close(window);
	if (window->popup != NULL) {
		xdg_popup_destroy(window->popup);
	} else {
		xdg_toplevel_destroy(window->toplevel);
	}
	xdg_surface_destroy(window->xdg_surface);
	wl_surface_destroy(window->surface);
	if (window->pixels != NULL) {
		wl_buffer_destroy(window->buffer);
		munmap(window->pixels, window->size);
	}
	pointed = pointed == window ? NULL : pointed;
	typed = typed == window ? NULL : typed;
	later.window = later.window == window ? NULL : later.window;
	*window = (struct window){0};
}

static void toplevel_configure(void *data, struct xdg_toplevel *toplevel, int32_t width,
		int32_t height, struct wl_array *states) {
	struct window *window = data;
	bool active = false;
	const uint32_t *one;
	wl_array_for_each(one, states) {
		active = active || *one == XDG_TOPLEVEL_STATE_ACTIVATED;
	}
	if (width > 0 && height > 0) {
		window->width = width;
		window->height = height;
	}
	say("%c configure %dx%d%s\n", window->name, width, height, active ? " active" : "");
}
static void toplevel_close(void *data, struct xdg_toplevel *toplevel) {
	struct window *window = data;
	say("%c closed\n", window->name);
	window_close(window);
}
static void toplevel_bounds(void *data, struct xdg_toplevel *toplevel, int32_t width,
		int32_t height) {
}
static void toplevel_capabilities(void *data, struct xdg_toplevel *toplevel,
		struct wl_array *capabilities) {
}
static const struct xdg_toplevel_listener toplevel_listener = {
	.configure = toplevel_configure,
	.close = toplevel_close,
	.configure_bounds = toplevel_bounds,
	.wm_capabilities = toplevel_capabilities,
};

static struct window *window_free(char name, uint32_t colour, int width, int height) {
	struct window *window = NULL;
	for (size_t i = 0; i < 8 && window == NULL; i++) {
		window = all[i].surface == NULL ? &all[i] : NULL;
	}
	*window = (struct window){.name = name, .colour = colour, .width = width, .height = height};
	window->surface = wl_compositor_create_surface(compositor);
	window->xdg_surface = xdg_wm_base_get_xdg_surface(wm_base, window->surface);
	xdg_surface_add_listener(window->xdg_surface, &surface_listener, window);
	return window;
}

static struct window *window_open(char name, uint32_t colour, const struct window *parent) {
	struct window *window = window_free(name, colour, 300, 200);
	char title[] = {name, '\0'};
	window->toplevel = xdg_surface_get_toplevel(window->xdg_surface);
	xdg_toplevel_add_listener(window->toplevel, &toplevel_listener, window);
	xdg_toplevel_set_title(window->toplevel, title);
	xdg_toplevel_set_app_id(window->toplevel, app ? "ai-desktop" : "tw-test-program");
	if (parent != NULL) {
		xdg_toplevel_set_parent(window->toplevel, parent->toplevel);
	}
	wl_surface_commit(window->surface);
	return window;
}

/* --- The menu ------------------------------------------------------------------ */

static void popup_configure(void *data, struct xdg_popup *popup, int32_t x, int32_t y,
		int32_t width, int32_t height) {
	say("menu at %d,%d\n", x, y);
}
static void popup_done(void *data, struct xdg_popup *popup) {
	say("menu done\n");
	window_close(data);
}
static void popup_repositioned(void *data, struct xdg_popup *popup, uint32_t token) {
}
static const struct xdg_popup_listener popup_listener = {
	.configure = popup_configure,
	.popup_done = popup_done,
	.repositioned = popup_repositioned,
};

static void menu_open(const struct window *parent, uint32_t serial) {
	struct window *menu = window_free('m', 0x00a000, 200, 100);
	struct xdg_positioner *positioner = xdg_wm_base_create_positioner(wm_base);
	xdg_positioner_set_size(positioner, 200, 100);
	xdg_positioner_set_anchor_rect(positioner, (int)pointer_x, (int)pointer_y, 1, 1);
	xdg_positioner_set_anchor(positioner, XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT);
	xdg_positioner_set_gravity(positioner, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
	xdg_positioner_set_constraint_adjustment(positioner,
		XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y);
	menu->popup = xdg_surface_get_popup(menu->xdg_surface, parent->xdg_surface, positioner);
	xdg_popup_add_listener(menu->popup, &popup_listener, menu);
	xdg_popup_grab(menu->popup, seat, serial);
	xdg_positioner_destroy(positioner);
	wl_surface_commit(menu->surface);
	say("menu open\n");
}

/* --- The clipboard --------------------------------------------------------------- */

static void give(int fd, const char *text) {
	if (write(fd, text, strlen(text)) < 0) {
		perror("tw-test-program: giving a copy");
	}
	close(fd);
}
static void source_target(void *data, struct wl_data_source *source, const char *mime_type) {
}
static void source_send(void *data, struct wl_data_source *source, const char *mime_type,
		int32_t fd) {
	give(fd, data);
}
static void source_cancelled(void *data, struct wl_data_source *source) {
	say("%s cancelled\n", (const char *)data);
	source_last = source_last == source ? NULL : source_last;
	wl_data_source_destroy(source);
}
static void source_nothing(void *data, struct wl_data_source *source) {
}
static void source_action(void *data, struct wl_data_source *source, uint32_t action) {
}
static const struct wl_data_source_listener source_listener = {
	.target = source_target,
	.send = source_send,
	.cancelled = source_cancelled,
	.dnd_drop_performed = source_nothing,
	.dnd_finished = source_nothing,
	.action = source_action,
};
static struct wl_data_source *source_new(const char *text) {
	struct wl_data_source *source = wl_data_device_manager_create_data_source(data_manager);
	wl_data_source_add_listener(source, &source_listener, (void *)text);
	wl_data_source_offer(source, "text/html");
	wl_data_source_offer(source, "text/plain;charset=utf-8");
	return source;
}

static void primary_send(void *data, struct zwp_primary_selection_source_v1 *source,
		const char *mime_type, int32_t fd) {
	give(fd, data);
}
static void primary_cancelled(void *data, struct zwp_primary_selection_source_v1 *source) {
	say("%s cancelled\n", (const char *)data);
	zwp_primary_selection_source_v1_destroy(source);
}
static const struct zwp_primary_selection_source_v1_listener primary_source_listener = {
	.send = primary_send,
	.cancelled = primary_cancelled,
};

static void device_offer(void *data, struct wl_data_device *device, struct wl_data_offer *offer) {
}
static void device_enter(void *data, struct wl_data_device *device, uint32_t serial,
		struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer) {
	say("drag begun\n");
}
static void device_nothing(void *data, struct wl_data_device *device) {
}
static void device_motion(void *data, struct wl_data_device *device, uint32_t time, wl_fixed_t x,
		wl_fixed_t y) {
}
static void device_selection(void *data, struct wl_data_device *device,
		struct wl_data_offer *offer) {
	if (copied != NULL) {
		wl_data_offer_destroy(copied);
	}
	copied = offer;
}
static const struct wl_data_device_listener device_listener = {
	.data_offer = device_offer,
	.enter = device_enter,
	.leave = device_nothing,
	.motion = device_motion,
	.drop = device_nothing,
	.selection = device_selection,
};

static void primary_offer(void *data, struct zwp_primary_selection_device_v1 *device,
		struct zwp_primary_selection_offer_v1 *offer) {
}
static void primary_selection(void *data, struct zwp_primary_selection_device_v1 *device,
		struct zwp_primary_selection_offer_v1 *offer) {
	if (selected != NULL) {
		zwp_primary_selection_offer_v1_destroy(selected);
	}
	selected = offer;
}
static const struct zwp_primary_selection_device_v1_listener primary_listener = {
	.data_offer = primary_offer,
	.selection = primary_selection,
};

/* The other end may be this program itself, so it goes on listening. */
static struct {
	int fd;
	char name, what[16], text[256];
	size_t length, much; /* kept of it, and all there was */
	int64_t from; /* it reads then */
} paste = {.fd = -1};

static void paste_begin(const struct window *window, bool primary) {
	int ends[2];
	const char *what = primary ? "selection" : "pasted";
	if (toolkit && !primary && source_last != NULL) {
		say("%c pasted %s\n", window->name, text_last);
		return;
	}
	if ((primary ? (void *)selected : (void *)copied) == NULL || pipe2(ends, O_CLOEXEC) != 0) {
		say("%c %s nothing\n", window->name, what);
		return;
	}
	if (primary) {
		zwp_primary_selection_offer_v1_receive(selected, "text/plain;charset=utf-8", ends[1]);
	} else {
		wl_data_offer_receive(copied, "text/plain;charset=utf-8", ends[1]);
	}
	close(ends[1]);
	paste.fd = ends[0];
	paste.name = window->name;
	paste.length = paste.much = 0;
	paste.from = 0;
	snprintf(paste.what, sizeof(paste.what), "%s", what);
}

static void paste_read(void) {
	char bytes[4096];
	ssize_t got = read(paste.fd, bytes, sizeof(bytes));
	if (got > 0) {
		size_t room = sizeof(paste.text) - 1 - paste.length;
		size_t kept = (size_t)got < room ? (size_t)got : room;
		memcpy(paste.text + paste.length, bytes, kept);
		paste.length += kept;
		paste.much += (size_t)got;
		return;
	}
	paste.text[paste.length] = '\0';
	if (paste.much > paste.length) {
		snprintf(paste.text, sizeof(paste.text), "%zu letters", paste.much);
	}
	say("%c %s %s\n", paste.name, paste.what, paste.length > 0 ? paste.text : "nothing");
	close(paste.fd);
	paste.fd = -1;
}

/* --- Input ----------------------------------------------------------------------------- */

static void token_done(void *data, struct xdg_activation_token_v1 *token, const char *name) {
	const struct window *from = data;
	for (size_t i = 0; i < 8; i++) {
		if (all[i].toplevel != NULL && &all[i] != from) {
			xdg_activation_v1_activate(activation, name, all[i].surface);
			break;
		}
	}
	say("%c asked for the focus elsewhere\n", from->name);
	xdg_activation_token_v1_destroy(token);
}
static const struct xdg_activation_token_v1_listener token_listener = {.done = token_done};

static void command(struct window *window, xkb_keysym_t sym, uint32_t serial) {
	static char texts[2][4][32];
	int which = window->name - 'a';
	switch (sym) {
	case XKB_KEY_c:
		snprintf(texts[0][which], sizeof(texts[0][which]), "copied in %c", window->name);
		text_last = texts[0][which];
		source_last = source_new(text_last);
		wl_data_device_set_selection(data_device, source_last, serial);
		break;
	case XKB_KEY_e:
		wl_data_device_set_selection(data_device, source_last, serial);
		break;
	case XKB_KEY_j:
		wl_data_device_set_selection(data_device, source_last, serial_b);
		break;
	case XKB_KEY_i:
		text_last = "delayed copy in b";
		source_last = source_new(text_last);
		wl_data_device_set_selection(data_device, source_last, serial_b);
		break;
	case XKB_KEY_k:
		if (source_last != NULL) {
			wl_data_source_destroy(source_last);
			source_last = NULL;
		}
		break;
	case XKB_KEY_s:;
		snprintf(texts[1][which], sizeof(texts[1][which]), "selected in %c", window->name);
		struct zwp_primary_selection_source_v1 *source =
			zwp_primary_selection_device_manager_v1_create_source(primary_manager);
		zwp_primary_selection_source_v1_add_listener(source, &primary_source_listener,
			texts[1][which]);
		zwp_primary_selection_source_v1_offer(source, "text/plain;charset=utf-8");
		zwp_primary_selection_device_v1_set_selection(primary_device, source, serial);
		break;
	case XKB_KEY_v:
		paste_begin(window, false);
		break;
	case XKB_KEY_h:
		paste_begin(window, false);
		paste.from = now_ms() + 400;
		break;
	case XKB_KEY_o:
		window_open('c', 0x406020, NULL);
		break;
	case XKB_KEY_d:
		window_open('d', 0x406020, window);
		break;
	case XKB_KEY_r:
		window->restless = now_ms() + 400;
		break;
	case XKB_KEY_b:
		window->caret = true;
		break;
	case XKB_KEY_f:
		window->frames = 10;
		draw(window, false);
		break;
	case XKB_KEY_w:;
		struct xdg_activation_token_v1 *token =
			xdg_activation_v1_get_activation_token(activation);
		xdg_activation_token_v1_add_listener(token, &token_listener, window);
		xdg_activation_token_v1_set_serial(token, serial, seat);
		xdg_activation_token_v1_commit(token);
		break;
	case XKB_KEY_q:
		window_close(window);
		break;
	case XKB_KEY_F9:
		layer_open(window);
		break;
	case XKB_KEY_F10:
		if (window->subsurface != NULL) {
			wl_subsurface_set_position(window->subsurface, 50, 50);
			wl_surface_commit(window->surface);
		}
		break;
	case XKB_KEY_F11:
		if (window->subsurface != NULL) {
			wl_subsurface_place_below(window->subsurface, window->surface);
			wl_surface_commit(window->surface);
		}
		break;
	case XKB_KEY_F12:
		layer_close(window);
		break;
	default:
		break;
	}
}

static void keyboard_keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int32_t fd,
		uint32_t size) {
	char *text = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	xkb_state_unref(state);
	xkb_keymap_unref(keymap);
	keymap = xkb_keymap_new_from_string(context, text, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
	state = xkb_state_new(keymap);
	munmap(text, size);
	close(fd);
}
static void keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		struct wl_surface *surface, struct wl_array *keys) {
	last_serial = serial;
	say_written();
	typed = window_of(surface);
	say("%c keyboard enter %zu\n", typed != NULL ? typed->name : '?', keys->size / 4);
}
static void keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		struct wl_surface *surface) {
	last_serial = serial;
	const struct window *window = window_of(surface);
	say("%c keyboard leave\n", window != NULL ? window->name : '?');
	typed = NULL;
}
static void keyboard_key(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t time,
		uint32_t key, uint32_t down) {
	last_serial = serial;
	if (typed == NULL || !down) {
		return;
	}
	serial_b = typed->name == 'b' ? serial : serial_b;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(state, key + 8);
	char letters[16], name[64];
	int length = xkb_state_key_get_utf8(state, key + 8, letters, sizeof(letters));
	bool ctrl = xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
	bool alt = xkb_state_mod_name_is_active(state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0;
	bool shift =
		xkb_state_mod_name_is_active(state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
	if (length > 0 && (unsigned char)letters[0] >= ' ' && !ctrl && !alt) {
		strncat(written, letters, sizeof(written) - strlen(written) - 1);
		written_at = now_ms();
		draw(typed, false);
		return;
	}
	if ((sym >= XKB_KEY_Shift_L && sym <= XKB_KEY_Hyper_R) || sym == XKB_KEY_NoSymbol) {
		return;
	}
	xkb_keysym_get_name(sym, name, sizeof(name));
	say("%c key %s%s%s%s\n", typed->name, ctrl ? "ctrl+" : "", alt ? "alt+" : "",
		shift ? "shift+" : "", name);
	if (ctrl && shift) {
		later.window = typed;
		later.sym = xkb_keysym_to_lower(sym);
		later.at = now_ms() + 100;
	} else if (sym == XKB_KEY_Insert) {
		paste_begin(typed, false);
	} else if (ctrl) {
		command(typed, xkb_keysym_to_lower(sym), serial);
	} else {
		draw(typed, false);
	}
}
static void keyboard_modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
	xkb_state_update_mask(state, depressed, latched, locked, 0, 0, group);
	depressed &= ~1u;
	if (depressed != held_mods) {
		held_mods = depressed;
		say("%c mods %x\n", typed != NULL ? typed->name : '-', depressed);
	}
}
static void keyboard_repeat(void *data, struct wl_keyboard *keyboard, int32_t rate, int32_t delay) {
}
static const struct wl_keyboard_listener keyboard_listener = {
	.keymap = keyboard_keymap,
	.enter = keyboard_enter,
	.leave = keyboard_leave,
	.key = keyboard_key,
	.modifiers = keyboard_modifiers,
	.repeat_info = keyboard_repeat,
};

static void pointer_at(wl_fixed_t x, wl_fixed_t y) {
	pointer_x = wl_fixed_to_double(x);
	pointer_y = wl_fixed_to_double(y);
}
static void pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
		struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y) {
	last_serial = serial;
	pointed = window_of(surface);
	pointer_at(x, y);
	say("%c pointer enter\n", pointed != NULL ? pointed->name : '?');
}
static void pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
		struct wl_surface *surface) {
	last_serial = serial;
	const struct window *window = window_of(surface);
	say("%c pointer leave\n", window != NULL ? window->name : '?');
	pointed = NULL;
}
static void pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x,
		wl_fixed_t y) {
	pointer_at(x, y);
}
static void pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial, uint32_t time,
		uint32_t button, uint32_t down) {
	last_serial = serial;
	if (pointed == NULL) {
		return;
	}
	if (!down) {
		say("%c release %u\n", pointed->name, button);
		return;
	}
	say("%c press %u %.0f,%.0f%s\n", pointed->name, button, pointer_x, pointer_y,
		held_mods & 4 ? " ctrl+" : "");
	if (shy) {
		wl_pointer_release(mouse);
		return;
	}
	if (pointed->popup != NULL) {
		return;
	}
	if (drags) {
		wl_data_device_start_drag(data_device, source_new("drag"), pointed->surface, NULL, serial);
	} else if (button == BTN_RIGHT) {
		menu_open(pointed, serial);
	} else if (button == BTN_MIDDLE) {
		paste_begin(pointed, true);
	} else if (pointer_x >= 500 && pointer_y < 40) {
		paste_begin(pointed, false);
	}
}
static void pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis,
		wl_fixed_t value) {
	say("%c wheel %u %.0f\n", pointed != NULL ? pointed->name : '?', axis, wl_fixed_to_double(value));
}
static void pointer_frame(void *data, struct wl_pointer *pointer) {
}
static void pointer_source(void *data, struct wl_pointer *pointer, uint32_t source) {
}
static void pointer_stop(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis) {
}
static void pointer_discrete(void *data, struct wl_pointer *pointer, uint32_t axis, int32_t steps) {
}
static const struct wl_pointer_listener pointer_listener = {
	.enter = pointer_enter,
	.leave = pointer_leave,
	.motion = pointer_motion,
	.button = pointer_button,
	.axis = pointer_axis,
	.frame = pointer_frame,
	.axis_source = pointer_source,
	.axis_stop = pointer_stop,
	.axis_discrete = pointer_discrete,
};

static void ping(void *data, struct xdg_wm_base *base, uint32_t serial) {
	xdg_wm_base_pong(base, serial);
}
static const struct xdg_wm_base_listener wm_base_listener = {.ping = ping};

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_subcompositor_interface.name) == 0) {
		subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, wl_seat_interface.name) == 0) {
		seat = wl_registry_bind(registry, name, &wl_seat_interface, 5);
	} else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
		wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 3);
		xdg_wm_base_add_listener(wm_base, &wm_base_listener, NULL);
	} else if (strcmp(interface, wl_data_device_manager_interface.name) == 0) {
		data_manager = wl_registry_bind(registry, name, &wl_data_device_manager_interface, 3);
	} else if (strcmp(interface, zwp_primary_selection_device_manager_v1_interface.name) == 0) {
		primary_manager = wl_registry_bind(registry, name,
			&zwp_primary_selection_device_manager_v1_interface, 1);
	} else if (strcmp(interface, xdg_activation_v1_interface.name) == 0) {
		activation = wl_registry_bind(registry, name, &xdg_activation_v1_interface, 1);
	}
}
static void registry_remove(void *data, struct wl_registry *registry, uint32_t name) {
}
static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_remove,
};

static int sooner(int wait, int64_t at) {
	int left = (int)(at > now_ms() ? at - now_ms() : 0);
	return wait < 0 || left < wait ? left : wait;
}

/* What is drawn and said by the clock, however often something comes from the
 * compositor meanwhile: it answers each drawing. In how many ms to look again, or -1. */
static int tick(void) {
	int wait = -1;
	if (written[0] != '\0') {
		if (now_ms() - written_at >= 50) {
			say_written();
		} else {
			wait = sooner(wait, written_at + 50);
		}
	}
	if (later.window != NULL && now_ms() >= later.at) {
		struct window *window = later.window;
		later.window = NULL;
		command(window, later.sym, last_serial);
	} else if (later.window != NULL) {
		wait = sooner(wait, later.at);
	}
	if (paste.fd >= 0 && paste.from > now_ms()) {
		wait = sooner(wait, paste.from);
	}
	bool blinks = now_ms() - caret_at >= 60;
	for (size_t i = 0; i < 8; i++) {
		if (all[i].surface != NULL && all[i].restless > now_ms()) {
			draw(&all[i], false);
			wait = sooner(wait, now_ms() + 20);
		} else if (all[i].surface != NULL && all[i].caret) {
			if (blinks) {
				draw(&all[i], true);
				caret_at = now_ms();
			}
			wait = sooner(wait, caret_at + 60);
		}
	}
	return wait;
}

/* A token of another program's: tokens are short, and come one at a time. */
static void called(void) {
	char token[256];
	ssize_t got = read(calls, token, sizeof(token) - 1);
	if (got > 0) {
		token[got] = '\0';
		token[strcspn(token, "\n")] = '\0';
		xdg_activation_v1_activate(activation, token, window_open('c', 0x406020, NULL)->surface);
	}
}

int main(int argc, char *argv[]) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	bool one = false;
	for (int i = 1; i < argc; i++) {
		drags = drags || strcmp(argv[i], "--drag") == 0;
		one = one || strcmp(argv[i], "--one") == 0;
		shy = shy || strcmp(argv[i], "--shy") == 0;
		toolkit = toolkit || strcmp(argv[i], "--toolkit") == 0;
		app = app || strcmp(argv[i], "--app") == 0;
		if (strcmp(argv[i], "--calls") == 0 && i + 1 < argc) {
			calls = open(argv[++i], O_RDWR | O_CLOEXEC);
		}
	}
	display = wl_display_connect(NULL);
	if (display == NULL) {
		return 1;
	}
	context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	/* Until a keyboard comes, which brings one. */
	keymap = xkb_keymap_new_from_names(context, NULL, 0);
	state = xkb_state_new(keymap);
	wl_registry_add_listener(wl_display_get_registry(display), &registry_listener, NULL);
	wl_display_roundtrip(display);
	wl_keyboard_add_listener(wl_seat_get_keyboard(seat), &keyboard_listener, NULL);
	mouse = wl_seat_get_pointer(seat);
	wl_pointer_add_listener(mouse, &pointer_listener, NULL);
	data_device = wl_data_device_manager_get_data_device(data_manager, seat);
	wl_data_device_add_listener(data_device, &device_listener, NULL);
	primary_device = zwp_primary_selection_device_manager_v1_get_device(primary_manager, seat);
	zwp_primary_selection_device_v1_add_listener(primary_device, &primary_listener, NULL);
	window_open('a', 0x204060, NULL);
	if (!one) {
		while (!all[0].configured && wl_display_dispatch(display) >= 0) {
		}
		window_open('b', 0x602040, NULL);
	}
	for (;;) {
		int wait = tick();
		wl_display_flush(display);
		struct pollfd fds[] = {
			{.fd = wl_display_get_fd(display), .events = POLLIN},
			{.fd = paste.from > now_ms() ? -1 : paste.fd, .events = POLLIN},
			{.fd = calls, .events = POLLIN},
		};
		if (wl_display_prepare_read(display) != 0) {
			wl_display_dispatch_pending(display);
			continue;
		}
		int ready = poll(fds, 3, wait);
		if (ready > 0 && fds[0].revents != 0) {
			if (wl_display_read_events(display) < 0) {
				return 1;
			}
		} else {
			wl_display_cancel_read(display);
		}
		if (wl_display_dispatch_pending(display) < 0) {
			return 1;
		}
		if (ready > 0 && paste.fd >= 0 && fds[1].revents != 0) {
			paste_read();
		}
		if (ready > 0 && fds[2].revents & POLLIN) {
			called();
		}
	}
}

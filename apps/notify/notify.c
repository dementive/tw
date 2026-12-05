/*
 * tw-notify: shows the notifications programs send over D-Bus
 * (org.freedesktop.Notifications) as a list in the top right corner.
 *
 * It only runs while there is something to show. The bus starts it when a
 * program sends a notification or asks what it can do, and it leaves when
 * the last notification has gone, so the rest of the time it costs nothing.
 * To leave without losing a notification that is on its way, it first gives
 * up its name on the bus and waits for the answer: whatever was sent before
 * that has arrived by then, and whatever is sent after starts a new one.
 *
 * The D-Bus connection is dbus.c's, its messages bus.c's, with no library; the
 * text is drawn with fontconfig and FreeType. No icons, no buttons, no
 * markup, no sound: a title, a few lines of text, a click.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "dbus.h"
#include "seat.h"
#include "surface.h"
#include "config.h"
#include "draw.h"
#include "say.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))
#define NAME "org.freedesktop.Notifications"
#define PATH "/org/freedesktop/Notifications"

/* Why a notification closed, as the specification numbers it. */
enum { CLOSED_EXPIRED = 1, CLOSED_DISMISSED = 2, CLOSED_BY_CALL = 3 };

struct note {
	uint32_t id;
	int64_t deadline;  /* on the monotonic clock, in ms; 0: stays until closed */
	bool critical;
	bool has_default;  /* its program wants to hear of a click */
	char sender[64];   /* that program's name on the bus */
	char tag[64];      /* the next one with this tag replaces it; "": none */
	char summary[160];
	char body[640];
	int y, height;     /* where it is in the picture, in the picture's pixels */
};

/* Oldest first, which is top to bottom on screen. */
static struct note notes[max_shown];
static int note_count;
static uint32_t last_id;
static bool dirty; /* the screen does not show what `notes` says */

static int timeout_ms = default_timeout_ms;

_Noreturn static void quit(int status);
_Noreturn static void die(const char *why);

static int64_t now_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* --- The bus ---------------------------------------------------------------- */

#define BUS "org.freedesktop.DBus"
#define BUS_PATH "/org/freedesktop/DBus"

static bool have_name;
static bool leaving;    /* gave the name up and is waiting for the answer */
static int64_t idle_at; /* when to leave, if nothing is showing by then */

static void name_requested(const struct bus_message *reply, void *data) {
	if (reply == NULL) {
		return;
	}
	/* 1: the name is ours. 4: it already was. */
	struct bus_reader reader = reply->body;
	uint32_t result = reply->type == BUS_RETURN ? bus_read_u32(&reader) : 0;
	have_name = result == 1 || result == 4;
	if (!have_name && note_count == 0) {
		fprintf(stderr, "tw-notify: another notification service is running\n");
		quit(1);
	}
	/* Without the name but with something to show: one that was on its way
	 * as this one was leaving. It is shown, and then this one goes. */
}

static void name_request(void) {
	struct bus_writer *writer = dbus_call(BUS, BUS_PATH, BUS, "RequestName", "su");
	bus_write_string(writer, NAME);
	bus_write_u32(writer, 4); /* do not wait in line behind another owner */
	dbus_send(name_requested, NULL);
}

static void name_released(const struct bus_message *reply, void *data) {
	if (reply == NULL) {
		return;
	}
	/* What is left of this read is still answered before leaving (main()):
	 * a program that had our unique name may have sent it after the bus
	 * took the well-known one away. */
	leaving = false;
	have_name = false;
	if (note_count > 0) {
		name_request();
	}
}

static void name_release(void) {
	bus_write_string(dbus_call(BUS, BUS_PATH, BUS, "ReleaseName", "s"), NAME);
	leaving = true;
	dbus_send(name_released, NULL);
}

/* A signal about one notification, to the program that sent it. */
static struct bus_writer *signal_begin(const struct note *note, const char *member,
		const char *signature) {
	struct bus_writer *writer = dbus_signal(note->sender[0] != '\0' ? note->sender : NULL,
		PATH, NAME, member, signature);
	bus_write_u32(writer, note->id);
	return writer;
}

/* --- Notifications ---------------------------------------------------------- */

static struct note *note_find(uint32_t id) {
	for (int i = 0; i < note_count; i++) {
		if (notes[i].id == id) {
			return &notes[i];
		}
	}
	return NULL;
}

/* A notification that stands for a level (the volume keys send one each
 * press) replaces the last one with its tag, as most servers do. */
static struct note *note_find_tag(const char *tag) {
	for (int i = 0; i < note_count && tag[0] != '\0'; i++) {
		if (strcmp(notes[i].tag, tag) == 0) {
			return &notes[i];
		}
	}
	return NULL;
}

static void note_close(struct note *note, uint32_t reason) {
	say("close %u reason %u", note->id, reason);
	bus_write_u32(signal_begin(note, "NotificationClosed", "uu"), reason);
	dbus_send(NULL, NULL);
	memmove(note, note + 1, (size_t)(&notes[note_count] - (note + 1)) * sizeof(*note));
	note_count--;
	dirty = true;
	idle_at = now_ms() + linger_ms;
}

/* Before leaving with notifications still showing: their programs are
 * told they are gone, rather than wait for a signal that never comes. */
static void notes_close_all(void) {
	while (note_count > 0) {
		note_close(&notes[0], CLOSED_EXPIRED);
	}
}

/* The program is told of the click, with a token that lets it bring its
 * window forward if the compositor gave one, and the notification goes. */
static void note_invoke(struct note *note, const char *token) {
	say("action %u default%s", note->id, token != NULL ? " with a token" : "");
	if (token != NULL) {
		bus_write_string(signal_begin(note, "ActivationToken", "us"), token);
		dbus_send(NULL, NULL);
	}
	bus_write_string(signal_begin(note, "ActionInvoked", "us"), "default");
	dbus_send(NULL, NULL);
	note_close(note, CLOSED_DISMISSED);
}

/* Copies what fits, cutting between characters and not inside one. */
static void copy(char *to, size_t size, const char *from) {
	size_t length = strlen(from);
	if (length >= size) {
		length = size - 1;
		while (length > 0 && ((unsigned char)from[length] & 0xc0) == 0x80) {
			length--;
		}
	}
	memcpy(to, from, length);
	to[length] = '\0';
}

static void method_notify(const struct bus_message *call) {
	struct bus_notify read;
	if (!bus_notify_read(call, &read)) {
		dbus_answer_error(call, "org.freedesktop.DBus.Error.InvalidArgs",
			"cannot read this notification");
		return;
	}

	/* Any program may replace a notification by its id, as the
	 * specification has it (`notify-send -r` is a new program each time),
	 * and the one that replaced it hears of it from then on. */
	struct note *note = read.replaces != 0 ? note_find(read.replaces) : NULL;
	/* A tag too long to keep whole is no tag: cut short, two different
	 * ones could replace each other. */
	const char *tag = strlen(read.tag) < sizeof(note->tag) ? read.tag : "";
	if (note == NULL) {
		note = note_find_tag(tag);
	}
	if (note == NULL) {
		if (note_count == max_shown) {
			/* The oldest goes to make room, but not a critical one while
			 * there is another: the battery warning is sent once and does
			 * not expire, and must not be pushed out by chatter. */
			struct note *oldest = &notes[0];
			for (int i = note_count - 1; i >= 0; i--) {
				if (!notes[i].critical) {
					oldest = &notes[i];
				}
			}
			note_close(oldest, CLOSED_EXPIRED);
		}
		note = &notes[note_count++];
		/* An id nobody holds: 0 means none, and a program may still hold
		 * one from a tw-notify that has left since. libnotify keeps ids in
		 * a signed int, so they stay below 2^31: above, `notify-send -r`
		 * takes the id it was given for an error and aborts. */
		do {
			last_id = last_id >= INT32_MAX ? 1 : last_id + 1;
		} while (note_find(last_id) != NULL);
		*note = (struct note){.id = last_id};
	}
	copy(note->sender, sizeof(note->sender), call->sender);
	copy(note->tag, sizeof(note->tag), tag);
	copy(note->summary, sizeof(note->summary), read.summary);
	copy(note->body, sizeof(note->body), read.body);
	note->critical = read.urgency == 2;
	note->has_default = read.has_default;
	/* -1: the program leaves it to us. 0: it wants it to stay. */
	int stay = read.expire > 0 ? read.expire :
		read.expire == 0 || note->critical ? 0 : timeout_ms;
	note->deadline = stay > 0 ? now_ms() + stay : 0;
	dirty = true;
	say("show %u '%s' for %d ms", note->id, note->summary, stay);

	bus_write_u32(dbus_answer(call, "u"), note->id);
	dbus_send(NULL, NULL);
}

static const char introspection[] =
	"<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n"
	"\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
	"<node><interface name=\"" NAME "\">"
	"<method name=\"Notify\">"
	"<arg direction=\"in\" type=\"s\"/><arg direction=\"in\" type=\"u\"/>"
	"<arg direction=\"in\" type=\"s\"/><arg direction=\"in\" type=\"s\"/>"
	"<arg direction=\"in\" type=\"s\"/><arg direction=\"in\" type=\"as\"/>"
	"<arg direction=\"in\" type=\"a{sv}\"/><arg direction=\"in\" type=\"i\"/>"
	"<arg direction=\"out\" type=\"u\"/></method>"
	"<method name=\"CloseNotification\"><arg direction=\"in\" type=\"u\"/></method>"
	"<method name=\"GetCapabilities\"><arg direction=\"out\" type=\"as\"/></method>"
	"<method name=\"GetServerInformation\">"
	"<arg direction=\"out\" type=\"s\"/><arg direction=\"out\" type=\"s\"/>"
	"<arg direction=\"out\" type=\"s\"/><arg direction=\"out\" type=\"s\"/></method>"
	"<signal name=\"NotificationClosed\"><arg type=\"u\"/><arg type=\"u\"/></signal>"
	"<signal name=\"ActionInvoked\"><arg type=\"u\"/><arg type=\"s\"/></signal>"
	"<signal name=\"ActivationToken\"><arg type=\"u\"/><arg type=\"s\"/></signal>"
	"</interface></node>\n";

static void handle_call(const struct bus_message *call) {
	struct bus_writer *writer;
	bool ours = strcmp(call->interface, NAME) == 0 || call->interface[0] == '\0';
	idle_at = now_ms() + linger_ms;

	if (ours && strcmp(call->member, "Notify") == 0) {
		method_notify(call);
	} else if (ours && strcmp(call->member, "CloseNotification") == 0 &&
			strcmp(call->signature, "u") == 0) {
		struct bus_reader reader = call->body;
		struct note *note = note_find(bus_read_u32(&reader));
		if (note != NULL) {
			note_close(note, CLOSED_BY_CALL);
		}
		writer = dbus_answer(call, NULL);
		dbus_send(NULL, NULL);
	} else if (ours && strcmp(call->member, "GetCapabilities") == 0) {
		/* "actions" although no buttons are drawn: a click is the action
		 * called "default", and Chromium shows notifications of its own
		 * making when a service does not list it. */
		writer = dbus_answer(call, "as");
		size_t mark = bus_write_array_begin(writer, 4);
		bus_write_string(writer, "body");
		bus_write_string(writer, "actions");
		bus_write_array_end(writer, mark, 4);
		dbus_send(NULL, NULL);
	} else if (ours && strcmp(call->member, "GetServerInformation") == 0) {
		writer = dbus_answer(call, "ssss");
		bus_write_string(writer, "tw-notify");
		bus_write_string(writer, "tw");
		bus_write_string(writer, "1");
		bus_write_string(writer, "1.2"); /* of the specification */
		dbus_send(NULL, NULL);
	} else if ((strcmp(call->interface, "org.freedesktop.DBus.Peer") == 0 ||
			call->interface[0] == '\0') && strcmp(call->member, "Ping") == 0) {
		/* The interface is optional in a call, and no other has a Ping. */
		writer = dbus_answer(call, NULL);
		dbus_send(NULL, NULL);
	} else if (strcmp(call->interface, "org.freedesktop.DBus.Properties") == 0 &&
			strcmp(call->member, "GetAll") == 0) {
		/* There are none, which some libraries want to hear. */
		writer = dbus_answer(call, "a{sv}");
		bus_write_array_end(writer, bus_write_array_begin(writer, 8), 8);
		dbus_send(NULL, NULL);
	} else if (strcmp(call->interface, "org.freedesktop.DBus.Introspectable") == 0 &&
			strcmp(call->member, "Introspect") == 0) {
		writer = dbus_answer(call, "s");
		bus_write_string(writer, introspection);
		dbus_send(NULL, NULL);
	} else {
		dbus_answer_error(call, "org.freedesktop.DBus.Error.UnknownMethod", "no such method");
	}
}

static void incoming(const struct bus_message *message) {
	/* The rest: the bus's signals about our name. */
	if (message->type == BUS_CALL) {
		handle_call(message);
	}
}

/* The bus is gone, and the session with it. */
static void bus_lost(int fd) {
	quit(0);
}

/* --- Drawing ---------------------------------------------------------------- */

/*
 * The text is drawn with apps/common/draw.c: the font comes from fontconfig,
 * as in any other program, `font` in config.h first. It is opened with the
 * first picture, not at startup, so a program that only asks what tw-notify
 * can do costs no font; it goes when tw-notify does, which is a second
 * after the last notification.
 */
static struct surface list; /* the notifications on the screen */
static int buffer_width, buffer_height; /* of the picture, in its own pixels */

/* Logical pixels to the picture's. */
static int px(int logical) {
	return surface_px(&list, logical);
}

/*
 * One line of a notification's text, at `top`: as much of `text` as fits, cut
 * with "…" if `last` and there is more. Draws nothing without a picture.
 * Returns what is left for the next line.
 */
static const char *line_draw(struct picture *picture, int top, const char *text, bool words,
		bool last, uint32_t colour) {
	int edge = px(note_border) + px(note_padding);
	int width = (buffer_width - 2 * edge) * 64;
	size_t length = text_fit(text, width, words);
	const char *rest = text + length;
	rest += strspn(rest, " \t\r\n");
	bool cut = last && *rest != '\0';
	if (cut) {
		length = text_fit(text, width - text_advance(0x2026), false);
	}
	if (picture != NULL) {
		text_draw(picture, edge, top + font_ascent(), text, length, cut, colour);
	}
	return rest;
}

/* Draws a notification with its top edge at note->y, or without a picture
 * only measures it. Returns its height. */
static int note_draw(const struct note *note, struct picture *picture) {
	int border = px(note_border), edge = border + px(note_padding);
	int top = note->y + edge;
	if (picture != NULL) {
		picture_fill(picture, 0, note->y, buffer_width, note->height,
			note->critical ? colour_critical : colour_border);
		picture_fill(picture, border, note->y + border, buffer_width - 2 * border,
			note->height - 2 * border, colour_background);
	}
	if (note->summary[0] != '\0') {
		line_draw(picture, top, note->summary, false, true, colour_title);
		top += font_line_height();
	}
	const char *text = note->body + strspn(note->body, " \t\r\n");
	for (int line = 0; line < body_lines && *text != '\0'; line++) {
		text = line_draw(picture, top, text, true, line == body_lines - 1, colour_text);
		top += font_line_height();
	}
	return top + edge - note->y;
}

/* Decides where each notification goes, and with that how large the picture
 * is. */
static void layout(void) {
	font_size_set(px(font_size));
	/* The picture's size must be a whole number of logical pixels, or the
	 * compositor would have to stretch it: at scale 1.25, a multiple of 5. */
	int step = (int)surface_scale(&list), divisor = 120;
	while (divisor != 0) {
		int remainder = step % divisor;
		step = divisor;
		divisor = remainder;
	}
	step = (int)surface_scale(&list) / step;
	buffer_width = (px(note_width) + step - 1) / step * step;

	int y = 0;
	for (int i = 0; i < note_count; i++) {
		notes[i].y = y;
		notes[i].height = note_draw(&notes[i], NULL);
		/* Neighbours share a border. */
		y += notes[i].height - px(note_border);
	}
	buffer_height = y + px(note_border);
	int rounded = (buffer_height + step - 1) / step * step;
	notes[note_count - 1].height += rounded - buffer_height;
	buffer_height = rounded;
}

/* --- The window ------------------------------------------------------------- */

static struct wl_display *display;
static struct wl_registry *registry;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct xdg_activation_v1 *activation;

static struct zwlr_layer_surface_v1 *layer_surface;
static int asked_width, asked_height; /* the size last asked for, logical */
static bool configured;               /* the compositor has answered once */
static bool waiting;                  /* for its answer to a new size */
static bool closed; /* the compositor closed the list; acted on after the dispatch */
static int pointer_y; /* logical pixels, on the list */
static struct xdg_activation_token_v1 *token; /* being made, for a click */
static uint32_t token_for;            /* the notification it is for */

static void window_close(void) {
	if (list.wl == NULL) {
		return;
	}
	zwlr_layer_surface_v1_destroy(layer_surface);
	layer_surface = NULL;
	surface_close(&list);
	configured = waiting = closed = false;
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *layer, uint32_t configure,
		uint32_t width, uint32_t height) {
	zwlr_layer_surface_v1_ack_configure(layer, configure);
	/* A compositor repeats itself when other things on the screen change.
	 * Only the first answer and one to a new size call for a picture. */
	if (!configured || waiting) {
		dirty = true;
	}
	configured = true;
	waiting = false;
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *layer) {
	closed = true; /* surface_close() has to wait */
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
	.configure = layer_configure,
	.closed = layer_closed,
};

static void rescaled(void *data) {
	dirty = true;
}

static void window_open(void) {
	surface_open(&list, rescaled, NULL);
	/* On the overlay layer, above a fullscreen window too: a game must not
	 * hide the battery warning. No output named: the compositor picks. */
	layer_surface = zwlr_layer_shell_v1_get_layer_surface(layer_shell, list.wl, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "notifications");
	zwlr_layer_surface_v1_add_listener(layer_surface, &layer_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(layer_surface,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_margin(layer_surface, note_margin, note_margin, 0, 0);
	zwlr_layer_surface_v1_set_size(layer_surface, (uint32_t)asked_width, (uint32_t)asked_height);
	wl_surface_commit(list.wl);
	waiting = true;
}

/* The screen the list was on is gone. Opened again, it goes on one that is
 * left. Only if it had been shown: with no screen at all the compositor closes
 * it before its first configure, and it waits for one to be plugged in
 * (registry_global) instead of trying forever. */
static void window_lost(void) {
	bool shown = configured;
	window_close();
	dirty = dirty || shown;
}

/* Paints the list into a new picture and shows it. */
static void window_draw(void) {
	struct picture picture;
	if (!picture_open(&picture, buffer_width, buffer_height)) {
		die("no memory for the picture");
	}
	/* Urgent ones last: neighbours share a border, and theirs is the one
	 * that should show. */
	for (int urgent = 0; urgent <= 1; urgent++) {
		for (int i = 0; i < note_count; i++) {
			if (notes[i].critical == (urgent == 1)) {
				note_draw(&notes[i], &picture);
			}
		}
	}
	/* The compositor has the picture now, and this program holds no pixels
	 * between two changes. */
	surface_show(&list, &picture, asked_width, asked_height);
	say("draw %dx%d at scale %u/120", buffer_width, buffer_height, surface_scale(&list));
}

static void token_done(void *data, struct xdg_activation_token_v1 *made, const char *string) {
	struct note *note = note_find(token_for);
	xdg_activation_token_v1_destroy(made);
	token = NULL;
	token_for = 0;
	if (note != NULL) {
		note_invoke(note, string);
	}
}

static const struct xdg_activation_token_v1_listener token_listener = {
	.done = token_done,
};

static void entered(void) {
	say("cursor default");
}

static void motion(int x, int y) {
	pointer_y = y;
}

static void button(int x, int at, uint32_t which, bool pressed) {
	/* While the list is changing, what is on screen is not what `notes`
	 * says, and a click would land on the wrong notification. It is let
	 * go: the picture follows within a frame. */
	if (!pressed || list.wl == NULL || waiting || dirty) {
		return;
	}
	int y = pointer_y * (int)surface_scale(&list) / 120;
	struct note *note = NULL;
	for (int i = 0; i < note_count; i++) {
		if (y >= notes[i].y && y < notes[i].y + notes[i].height) {
			note = &notes[i];
		}
	}
	if (note == NULL) {
		return;
	}
	if (which != BTN_LEFT || !note->has_default) {
		note_close(note, CLOSED_DISMISSED);
	} else if (activation == NULL || token_for != 0) {
		note_invoke(note, NULL);
	} else {
		/* The program will want its window brought forward, which the
		 * compositor allows to whoever holds a token made from a click.
		 * So have one made from this click and pass it on. */
		token_for = note->id;
		token = xdg_activation_v1_get_activation_token(activation);
		xdg_activation_token_v1_add_listener(token, &token_listener, NULL);
		xdg_activation_token_v1_set_serial(token, seat_serial(), seat_get());
		xdg_activation_token_v1_set_surface(token, list.wl);
		xdg_activation_token_v1_commit(token);
	}
}

/* A click dismisses or follows; the keyboard stays where it is. */
static const struct seat_app seat = {
	.entered = entered,
	.motion = motion,
	.button = button,
};

static void registry_global(void *data, struct wl_registry *wl_registry, uint32_t name,
		const char *interface, uint32_t version) {
	/* Each at the oldest version that has what is used here: a newer one
	 * would only send events nobody listens to. */
	if (surface_global(wl_registry, name, interface, version) ||
			seat_global(&seat, wl_registry, name, interface, version)) {
		return;
	}
	if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
		layer_shell = wl_registry_bind(wl_registry, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(interface, xdg_activation_v1_interface.name) == 0) {
		activation = wl_registry_bind(wl_registry, name, &xdg_activation_v1_interface, 1);
	} else if (strcmp(interface, wl_output_interface.name) == 0 && note_count > 0 &&
			list.wl == NULL) {
		/* A screen to show the list on again, after the compositor closed
		 * it with the one it was on: a notification that does not expire
		 * would otherwise stay out of sight until the next one. */
		dirty = true;
	}
}

static void registry_global_remove(void *data, struct wl_registry *wl_registry, uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

/* Lets go of everything on the compositor, and of the connection. */
static void wayland_disconnect(void) {
	window_close();
	struct wl_proxy *proxies[] = {
		(struct wl_proxy *)token, (struct wl_proxy *)layer_shell,
		(struct wl_proxy *)activation, (struct wl_proxy *)registry,
	};
	/* Only our side of each: the compositor drops its own with the
	 * connection, and a request to some of these is an error at the
	 * versions bound. */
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
	registry = NULL;
	layer_shell = NULL;
	activation = NULL;
	token = NULL;
	token_for = 0;
}

static bool wayland_connect(void) {
	display = wl_display_connect(NULL);
	if (display == NULL) {
		fprintf(stderr, "tw-notify: no Wayland compositor to show notifications on\n");
		return false;
	}
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	if (wl_display_roundtrip(display) < 0 || !surface_globals() || layer_shell == NULL) {
		fprintf(stderr, "tw-notify: this compositor has no layer shell\n");
		wayland_disconnect();
		return false;
	}
	return true;
}

/* Brings the screen in line with `notes`. */
static void window_update(void) {
	dirty = false;
	if (note_count == 0) {
		window_close();
		return;
	}
	if (display == NULL && !wayland_connect()) {
		/* Nowhere to show them. Their programs are told they are gone. */
		notes_close_all();
		return;
	}
	font_open(font); /* once; without a font, only the frames are drawn */
	layout();
	int width = buffer_width * 120 / (int)surface_scale(&list);
	int height = buffer_height * 120 / (int)surface_scale(&list);
	bool resized = width != asked_width || height != asked_height;
	asked_width = width;
	asked_height = height;
	if (list.wl == NULL) {
		window_open();
	} else if (resized) {
		/* The compositor answers a new size with a configure event, and
		 * the picture follows that. */
		zwlr_layer_surface_v1_set_size(layer_surface, (uint32_t)width, (uint32_t)height);
		wl_surface_commit(list.wl);
		waiting = true;
	} else if (configured && !waiting) {
		window_draw();
	}
}

/* --- Main ------------------------------------------------------------------- */

_Noreturn static void quit(int status) {
	dbus_close();
	font_close();
	if (display != NULL) {
		wayland_disconnect();
	}
	exit(status);
}

/* Leaving on a failure, with the notifications closed properly first. */
_Noreturn static void die(const char *why) {
	fprintf(stderr, "tw-notify: %s\n", why);
	notes_close_all();
	quit(1);
}

/* The compositor has gone, and with it the screen: tw has stopped or
 * crashed, and the session is ending or starting it again. */
_Noreturn static void compositor_gone(void) {
	/* Or it ended the connection over a request it did not take: a fault
	 * here or there, which would otherwise end every notification unseen. */
	const struct wl_interface *interface = NULL;
	if (wl_display_get_error(display) == EPROTO) {
		uint32_t code = wl_display_get_protocol_error(display, &interface, NULL);
		fprintf(stderr, "tw-notify: the compositor refused a request (%s, error %u)\n",
			interface != NULL ? interface->name : "unknown", code);
	} else {
		say("the compositor is gone");
	}
	notes_close_all();
	quit(0);
}

int main(int argc, char *argv[]) {
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-d") == 0) {
			verbose = true;
			continue;
		}
		if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
			/* Digits and nothing else: read as 0, a typo would mean "stay
			 * until clicked". */
			char *end;
			long value = strtol(argv[++i], &end, 10);
			if (end != argv[i] && *end == '\0' && value >= 0 && value <= INT_MAX) {
				timeout_ms = (int)value;
				continue;
			}
		}
		fprintf(stderr, "usage: %s [-d] [-t <milliseconds>]\n"
			"Shows desktop notifications. The session's D-Bus starts it when a\n"
			"program sends one; it is not meant to be started by hand.\n"
			"  -d  say what it does\n"
			"  -t  how long a notification stays if its program does not say\n", argv[0]);
		return 1;
	}
	/* Ids go on from the time of day in milliseconds. One tw-notify lives
	 * at least a second, so the next starts past every id the last gave
	 * out unless it gave out more than a thousand a second: a program
	 * holding an id from an earlier one does not reach somebody else's
	 * notification with it. */
	struct timespec wall;
	clock_gettime(CLOCK_REALTIME, &wall);
	last_id = (uint32_t)(((uint64_t)wall.tv_sec * 1000 + (uint64_t)wall.tv_nsec / 1000000) %
		INT32_MAX);
	if (!dbus_open(DBUS_SESSION, incoming, bus_lost)) {
		fprintf(stderr, "tw-notify: cannot reach the session's D-Bus\n");
		return 1;
	}
	name_request();
	idle_at = now_ms() + linger_ms;

	for (;;) {
		if (dirty) {
			window_update();
		}
		/* What does not fit into the socket now is sent once it has room. */
		bool unsent = false;
		if (display != NULL && wl_display_flush(display) < 0) {
			if (errno == EAGAIN) {
				unsent = true;
			} else {
				compositor_gone();
			}
		}

		/* Sleep until a message, an event, or the next thing due: a
		 * notification's time running out, or our own when none is left. */
		int64_t now = now_ms(), wake = -1;
		if (note_count == 0 && !leaving) {
			if (now < idle_at) {
				wake = idle_at;
			} else if (have_name) {
				name_release();
			} else {
				say("leave");
				quit(0);
			}
		}
		for (int i = 0; i < note_count; i++) {
			if (notes[i].deadline != 0 && (wake < 0 || notes[i].deadline < wake)) {
				wake = notes[i].deadline;
			}
		}
		struct pollfd fds[2] = {
			{dbus_fd(), POLLIN, 0},
			{display != NULL ? wl_display_get_fd(display) : -1,
				(short)(POLLIN | (unsent ? POLLOUT : 0)), 0},
		};
		int timeout = wake < 0 ? -1 : wake > now ? (int)(wake - now) : 0;
		if (poll(fds, 2, timeout) < 0 && errno != EINTR) {
			die("cannot wait for the bus and the compositor");
		}
		if (fds[0].revents != 0) {
			dbus_read();
		}
		/* Room to send alone is not something to read: the flush at the
		 * top of the loop sends it. */
		if ((fds[1].revents & ~POLLOUT) != 0 && display != NULL &&
				wl_display_dispatch(display) < 0) {
			compositor_gone();
		}
		if (closed) {
			window_lost();
		}

		now = now_ms();
		for (int i = 0; i < note_count;) {
			if (notes[i].deadline != 0 && notes[i].deadline <= now) {
				note_close(&notes[i], CLOSED_EXPIRED);
			} else {
				i++;
			}
		}
	}
}

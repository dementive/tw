/*
 * The agent's input: clicks, keys and text for one window, beside a user who
 * works in another.
 *
 * It goes straight to the wl_pointer and wl_keyboard objects the program has
 * already, with serials of its own; there is no second seat, which few
 * programs would know what to do with. The seat's own focus never moves, so
 * nothing outside the program can tell.
 *
 * In a program where the user's pointer or keyboard is, theirs is lent: it
 * leaves, the agent's comes, does its part and goes, and theirs is back, with
 * the keys and modifiers held, all in one dispatch, so that no event of the
 * user's can fall in between. In any other program the agent's pointer and
 * keyboard stay where they were used last, as a user's would: what is under
 * the pointer goes on showing that it is, and a list of suggestions is not
 * closed by the loss of the keyboard between one step and the next. They leave
 * as soon as the user's come (agent_pointer_yield(), agent_keyboard_yield()).
 *
 * The user goes first: while they hold a button, a key or a menu open in the
 * program, and for a moment after they typed where the agent wants to, it
 * waits (user_busy()).
 */
#define _GNU_SOURCE /* memfd_create() */
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <linux/sockios.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>

#include "agent.h"
#include "tw-agent-v1-protocol.h"
#include "xdg-shell-protocol.h"

/* The user has been still for this long: they are not in the middle of a
 * word. */
#define STILL_MS 500
/* What is waited for is looked at again this often, */
#define LOOK_MS 20
/* So long after a key of the user's a click counts as right behind it. */
#define BEHIND_MS 30
/* and given up on after this long. */
#define BUSY_MS 5000
/* A program that leaves this much of what it was sent unread is not sent
 * more: one whose connection is full would be disconnected. */
#define UNREAD_MOST (48 * 1024)
#define LETTERS_AT_ONCE 200
#define DRAG_STEP_MS 12
#define NOTCH 15 /* pixels, as wlroots takes from libinput */

/* What of the user's was taken from a program for a moment. */
struct lent {
	struct wlr_surface *pointer, *keyboard;
	double sx, sy;
	bool modifiers; /* they were set to the agent's, the keyboard staying */
};

/* --- Serials ---------------------------------------------------------------- */

static uint32_t serial_next(struct tw_agent *agent, struct wlr_seat_client *client) {
	uint32_t serial = wlr_seat_client_next_serial(client);
	struct tw_agent_burst *burst = &agent->bursts[agent->burst];
	if (burst->last + 1 != serial || burst->client != client->client || burst->returned != 0 ||
			burst->scope != agent->input_scope || burst->window != agent->input_window) {
		agent->burst = (agent->burst + 1) % LENGTH(agent->bursts);
		burst = &agent->bursts[agent->burst];
		*burst = (struct tw_agent_burst){.first = serial, .client = client->client,
			.scope = agent->input_scope, .window = agent->input_window};
	}
	burst->last = serial;
	return serial;
}

static const struct tw_agent_burst *burst_find(const struct tw_agent *agent, uint32_t serial) {
	for (size_t i = 0; i < LENGTH(agent->bursts); i++) {
		const struct tw_agent_burst *burst = &agent->bursts[i];
		if (burst->first != 0 && serial - burst->first <= burst->last - burst->first) {
			return burst;
		}
	}
	return NULL;
}

uint32_t agent_serial_scope(const struct tw_agent *agent, uint32_t serial) {
	const struct tw_agent_burst *burst = burst_find(agent, serial);
	return burst != NULL ? burst->scope : 0;
}

uint32_t agent_serial_window(const struct tw_agent *agent, uint32_t serial) {
	const struct tw_agent_burst *burst = burst_find(agent, serial);
	return burst != NULL ? burst->window : 0;
}

const struct wl_client *agent_serial(const struct tw_agent *agent, uint32_t serial) {
	const struct tw_agent_burst *burst = burst_find(agent, serial);
	return burst != NULL ? burst->client : NULL;
}

/* A cursor for the agent's pointer is not the user's to see. The one asked
 * for as theirs came back is: programs go on naming that serial for as long
 * as the pointer stays. */
bool agent_cursor(struct tw_server *server, uint32_t serial) {
	const struct tw_agent_burst *burst =
		server->agent != NULL ? burst_find(server->agent, serial) : NULL;
	return burst != NULL && burst->returned != serial;
}

/* --- What is sent ------------------------------------------------------------ */

/* A resource the seat has given up on has no user data any more. */
#define for_each_alive(resource, list) \
	wl_resource_for_each(resource, list) \
		if (wl_resource_get_user_data(resource) != NULL)

static void frame(struct wl_resource *pointer) {
	if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION) {
		wl_pointer_send_frame(pointer);
	}
}

static void send_leave(struct tw_agent *agent, struct wlr_seat_client *client,
		struct wlr_surface *surface) {
	uint32_t serial = serial_next(agent, client);
	struct wl_resource *pointer;
	for_each_alive(pointer, &client->pointers) {
		wl_pointer_send_leave(pointer, serial, surface->resource);
		frame(pointer);
	}
}

static uint32_t send_enter(struct tw_agent *agent, struct wlr_seat_client *client,
		struct wlr_surface *surface, double sx, double sy) {
	uint32_t serial = serial_next(agent, client);
	struct wl_resource *pointer;
	for_each_alive(pointer, &client->pointers) {
		wl_pointer_send_enter(pointer, serial, surface->resource, wl_fixed_from_double(sx),
			wl_fixed_from_double(sy));
		frame(pointer);
	}
	return serial;
}

static void send_motion(struct wlr_seat_client *client, uint32_t time, double sx, double sy) {
	struct wl_resource *pointer;
	for_each_alive(pointer, &client->pointers) {
		wl_pointer_send_motion(pointer, time, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
		frame(pointer);
	}
}

static void send_button(struct tw_agent *agent, struct wlr_seat_client *client, uint32_t time,
		uint32_t button, bool down) {
	uint32_t serial = serial_next(agent, client);
	struct wl_resource *pointer;
	for_each_alive(pointer, &client->pointers) {
		wl_pointer_send_button(pointer, serial, time, button,
			down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
		frame(pointer);
	}
}

/* Whole notches of a wheel, one event for each axis. */
static void send_wheel(struct wlr_seat_client *client, uint32_t time, int right, int down) {
	const int notches[] = {
		[WL_POINTER_AXIS_VERTICAL_SCROLL] = down,
		[WL_POINTER_AXIS_HORIZONTAL_SCROLL] = right,
	};
	struct wl_resource *pointer;
	for_each_alive(pointer, &client->pointers) {
		int version = wl_resource_get_version(pointer);
		if (version >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION) {
			wl_pointer_send_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
		}
		for (uint32_t axis = 0; axis < LENGTH(notches); axis++) {
			if (notches[axis] == 0) {
				continue;
			}
			if (version >= WL_POINTER_AXIS_VALUE120_SINCE_VERSION) {
				wl_pointer_send_axis_value120(pointer, axis, notches[axis] * 120);
			} else if (version >= WL_POINTER_AXIS_DISCRETE_SINCE_VERSION) {
				wl_pointer_send_axis_discrete(pointer, axis, notches[axis]);
			}
			wl_pointer_send_axis(pointer, time, axis, wl_fixed_from_int(notches[axis] * NOTCH));
		}
		frame(pointer);
	}
}

static void send_modifiers(struct tw_agent *agent, struct wlr_seat_client *client,
		const struct wlr_keyboard_modifiers *modifiers) {
	uint32_t serial = serial_next(agent, client);
	struct wl_resource *keyboard;
	for_each_alive(keyboard, &client->keyboards) {
		wl_keyboard_send_modifiers(keyboard, serial, modifiers->depressed, modifiers->latched,
			modifiers->locked, modifiers->group);
	}
}

static void send_mods(struct tw_agent *agent, struct wlr_seat_client *client, uint32_t mods,
		uint32_t group) {
	send_modifiers(agent, client,
		&(struct wlr_keyboard_modifiers){.depressed = mods, .group = group});
}

static void send_key(struct tw_agent *agent, struct wlr_seat_client *client, uint32_t time,
		uint32_t code, bool down) {
	uint32_t serial = serial_next(agent, client);
	struct wl_resource *keyboard;
	for_each_alive(keyboard, &client->keyboards) {
		wl_keyboard_send_key(keyboard, serial, time, code,
			down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
	}
}

static void send_keyboard_leave(struct tw_agent *agent, struct wlr_seat_client *client,
		struct wlr_surface *surface) {
	uint32_t serial = serial_next(agent, client);
	struct wl_resource *keyboard;
	for_each_alive(keyboard, &client->keyboards) {
		wl_keyboard_send_leave(keyboard, serial, surface->resource);
	}
}

static void send_keyboard_enter(struct tw_agent *agent, struct wlr_seat_client *client,
		struct wlr_surface *surface, uint32_t keys[], size_t count) {
	struct wl_array held = {.data = keys, .size = count * sizeof(keys[0])};
	uint32_t serial = serial_next(agent, client);
	struct wl_resource *keyboard;
	for_each_alive(keyboard, &client->keyboards) {
		wl_keyboard_send_enter(keyboard, serial, surface->resource, &held);
	}
}

static void send_keymap(struct wlr_seat_client *client, int fd, uint32_t size) {
	struct wl_resource *keyboard;
	for_each_alive(keyboard, &client->keyboards) {
		wl_keyboard_send_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, size);
	}
}

static struct wlr_seat_client *surface_seat(const struct tw_agent *agent,
		const struct wlr_surface *surface) {
	return wlr_seat_client_for_wl_client(agent->server->seat,
		wl_resource_get_client(surface->resource));
}

/* What the user holds down: the modifiers of the keyboard they used last. */
static struct wlr_keyboard_modifiers user_modifiers(const struct tw_agent *agent) {
	return wlr_seat_get_keyboard(agent->server->seat)->modifiers;
}

/* The program sees the modifiers it would without the agent. */
static void modifiers_return(struct tw_agent *agent, struct wlr_seat_client *client) {
	struct wlr_keyboard_modifiers held = {0};
	if (agent->server->seat->keyboard_state.focused_client == client) {
		held = user_modifiers(agent);
	}
	send_modifiers(agent, client, &held);
}

/* --- The agent's pointer and keyboard ------------------------------------------ */

static void handle_pointer_destroy(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, pointer_destroy);
	struct wlr_seat_client *client = surface_seat(agent, agent->pointer);
	if (agent->drag != NULL && client != NULL) {
		modifiers_return(agent, client);
	}
	wl_list_remove(&agent->pointer_destroy.link);
	agent->pointer = NULL;
	agent->drag = NULL;
}

/* Out of the surface it is in; a button that is still down is let go first. */
static void pointer_leave(struct tw_agent *agent) {
	if (agent->pointer == NULL) {
		return;
	}
	struct wlr_seat_client *client = surface_seat(agent, agent->pointer);
	if (client != NULL) {
		if (agent->drag != NULL) {
			send_button(agent, client, (uint32_t)now_ms(), agent->drag->button, false);
			modifiers_return(agent, client);
		}
		send_leave(agent, client, agent->pointer);
	}
	wl_list_remove(&agent->pointer_destroy.link);
	agent->pointer = NULL;
	agent->drag = NULL;
}

static void pointer_move(struct tw_agent *agent, struct wlr_seat_client *client,
		struct wlr_surface *surface, uint32_t time, double sx, double sy) {
	if (agent->pointer != surface) {
		pointer_leave(agent);
		send_enter(agent, client, surface, sx, sy);
		agent->pointer = surface;
		agent->pointer_destroy.notify = handle_pointer_destroy;
		wl_signal_add(&surface->events.destroy, &agent->pointer_destroy);
	}
	send_motion(client, time, sx, sy);
}

static void handle_keyboard_destroy(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, keyboard_destroy);
	wl_list_remove(&agent->keyboard_destroy.link);
	agent->keyboard = NULL;
}

static void keyboard_leave(struct tw_agent *agent) {
	if (agent->keyboard == NULL) {
		return;
	}
	struct wlr_seat_client *client = surface_seat(agent, agent->keyboard);
	if (client != NULL) {
		send_keyboard_leave(agent, client, agent->keyboard);
	}
	wl_list_remove(&agent->keyboard_destroy.link);
	agent->keyboard = NULL;
}

static void keyboard_enter(struct tw_agent *agent, struct wlr_seat_client *client,
		struct wlr_surface *surface) {
	if (agent->keyboard == surface) {
		return;
	}
	keyboard_leave(agent);
	send_keyboard_enter(agent, client, surface, NULL, 0);
	send_mods(agent, client, 0, 0);
	agent->keyboard = surface;
	agent->keyboard_destroy.notify = handle_keyboard_destroy;
	wl_signal_add(&surface->events.destroy, &agent->keyboard_destroy);
}

void agent_let_go(struct tw_agent *agent) {
	pointer_leave(agent);
	keyboard_leave(agent);
}

void agent_pointer_yield(struct tw_server *server, struct wlr_surface *surface) {
	struct tw_agent *agent = server->agent;
	if (agent != NULL && agent->pointer != NULL && surface != NULL &&
			wl_resource_get_client(agent->pointer->resource) ==
			wl_resource_get_client(surface->resource)) {
		pointer_leave(agent);
	}
}

void agent_keyboard_yield(struct tw_server *server, struct wlr_surface *surface) {
	struct tw_agent *agent = server->agent;
	if (agent == NULL || surface == NULL) {
		return;
	}
	struct wl_client *client = wl_resource_get_client(surface->resource);
	if (agent->keyboard != NULL &&
			wl_resource_get_client(agent->keyboard->resource) == client) {
		keyboard_leave(agent);
	}
	agent_clip_return(agent, client);
}

/* --- Lending the user's ---------------------------------------------------------- */

static struct wlr_seat *agent_seat(const struct tw_agent *agent) {
	return agent->server->seat;
}

static void pointer_lend(struct tw_agent *agent, struct wlr_seat_client *client,
		struct lent *lent) {
	const struct wlr_seat_pointer_state *state = &agent_seat(agent)->pointer_state;
	if (state->focused_client == client && state->focused_surface != NULL) {
		lent->pointer = state->focused_surface;
		lent->sx = state->sx;
		lent->sy = state->sy;
		send_leave(agent, client, lent->pointer);
	}
}

/* The program is to see the agent's modifiers and not the user's. A program
 * keeps count of them also while it has no keyboard focus. */
static void modifiers_lend(struct tw_agent *agent, struct wlr_seat_client *client,
		uint32_t mods, struct lent *lent) {
	struct wlr_keyboard_modifiers held = {0};
	if (agent_seat(agent)->keyboard_state.focused_client == client) {
		held = user_modifiers(agent);
	}
	if (mods != 0 || held.depressed != 0 || held.latched != 0) {
		send_mods(agent, client, mods, held.group);
		lent->modifiers = true;
	}
}

/* The keyboard, for the surface; not lent when the user's is in it already. */
static void keyboard_lend(struct tw_agent *agent, struct wlr_seat_client *client,
		struct wlr_surface *surface, struct lent *lent) {
	const struct wlr_seat_keyboard_state *state = &agent_seat(agent)->keyboard_state;
	if (state->focused_client != client || state->focused_surface == NULL) {
		keyboard_enter(agent, client, surface);
	} else if (state->focused_surface == surface) {
		send_mods(agent, client, 0, 0);
		lent->modifiers = true;
	} else {
		lent->keyboard = state->focused_surface;
		send_keyboard_leave(agent, client, lent->keyboard);
		keyboard_enter(agent, client, surface);
	}
}

/* Everything is the user's again, as it was. */
static void lend_end(struct tw_agent *agent, struct wlr_seat_client *client,
		const struct lent *lent) {
	if (lent->keyboard != NULL) {
		uint32_t keys[WLR_KEYBOARD_KEYS_CAP];
		size_t count = keyboard_held(agent->server, keys, LENGTH(keys), NULL);
		keyboard_leave(agent);
		send_keyboard_enter(agent, client, lent->keyboard, keys, count);
	}
	if (lent->keyboard != NULL || lent->modifiers) {
		modifiers_return(agent, client);
	}
	if (lent->pointer != NULL) {
		pointer_leave(agent);
		uint32_t serial = send_enter(agent, client, lent->pointer, lent->sx, lent->sy);
		agent->bursts[agent->burst].returned = serial;
	}
}

/*
 * The keyboard comes anew to the window that has it, before the user's press
 * of `keycode`. GTK 4 goes on for one more key as if the menu had it that has
 * just been told to close, and that would be a letter of theirs.
 */
void agent_keyboard_again(struct tw_agent *agent, uint32_t keycode) {
	struct wlr_seat_keyboard_state *state = &agent->server->seat->keyboard_state;
	uint32_t keys[WLR_KEYBOARD_KEYS_CAP];
	size_t held = keyboard_held(agent->server, keys, LENGTH(keys), NULL), count = 0;
	if (state->focused_client == NULL || state->focused_surface == NULL) {
		return;
	}
	for (size_t i = 0; i < held; i++) {
		if (keys[i] != keycode) {
			keys[count++] = keys[i];
		}
	}
	send_keyboard_leave(agent, state->focused_client, state->focused_surface);
	send_keyboard_enter(agent, state->focused_client, state->focused_surface, keys, count);
	modifiers_return(agent, state->focused_client);
}

/* The same for the pointer and their click. */
void agent_pointer_again(struct tw_agent *agent) {
	const struct wlr_seat_pointer_state *state = &agent->server->seat->pointer_state;
	if (state->focused_client == NULL || state->focused_surface == NULL ||
			state->button_count > 0) {
		return;
	}
	send_leave(agent, state->focused_client, state->focused_surface);
	uint32_t serial = send_enter(agent, state->focused_client, state->focused_surface, state->sx,
		state->sy);
	agent->bursts[agent->burst].returned = serial;
}

/* --- Whose turn it is ------------------------------------------------------------- */

/* The program whose menu has the seat, or NULL. */
static struct wl_client *menu_client(const struct tw_server *server) {
	struct wlr_xdg_popup_grab *grab;
	wl_list_for_each(grab, &server->xdg_shell->popup_grabs, link) {
		if (server->seat->pointer_state.grab == &grab->pointer_grab) {
			return grab->client;
		}
	}
	return NULL;
}

/* Whether this may paste, or choose "Paste" in a menu. */
static bool may_paste(const struct tw_agent_held *held, const struct tw_agent_request *request) {
	bool menu = agent_menus_open(held->agent, held->client);
	switch (request->kind) {
	case TW_AGENT_CLICK:
		return menu || request->button == BTN_MIDDLE;
	case TW_AGENT_KEY:
		return menu || (request->modifiers & ~(uint32_t)TW_AGENT_WINDOW_V1_MODIFIER_SHIFT) != 0 ||
			(request->modifiers != 0 && request->sym == XKB_KEY_Insert) ||
			request->sym >= XKB_KEY_XF86MonBrightnessUp; /* the keys Copy, Cut and Paste */
	default:
		return false;
	}
}

/* Whether it waits for the user to stop typing in other windows of the
 * program too: a menu may take the keys of all of them (GTK 4, Qt 6), and the
 * clipboard is every window's. */
static bool needs_still(const struct tw_agent_held *held, const struct tw_agent_request *request) {
	return (request->kind == TW_AGENT_CLICK && request->button == BTN_RIGHT) ||
		agent_menus_open(held->agent, held->client) || may_paste(held, request);
}

static int left_until(int64_t when) {
	int64_t left = when - now_ms();
	return left > 0 ? (int)left : 0;
}

/* In how many ms to look whether the user is out of the way; 0: they are. */
static int user_busy(const struct tw_agent_held *held, const struct tw_agent_request *request) {
	const struct tw_server *server = held->agent->server;
	const struct wlr_seat *seat = server->seat;
	const struct wlr_seat_client *pointed = seat->pointer_state.focused_client;
	const struct wlr_seat_client *typed = seat->keyboard_state.focused_client;
	const struct wlr_drag *drag = seat->drag;
	bool pointing = pointed != NULL && pointed->client == held->client;
	bool typing = typed != NULL && typed->client == held->client;
	bool more = false;
	if ((pointing && (seat->pointer_state.button_count > 0 || server->active_constraint != NULL)) ||
			(drag != NULL && ((drag->seat_client != NULL && drag->seat_client->client == held->client) ||
			(drag->focus_client != NULL && drag->focus_client->client == held->client))) ||
			menu_client(server) == held->client) {
		return LOOK_MS;
	}
	bool lends = request->kind == TW_AGENT_KEY || request->kind == TW_AGENT_TEXT || request->kind == TW_AGENT_STILL ||
		request->modifiers != 0;
	if (typing && lends) {
		keyboard_held(held->agent->server, NULL, 0, &more);
		if (more) {
			return LOOK_MS;
		}
	}
	/* The helper of the X11 programs does not keep to the order in which it is
	 * told of its windows, so nothing of the user's is lent there: a key would
	 * land in the window they are in. */
	const struct wlr_surface *own = held->window->xdg_toplevel->base->surface;
	bool points = request->kind == TW_AGENT_CLICK || request->kind == TW_AGENT_DRAG ||
		request->kind == TW_AGENT_SCROLL;
	if (held->x11 && ((pointing && points && seat->pointer_state.focused_surface != own) ||
			(typing && seat->keyboard_state.focused_surface != own &&
			(lends || user_modifiers(held->agent).depressed != 0)))) {
		return LOOK_MS;
	}
	/* What they have just done with a shortcut or a button may be a copy, or a
	 * window that opens. A program answers in its own time and by the last
	 * serial it was sent, which must still be theirs then. */
	int wait = left_until(held->program_acted_ms + STILL_MS);
	if (wait == 0 && held->typed_ms != 0) {
		wait = left_until(held->typed_ms + STILL_MS);
	}
	if (wait > 0 || held->program_typed_ms == 0) {
		return wait;
	}
	/* Any click may open a menu. While they type, one that is not known to
	 * goes right behind a key of theirs: the menu is there, and closes, before
	 * the next. */
	wait = left_until(held->program_typed_ms + STILL_MS);
	return wait > 0 && !needs_still(held, request) && (request->kind != TW_AGENT_CLICK ||
		now_ms() - held->program_typed_ms < BEHIND_MS) ? 0 : wait;
}

/* Whether the program has read what it was sent before. */
static bool program_reads(const struct tw_agent_held *held) {
	int unread = 0;
	return ioctl(wl_client_get_fd(held->client), SIOCOUTQ, &unread) != 0 || unread < UNREAD_MOST;
}

/* --- The pointer's requests ------------------------------------------------------- */

static uint32_t mods_of(uint32_t modifiers) {
	return (modifiers & TW_AGENT_WINDOW_V1_MODIFIER_SHIFT ? WLR_MODIFIER_SHIFT : 0) |
		(modifiers & TW_AGENT_WINDOW_V1_MODIFIER_CTRL ? WLR_MODIFIER_CTRL : 0) |
		(modifiers & TW_AGENT_WINDOW_V1_MODIFIER_ALT ? WLR_MODIFIER_ALT : 0) |
		(modifiers & TW_AGENT_WINDOW_V1_MODIFIER_SUPER ? WLR_MODIFIER_LOGO : 0);
}

/* The surface under a point of the window: a menu's first, else the window's
 * own, but not the shadow it draws around itself. */
static struct wlr_surface *surface_at(const struct tw_agent_held *held, int x, int y,
		double *sx, double *sy) {
	struct wlr_xdg_surface *base = held->window->xdg_toplevel->base;
	struct wlr_box geometry = window_geometry(held->window);
	struct wlr_surface *surface = wlr_xdg_surface_popup_surface_at(base, x + geometry.x,
		y + geometry.y, sx, sy);
	if (surface == NULL && x >= 0 && y >= 0 && x < geometry.width && y < geometry.height) {
		surface = wlr_surface_surface_at(base->surface, x + geometry.x, y + geometry.y, sx, sy);
	}
	return surface;
}

/* A click beside the agent's menus closes them, as one beside the user's
 * does; the user's seat has nothing to do with it (agent.c). */
static void close_beside(const struct tw_agent_held *held, struct wlr_surface *surface) {
	if (agent_menu_of(held->agent, surface) == NULL) {
		agent_menus_close(held->agent, held->client);
	}
}

static uint32_t input_click(struct tw_agent_held *held, struct wlr_seat_client *client,
		const struct tw_agent_request *request) {
	struct tw_agent *agent = held->agent;
	double sx, sy;
	struct wlr_surface *surface = surface_at(held, request->x, request->y, &sx, &sy);
	if (surface == NULL) {
		return TW_AGENT_V1_STATUS_NOTHING_THERE;
	}
	if (request->count > 0) {
		close_beside(held, surface);
	}
	struct lent lent = {0};
	uint32_t time = (uint32_t)now_ms();
	modifiers_lend(agent, client, mods_of(request->modifiers), &lent);
	pointer_lend(agent, client, &lent);
	pointer_move(agent, client, surface, time, sx, sy);
	for (uint32_t i = 0; i < request->count; i++) {
		send_button(agent, client, time++, request->button, true);
		send_button(agent, client, time++, request->button, false);
	}
	lend_end(agent, client, &lent);
	agent_arrow(held, request->x, request->y);
	return TW_AGENT_V1_STATUS_OK;
}

static uint32_t input_scroll(struct tw_agent_held *held, struct wlr_seat_client *client,
		const struct tw_agent_request *request) {
	struct tw_agent *agent = held->agent;
	double sx, sy;
	struct wlr_surface *surface = surface_at(held, request->x, request->y, &sx, &sy);
	if (surface == NULL) {
		return TW_AGENT_V1_STATUS_NOTHING_THERE;
	}
	struct lent lent = {0};
	uint32_t time = (uint32_t)now_ms();
	modifiers_lend(agent, client, mods_of(request->modifiers), &lent);
	pointer_lend(agent, client, &lent);
	pointer_move(agent, client, surface, time, sx, sy);
	send_wheel(client, time, request->to_x, request->to_y);
	lend_end(agent, client, &lent);
	agent_arrow(held, request->x, request->y);
	return TW_AGENT_V1_STATUS_OK;
}

static void drag_step(struct tw_agent_held *held, struct wlr_seat_client *client,
		struct tw_agent_request *request, uint32_t time) {
	double part = (double)++request->step / request->steps;
	double dx = (request->to_x - request->x) * part, dy = (request->to_y - request->y) * part;
	/* All of it in the pixels of the surface it was pressed on, wherever it
	 * gets to: a held button keeps the pointer there. */
	send_motion(client, time, request->sx + dx, request->sy + dy);
	agent_arrow(held, request->x + (int)lround(dx), request->y + (int)lround(dy));
}

/*
 * Programs tell a drag from a click by the pointer moving while the button is
 * down, and some by the time that takes, so it goes in steps, a few to a
 * frame. Not where the user's pointer or modifiers would have to be lent
 * meanwhile: there it is all in one dispatch.
 */
static int input_drag(struct tw_agent_held *held, struct wlr_seat_client *client,
		struct tw_agent_request *request) {
	struct tw_agent *agent = held->agent;
	const struct wlr_seat *seat = agent_seat(agent);
	uint32_t time = (uint32_t)now_ms();
	if (request->step > request->steps) {
		/* It has had a moment to say that it is a drag and drop. */
		agent_done(held, request, request->dropped ? TW_AGENT_V1_STATUS_FAILED :
			TW_AGENT_V1_STATUS_OK);
		return 0;
	}
	if (request->steps > 0) {
		if (agent->drag != request) {
			/* The surface went, or the user came, or input to another window. */
			agent_done(held, request, TW_AGENT_V1_STATUS_BUSY);
			return 0;
		}
		if (request->step < request->steps) {
			drag_step(held, client, request, time);
			return DRAG_STEP_MS;
		}
		send_button(agent, client, time, request->button, false);
		agent->drag = NULL;
		if (request->modifiers != 0) {
			send_mods(agent, client, 0, 0);
		}
		request->step++;
		return DRAG_STEP_MS;
	}
	struct wlr_surface *surface = surface_at(held, request->x, request->y,
		&request->sx, &request->sy);
	if (surface == NULL) {
		agent_done(held, request, TW_AGENT_V1_STATUS_NOTHING_THERE);
		return 0;
	}
	close_beside(held, surface);
	double way = hypot(request->to_x - request->x, request->to_y - request->y);
	request->steps = way < 80 ? 4 : way > 600 ? 30 : (int)(way / 20);
	bool lend = seat->pointer_state.focused_client == client ||
		seat->keyboard_state.focused_client == client;
	struct lent lent = {0};
	modifiers_lend(agent, client, mods_of(request->modifiers), &lent);
	pointer_lend(agent, client, &lent);
	pointer_move(agent, client, surface, time, request->sx, request->sy);
	send_button(agent, client, time, request->button, true);
	agent->drag = request;
	agent_arrow(held, request->x, request->y);
	if (!lend) {
		return DRAG_STEP_MS;
	}
	while (request->step < request->steps) {
		drag_step(held, client, request, ++time);
	}
	send_button(agent, client, ++time, request->button, false);
	agent->drag = NULL;
	lend_end(agent, client, &lent);
	request->step++;
	return DRAG_STEP_MS;
}

bool agent_drag_refused(struct tw_server *server, uint32_t serial) {
	struct tw_agent *agent = server->agent;
	if (agent == NULL || agent_serial(agent, serial) == NULL) {
		return false;
	}
	struct tw_agent_held *held;
	wl_list_for_each(held, &agent->held, link) {
		struct tw_agent_request *request;
		wl_list_for_each(request, &held->requests, link) {
			if (request->kind == TW_AGENT_DRAG && request->steps > 0) {
				request->dropped = true;
			}
		}
	}
	return true;
}

/* --- Keymaps ------------------------------------------------------------------------ */

static void keymap_drop(struct tw_agent_keymap *keymap) {
	if (keymap->fd >= 0) {
		close(keymap->fd);
	}
	*keymap = (struct tw_agent_keymap){.fd = -1};
}

/* The keymap as a file programs can map and nobody can change. */
static bool keymap_share(struct tw_agent_keymap *shared, struct xkb_keymap *keymap) {
	keymap_drop(shared);
	char *text = keymap != NULL ? xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1) : NULL;
	if (text == NULL) {
		return false;
	}
	size_t size = strlen(text) + 1;
	int fd = memfd_create("tw-agent-keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	bool ok = fd >= 0 && write(fd, text, size) == (ssize_t)size &&
		fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) == 0;
	free(text);
	if (!ok) {
		if (fd >= 0) {
			close(fd);
		}
		return false;
	}
	*shared = (struct tw_agent_keymap){.fd = fd, .size = (uint32_t)size};
	return true;
}

/* The user's keymap is the one to type by, as every program has it. */
static struct xkb_keymap *keymap_current(struct tw_agent *agent) {
	struct xkb_keymap *keymap = wlr_seat_get_keyboard(agent_seat(agent))->keymap;
	if (keymap != agent->keymap) {
		xkb_keymap_unref(agent->keymap);
		agent->keymap = keymap != NULL ? xkb_keymap_ref(keymap) : NULL;
		memset(agent->keys, 0, sizeof(agent->keys));
	}
	return agent->keymap;
}

/* The program had another for a while. */
static void keymap_restore(struct tw_agent *agent, struct wlr_seat_client *client) {
	const struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(agent_seat(agent));
	send_keymap(client, keyboard->keymap_fd, (uint32_t)keyboard->keymap_size);
}

static struct tw_agent_key key_look(struct xkb_keymap *keymap, xkb_keysym_t sym) {
	struct tw_agent_key key = {.looked = true};
	xkb_keycode_t least = xkb_keymap_min_keycode(keymap), most = xkb_keymap_max_keycode(keymap);
	/* The user's first layout before their second, and a key without Shift
	 * before one with it. */
	for (xkb_layout_index_t layout = 0; layout < xkb_keymap_num_layouts(keymap); layout++) {
		for (xkb_level_index_t level = 0; level < 8; level++) {
			for (xkb_keycode_t code = least > 8 ? least : 8; code <= most; code++) {
				const xkb_keysym_t *syms;
				xkb_mod_mask_t masks[8];
				if (layout >= xkb_keymap_num_layouts_for_key(keymap, code) ||
						level >= xkb_keymap_num_levels_for_key(keymap, code, layout) ||
						xkb_keymap_key_get_syms_by_level(keymap, code, layout, level, &syms) != 1 ||
						syms[0] != sym) {
					continue;
				}
				size_t count = xkb_keymap_key_get_mods_for_level(keymap, code, layout, level,
					masks, LENGTH(masks));
				if (count == 0) {
					continue;
				}
				key.code = code - 8;
				key.group = layout;
				key.mods = masks[0];
				for (size_t i = 1; i < count && (key.mods & WLR_MODIFIER_CAPS) != 0; i++) {
					key.mods = masks[i];
				}
				key.found = true;
				return key;
			}
		}
	}
	return key;
}

static struct tw_agent_key key_find(struct tw_agent *agent, xkb_keysym_t sym) {
	if (sym >= LENGTH(agent->keys)) {
		return key_look(agent->keymap, sym);
	}
	if (!agent->keys[sym].looked) {
		agent->keys[sym] = key_look(agent->keymap, sym);
	}
	return agent->keys[sym];
}

/* Where the letters of a keymap made for them are: the places of letters, as
 * programs may look at the place of a key too, and Escape's would be read as
 * that. */
static uint32_t letter_code(size_t index) {
	static const uint32_t rows[] = {KEY_Q, KEY_A, KEY_Z};
	return rows[index / 10] + (uint32_t)(index % 10);
}

static bool letters_make(struct tw_agent *agent, const xkb_keysym_t letters[], size_t count) {
	char text[4096];
	size_t at = (size_t)snprintf(text, sizeof(text),
		"xkb_keymap { xkb_keycodes { minimum = 8; maximum = 255;");
	for (size_t i = 0; i < count; i++) {
		at += (size_t)snprintf(text + at, sizeof(text) - at, " <L%02zu> = %u;", i,
			letter_code(i) + 8);
	}
	at += (size_t)snprintf(text + at, sizeof(text) - at, " }; xkb_types { include \"complete\" };"
		" xkb_compatibility { include \"complete\" }; xkb_symbols {");
	for (size_t i = 0; i < count; i++) {
		char name[64];
		if (xkb_keysym_get_name(letters[i], name, sizeof(name)) < 0) {
			return false;
		}
		at += (size_t)snprintf(text + at, sizeof(text) - at, " key <L%02zu> { [ %s ] };", i, name);
	}
	snprintf(text + at, sizeof(text) - at, " }; };");
	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES);
	struct xkb_keymap *keymap = context == NULL ? NULL : xkb_keymap_new_from_string(context, text,
		XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	xkb_context_unref(context);
	bool made = keymap_share(&agent->letters, keymap);
	xkb_keymap_unref(keymap);
	agent->letter_count = made ? count : 0;
	memcpy(agent->letter, letters, count * sizeof(letters[0]));
	return made;
}

static int letter_find(const xkb_keysym_t letters[], size_t count, xkb_keysym_t sym) {
	for (size_t i = 0; i < count; i++) {
		if (letters[i] == sym) {
			return (int)i;
		}
	}
	return -1;
}

/* --- Text and keys ------------------------------------------------------------------- */

/* The next letter of UTF-8, or 0 at the end and -1 for what is none. */
static int32_t letter_next(const char *text, size_t *at) {
	const unsigned char *byte = (const unsigned char *)text + *at;
	int more = byte[0] < 0x80 ? 0 : (byte[0] & 0xe0) == 0xc0 ? 1 : (byte[0] & 0xf0) == 0xe0 ? 2 :
		(byte[0] & 0xf8) == 0xf0 ? 3 : -1;
	if (more < 0) {
		return -1;
	}
	int32_t letter = more == 0 ? byte[0] : byte[0] & (0x3f >> more);
	for (int i = 1; i <= more; i++) {
		if ((byte[i] & 0xc0) != 0x80) {
			return -1;
		}
		letter = letter << 6 | (byte[i] & 0x3f);
	}
	if (letter == 0) {
		return more == 0 ? 0 : -1; /* a zero in two bytes does not end a text */
	}
	*at += (size_t)more + 1;
	return letter;
}

/* The key that writes a letter; 0 for one that is passed over. */
static xkb_keysym_t letter_sym(int32_t letter) {
	switch (letter) {
	case '\n':
		return XKB_KEY_Return;
	case '\t':
		return XKB_KEY_Tab;
	default:
		return letter < ' ' || letter == 0x7f ? 0 : xkb_utf32_to_keysym((uint32_t)letter);
	}
}

/*
 * One stroke of a text. By the user's keymap where that has the letter, else by
 * the one made for this piece of text; a change from one to the other is sent
 * as it comes.
 */
struct strokes {
	bool letters;         /* the keymap made for them is in force */
	uint32_t mods, group; /* as last sent */
};

static void stroke(struct tw_agent *agent, struct wlr_seat_client *client, uint32_t time,
		xkb_keysym_t sym, struct strokes *state) {
	struct tw_agent_key key = key_find(agent, sym);
	bool letters = !key.found;
	if (letters) {
		int index = letter_find(agent->letter, agent->letter_count, sym);
		if (index < 0) {
			return;
		}
		key = (struct tw_agent_key){.code = letter_code((size_t)index)};
	}
	if (letters != state->letters) {
		if (letters) {
			send_keymap(client, agent->letters.fd, agent->letters.size);
		} else {
			keymap_restore(agent, client);
		}
		send_mods(agent, client, key.mods, key.group);
	} else if (key.mods != state->mods || key.group != state->group) {
		send_mods(agent, client, key.mods, key.group);
	}
	*state = (struct strokes){letters, key.mods, key.group};
	send_key(agent, client, time, key.code, true);
	send_key(agent, client, time, key.code, false);
}

/* How far the next piece of a text goes, with the keymap for what the user's
 * lacks made. False if it cannot be written. */
static bool text_prepare(struct tw_agent *agent, const char *text, size_t at, size_t *end) {
	xkb_keysym_t letters[TW_AGENT_LETTERS];
	size_t count = 0;
	bool made = true;
	for (int i = 0; i < LETTERS_AT_ONCE; i++) {
		size_t next = at;
		int32_t letter = letter_next(text, &next);
		xkb_keysym_t sym = letter > 0 ? letter_sym(letter) : 0;
		if (letter < 0) {
			return false;
		}
		if (letter == 0) {
			break;
		}
		if (sym != 0 && !key_find(agent, sym).found && letter_find(letters, count, sym) < 0) {
			if (count == LENGTH(letters)) {
				break;
			}
			letters[count++] = sym;
			made = made && letter_find(agent->letter, agent->letter_count, sym) >= 0;
		}
		at = next;
	}
	*end = at;
	return made || letters_make(agent, letters, count);
}

/* Whether the user's own keymap writes all of it. */
static bool text_known(struct tw_agent *agent, const char *text) {
	int32_t letter;
	for (size_t at = 0; (letter = letter_next(text, &at)) > 0;) {
		xkb_keysym_t sym = letter_sym(letter);
		if (sym != 0 && !key_find(agent, sym).found) {
			return false;
		}
	}
	return true;
}

static int input_text(struct tw_agent_held *held, struct wlr_seat_client *client,
		struct tw_agent_request *request) {
	struct tw_agent *agent = held->agent;
	size_t end;
	/* An X11 program looks a key up as it reads it, with the user's keymap
	 * back in force by then: it is written there whole, or pasted. */
	if (keymap_current(agent) == NULL || (held->x11 && request->at == 0 && !text_known(agent, request->text)) ||
			!text_prepare(agent, request->text, request->at, &end)) {
		agent_done(held, request, TW_AGENT_V1_STATUS_FAILED);
		return 0;
	}
	struct lent lent = {0};
	struct strokes state = {0};
	uint32_t time = (uint32_t)now_ms();
	keyboard_lend(agent, client, held->window->xdg_toplevel->base->surface, &lent);
	while (request->at < end) {
		int32_t letter = letter_next(request->text, &request->at);
		xkb_keysym_t sym = letter_sym(letter);
		if (sym != 0) {
			stroke(agent, client, time, sym, &state);
		}
	}
	if (state.letters) {
		keymap_restore(agent, client);
	}
	if (state.letters || state.mods != 0 || state.group != 0) {
		send_mods(agent, client, 0, 0);
	}
	lend_end(agent, client, &lent);
	if (request->text[request->at] != '\0') {
		/* The user's keys, if any have come, before the next piece. */
		wl_client_flush(held->client);
		request->since = now_ms();
		return 1;
	}
	agent_done(held, request, TW_AGENT_V1_STATUS_OK);
	return 0;
}

static uint32_t input_key(struct tw_agent_held *held, struct wlr_seat_client *client,
		const struct tw_agent_request *request) {
	static const struct {
		uint32_t modifier, code;
	} held_down[] = {
		{TW_AGENT_WINDOW_V1_MODIFIER_CTRL, KEY_LEFTCTRL},
		{TW_AGENT_WINDOW_V1_MODIFIER_ALT, KEY_LEFTALT},
		{TW_AGENT_WINDOW_V1_MODIFIER_SHIFT, KEY_LEFTSHIFT},
		{TW_AGENT_WINDOW_V1_MODIFIER_SUPER, KEY_LEFTMETA},
	};
	struct tw_agent *agent = held->agent;
	if (keymap_current(agent) == NULL) {
		return TW_AGENT_V1_STATUS_FAILED;
	}
	struct tw_agent_key key = key_find(agent, request->sym);
	bool letters = !key.found;
	if (letters) {
		if (held->x11 || xkb_keysym_to_utf32(request->sym) == 0 || !letters_make(agent, &request->sym, 1)) {
			return TW_AGENT_V1_STATUS_FAILED;
		}
		key = (struct tw_agent_key){.code = letter_code(0)};
	}
	struct lent lent = {0};
	uint32_t time = (uint32_t)now_ms(), mods = 0;
	keyboard_lend(agent, client, held->window->xdg_toplevel->base->surface, &lent);
	/* As fingers do it: the modifiers down, the key, and back up. */
	for (size_t i = 0; i < LENGTH(held_down); i++) {
		if (request->modifiers & held_down[i].modifier) {
			mods |= mods_of(held_down[i].modifier);
			send_key(agent, client, time, held_down[i].code, true);
			send_mods(agent, client, mods, key.group);
		}
	}
	if (letters) {
		send_keymap(client, agent->letters.fd, agent->letters.size);
	}
	if (letters || (key.mods & ~mods) != 0 || (mods == 0 && key.group != 0)) {
		send_mods(agent, client, mods | key.mods, key.group);
	}
	send_key(agent, client, time, key.code, true);
	send_key(agent, client, time, key.code, false);
	if (letters) {
		keymap_restore(agent, client);
	}
	for (size_t i = LENGTH(held_down); i-- > 0;) {
		if (request->modifiers & held_down[i].modifier) {
			send_key(agent, client, time, held_down[i].code, false);
		}
	}
	if (letters || (mods | key.mods | key.group) != 0) {
		send_mods(agent, client, 0, 0);
	}
	lend_end(agent, client, &lent);
	return TW_AGENT_V1_STATUS_OK;
}

/* --- A request ------------------------------------------------------------------------ */

int agent_input(struct tw_agent_held *held, struct tw_agent_request *request) {
	struct tw_agent *agent = held->agent;
	agent->input_scope = request->scope;
	agent->input_window = held->window->id;
	struct wlr_seat_client *client = wlr_seat_client_for_wl_client(agent_seat(agent), held->client);
	bool keys = request->kind == TW_AGENT_KEY || request->kind == TW_AGENT_TEXT || request->kind == TW_AGENT_STILL;
	if (client == NULL || wl_list_empty(keys ? &client->keyboards : &client->pointers)) {
		agent_done(held, request, TW_AGENT_V1_STATUS_FAILED);
		return 0;
	}
	if (request->kind == TW_AGENT_DRAG && request->steps > 0) {
		return input_drag(held, client, request); /* it has begun */
	}
	int wait = user_busy(held, request);
	if (wait == 0 && !program_reads(held)) {
		wait = LOOK_MS;
	}
	if (wait == 0 && request->kind != TW_AGENT_STILL) {
		wait = agent_clip_ready(held, request);
	}
	if (wait < 0) {
		agent_done(held, request, TW_AGENT_V1_STATUS_FAILED);
		return 0;
	}
	if (wait > 0) {
		if (now_ms() - request->since < BUSY_MS) {
			return wait < LOOK_MS ? wait : LOOK_MS;
		}
		agent_done(held, request, TW_AGENT_V1_STATUS_BUSY);
		return 0;
	}
	if (request->kind == TW_AGENT_STILL) {
		if (request->guard) {
			held->came = false;
		}
		agent_done(held, request, TW_AGENT_V1_STATUS_OK);
		return 0;
	}
	agent_look_anew(held);
	/* Any of it may paste: a button does, and in some programs a letter. */
	if (request->kind != TW_AGENT_SCROLL && (request->kind != TW_AGENT_CLICK || request->count > 0)) {
		agent_clip_lend(agent, client);
	}
	struct tw_agent_menu *menu;
	switch (request->kind) {
	case TW_AGENT_CLICK:
		agent_done(held, request, input_click(held, client, request));
		return 0;
	case TW_AGENT_SCROLL:
		agent_done(held, request, input_scroll(held, client, request));
		return 0;
	case TW_AGENT_DRAG:
		return input_drag(held, client, request);
	case TW_AGENT_TEXT:
		return input_text(held, client, request);
	case TW_AGENT_KEY:
		if (request->sym == XKB_KEY_Escape && request->modifiers == 0) {
			wl_list_for_each(menu, &agent->menus, link) {
				if (menu->held == held) {
					xdg_popup_send_popup_done(menu->popup->resource);
					agent_done(held, request, TW_AGENT_V1_STATUS_OK);
					return 0;
				}
			}
		}
		agent_done(held, request, input_key(held, client, request));
		return 0;
	default:
		return 0;
	}
}

void agent_input_finish(struct tw_agent *agent) {
	keymap_drop(&agent->letters);
	xkb_keymap_unref(agent->keymap);
	agent->keymap = NULL;
}

#include <linux/input-event-codes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/backend.h>
#include <wlr/backend/session.h>
#include <wlr/config.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard_shortcuts_inhibit_v1.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_pointer_gestures_v1.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_switch.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>

/* Always built: meson.build asks wlroots for its libinput backend. */
#include <libinput.h>
#include <wlr/backend/libinput.h>

#include "tw.h"
#include "config.h"

#define BINDING_MODS (WLR_MODIFIER_SHIFT | WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO)

struct tw_keyboard {
	struct wl_list link; /* tw_server.keyboards */
	struct tw_server *server;
	struct wlr_keyboard *wlr_keyboard;
	bool is_virtual; /* a program's: see new_keyboard() */
	/* Keycodes whose press ran a binding; their release is swallowed too,
	 * so clients never see half of a key press. 0 marks a free slot. */
	uint32_t consumed[8];
	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
};

/* A pointer lock or confinement a client has asked for. */
struct tw_constraint {
	struct tw_server *server;
	struct wlr_pointer_constraint_v1 *constraint;
	struct wl_listener set_region;
	struct wl_listener destroy;
};

/* A laptop lid. */
struct tw_switch {
	struct tw_server *server;
	/* Set while a lid that came back is not known to be closed (new_switch()). */
	struct wl_event_source *open_check;
	struct wl_listener toggle;
	struct wl_listener destroy;
};

/* --- The pointer's picture ---------------------------------------------------- */

/*
 * What the pointer looks like is kept here as well as in the wlr_cursor, so
 * that it comes back as it was after being hidden. Hidden is the same as a
 * client asking for no picture: nothing is drawn or updated, and the program
 * under it is not told. The mouse, a button or the wheel shows it again; a key
 * hides it (hide_cursor_when_typing), and so does a while without the pointer
 * moving (hide_cursor_after_seconds).
 *
 * The timer for that while is not re-armed per event: events record when the
 * pointer last did anything, and the timer, when it fires, hides the pointer
 * or sleeps again for what is left. It is armed once as the pointer is shown
 * and stops once it is hidden, so a hidden pointer costs nothing.
 */
static void cursor_apply(struct tw_server *server) {
	if (server->cursor_hidden) {
		wlr_cursor_unset_image(server->cursor);
	} else if (server->cursor_surface != NULL) {
		wlr_cursor_set_surface(server->cursor, server->cursor_surface,
			server->cursor_hotspot_x, server->cursor_hotspot_y);
	} else if (server->cursor_name != NULL) {
		wlr_cursor_set_xcursor(server->cursor, server->cursor_manager, server->cursor_name);
	} else {
		wlr_cursor_unset_image(server->cursor);
	}
}

static void cursor_surface_forget(struct tw_server *server) {
	if (server->cursor_surface != NULL) {
		wl_list_remove(&server->cursor_surface_destroy.link);
		wl_list_init(&server->cursor_surface_destroy.link);
		server->cursor_surface = NULL;
	}
}

static void handle_cursor_surface_destroy(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, cursor_surface_destroy);
	/* wlroots has dropped the picture with the surface. */
	cursor_surface_forget(server);
}

void cursor_set_name(struct tw_server *server, const char *name) {
	if (server->cursor_name == NULL || strcmp(server->cursor_name, name) != 0) {
		wlr_log(WLR_DEBUG, "cursor %s", name);
	}
	cursor_surface_forget(server);
	server->cursor_name = name;
	cursor_apply(server);
}

/* A client's picture; NULL is a client asking for none. */
static void cursor_set_surface(struct tw_server *server, struct wlr_surface *surface,
		int hotspot_x, int hotspot_y) {
	if (surface != server->cursor_surface) {
		cursor_surface_forget(server);
		if (surface != NULL) {
			server->cursor_surface = surface;
			wl_signal_add(&surface->events.destroy, &server->cursor_surface_destroy);
		}
	}
	server->cursor_name = NULL;
	server->cursor_hotspot_x = hotspot_x;
	server->cursor_hotspot_y = hotspot_y;
	cursor_apply(server);
}

static void cursor_hide(struct tw_server *server) {
	if (!server->cursor_hidden) {
		server->cursor_hidden = true;
		cursor_apply(server);
		wlr_log(WLR_DEBUG, "pointer hidden");
	}
}

static int handle_cursor_timer(void *data) {
	struct tw_server *server = data;
	server->cursor_timer_armed = false;
	if (server->cursor_hidden || server->hide_cursor_ms <= 0) {
		return 0;
	}
	if (server->buttons_down > 0) {
		return 0; /* held: the release is a pointer event, and arms it again */
	}
	int64_t left = server->pointer_ms + server->hide_cursor_ms - now_ms();
	if (left > 0) {
		server->cursor_timer_armed = true;
		wl_event_source_timer_update(server->cursor_timer, (int)left);
	} else {
		cursor_hide(server);
	}
	return 0;
}

/* The pointer did something: it is shown, and stays so for another while. */
static void cursor_activity(struct tw_server *server) {
	server->pointer_ms = now_ms();
	if (server->cursor_hidden) {
		server->cursor_hidden = false;
		cursor_apply(server);
		wlr_log(WLR_DEBUG, "pointer shown");
	}
	if (server->hide_cursor_ms > 0 && !server->cursor_timer_armed) {
		server->cursor_timer_armed = true;
		wl_event_source_timer_update(server->cursor_timer, server->hide_cursor_ms);
	}
}

/* A key was pressed: out of the way of what is typed, unless the mouse is
 * busy (a button held, a window carried). */
static void cursor_typing(struct tw_server *server) {
	if (hide_cursor_when_typing && !server->moving && server->buttons_down == 0) {
		cursor_hide(server);
	}
}

/* --- Keyboard --------------------------------------------------------------- */

/*
 * A program that asks for the keyboard for itself (keyboard-shortcuts-inhibit:
 * a virtual machine, a remote desktop) gets every key while its window has
 * the keyboard: no binding runs, but the one on action_shortcuts_override,
 * which is the way out of a program that holds on to them. That key turns the
 * holding off for that program's inhibitor, and on again. Nothing is held
 * for a program that has not asked, and nothing is polled: this is worked out
 * as the keyboard focus changes (focus_update()) and as an inhibitor appears
 * or goes.
 */
struct tw_shortcuts { /* one inhibitor, which is its `data` */
	struct tw_server *server;
	struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor;
	struct wl_listener destroy;
	bool overridden; /* the way out was used on it */
};

void shortcuts_inhibit_update(struct tw_server *server) {
	struct wlr_surface *focus = server->seat->keyboard_state.focused_surface;
	bool inhibited = false;
	struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor;
	wl_list_for_each(inhibitor, &server->shortcuts_inhibit_manager->inhibitors, link) {
		const struct tw_shortcuts *asked = inhibitor->data;
		bool hold = focus != NULL && inhibitor->surface == focus && asked != NULL &&
			!asked->overridden;
		if (hold && !inhibitor->active) {
			wlr_keyboard_shortcuts_inhibitor_v1_activate(inhibitor);
		} else if (!hold && inhibitor->active) {
			wlr_keyboard_shortcuts_inhibitor_v1_deactivate(inhibitor);
		}
		inhibited = inhibited || hold;
	}
	if (inhibited != server->shortcuts_inhibited) {
		wlr_log(WLR_DEBUG, "shortcuts %s", inhibited ? "inhibited" : "restored");
	}
	server->shortcuts_inhibited = inhibited;
}

void action_shortcuts_override(struct tw_server *server, const union tw_arg *arg) {
	struct wlr_surface *focus = server->seat->keyboard_state.focused_surface;
	struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor;
	wl_list_for_each(inhibitor, &server->shortcuts_inhibit_manager->inhibitors, link) {
		struct tw_shortcuts *asked = inhibitor->data;
		if (focus != NULL && inhibitor->surface == focus && asked != NULL) {
			asked->overridden = !asked->overridden;
		}
	}
	shortcuts_inhibit_update(server);
}

static void handle_shortcuts_gone(struct wl_listener *listener, void *data) {
	struct tw_shortcuts *asked = wl_container_of(listener, asked, destroy);
	struct tw_server *server = asked->server;
	/* Still in the manager's list, on its way out: it holds nothing, and is
	 * told nothing more. */
	asked->inhibitor->data = NULL;
	asked->inhibitor->active = false;
	wl_list_remove(&asked->destroy.link);
	free(asked);
	shortcuts_inhibit_update(server);
}

static void handle_new_shortcuts_inhibitor(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_shortcuts_inhibitor);
	struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor = data;
	/* One that cannot be followed is not granted: its going would not be
	 * noticed, and the bindings would stay off. */
	struct tw_shortcuts *asked = calloc(1, sizeof(*asked));
	if (asked == NULL) {
		return;
	}
	asked->server = server;
	asked->inhibitor = inhibitor;
	asked->destroy.notify = handle_shortcuts_gone;
	wl_signal_add(&inhibitor->events.destroy, &asked->destroy);
	inhibitor->data = asked;
	shortcuts_inhibit_update(server);
}

/*
 * Runs a binding, of a key or of the mouse. One that moves the focus, or
 * moves or resizes the focused window, takes the cursor to the middle of where that window comes to rest,
 * or of the output when it has none, unless the cursor is in it already.
 * Otherwise the next touch of the mouse would hand the focus to whatever the
 * cursor was left over (focus_follow()). A binding that changes neither (a
 * program started, a window asked to close) leaves the cursor alone.
 */
static void binding_run(struct tw_server *server, tw_action action, const union tw_arg *arg) {
	/* A key lets go of a window being carried: bindings act on the layout,
	 * and a drag must not be left holding a column they may change. */
	if (server->overview_dragging) {
		overview_drag_cancel(server);
	}
	struct tw_window *before_window = NULL, *window = NULL;
	struct wlr_box before = {0}, box;
	bool had = strip_focus_box(server, &before_window, &before);
	bool was_overview = server->overview_open;
	action(server, arg);
	/* Opening or closing the overview changes where the same window is
	 * drawn; that is no reason to move the pointer. */
	if (was_overview != server->overview_open) {
		return;
	}
	struct wlr_seat *seat = server->seat;
	/* Not while the mouse is busy: a button held, a window carried, a
	 * pointer lock that a key left in place (a column narrowed under a
	 * game). */
	if (!cursor_follows_focus || server->locked || server->moving ||
			server->active_constraint != NULL || seat->pointer_state.button_count > 0 ||
			!strip_focus_box(server, &window, &box) ||
			(had && window == before_window && wlr_box_equal(&before, &box)) ||
			wlr_box_contains_point(&box, server->cursor->x, server->cursor->y)) {
		return;
	}
	wlr_cursor_warp(server->cursor, NULL, box.x + box.width / 2.0, box.y + box.height / 2.0);
	pointer_refocus(server);
}

/*
 * Whether a binding's modifiers are the ones held, TW_MOD standing for what
 * Mod is. Mod+Alt+L when Mod is Alt would be Alt+L, which is Mod+L's: such a
 * binding does not exist while nested.
 */
static bool binding_mods_match(struct tw_server *server, uint32_t binding_mods, uint32_t held) {
	uint32_t want = binding_mods & ~TW_MOD;
	if (binding_mods & TW_MOD) {
		if (want & server->mod) {
			return false;
		}
		want |= server->mod;
	}
	return want == held;
}

/*
 * Keys the overview adds while it has the keyboard, after every configured
 * binding has had its turn: Return closes it where the focus now is, Escape
 * back where it was opened from, and the arrows go as the picture does. Only
 * unmodified keys, as in niri.
 */
static const struct tw_binding overview_bindings[] = {
	{0, XKB_KEY_Escape, action_overview_cancel,            {0}},
	{0, XKB_KEY_Return, action_overview,                   {0}},
	{0, XKB_KEY_Left,   action_focus,                      {.i = -1}},
	{0, XKB_KEY_Right,  action_focus,                      {.i = +1}},
	{0, XKB_KEY_Up,     action_focus_window_or_workspace,  {.i = -1}},
	{0, XKB_KEY_Down,   action_focus_window_or_workspace,  {.i = +1}},
};

/* Whether the action opens or closes the overview: its key does not repeat. */
static bool toggles_overview(tw_action action) {
	return action == action_overview || action == action_overview_cancel;
}

static bool run_bindings(struct tw_keyboard *keyboard, xkb_keycode_t keycode, bool repeat) {
	struct tw_server *server = keyboard->server;
	struct wlr_keyboard *wlr_keyboard = keyboard->wlr_keyboard;
	const xkb_keysym_t *syms;

	/* No keymap: it could not be compiled (new_keyboard() said so). */
	if (wlr_keyboard->xkb_state == NULL) {
		return false;
	}

	/* Ctrl+Alt+Fn arrives as XF86Switch_VT_n: the way out of a stuck session. */
	int nsyms = xkb_state_key_get_syms(wlr_keyboard->xkb_state, keycode, &syms);
	for (int i = 0; i < nsyms; i++) {
		if (syms[i] >= XKB_KEY_XF86Switch_VT_1 && syms[i] <= XKB_KEY_XF86Switch_VT_12) {
			if (server->session != NULL) {
				wlr_session_change_vt(server->session, syms[i] - XKB_KEY_XF86Switch_VT_1 + 1);
			}
			return true;
		}
	}

	/* A locked session runs no bindings: every key goes to the lock screen. */
	if (server->locked) {
		return false;
	}

	/* Match bindings on the unshifted keysym, so that Shift combinations do
	 * not depend on what Shift produces in the active layout. */
	uint32_t mods = wlr_keyboard_get_modifiers(wlr_keyboard) & BINDING_MODS;
	xkb_layout_index_t layout = xkb_state_key_get_layout(wlr_keyboard->xkb_state, keycode);
	nsyms = xkb_keymap_key_get_syms_by_level(wlr_keyboard->keymap, keycode, layout, 0, &syms);
	for (int i = 0; i < nsyms; i++) {
		for (size_t j = 0; j < LENGTH(bindings); j++) {
			const struct tw_binding *binding = &bindings[j];
			if (server->shortcuts_inhibited && binding->action != action_shortcuts_override &&
					(binding->action != action_agent_stop || server->agent == NULL)) {
				continue;
			}
			if (binding->sym == syms[i] && binding_mods_match(server, binding->mods, mods)) {
				if (repeat && toggles_overview(binding->action)) {
					return true;
				}
				if (toggles_overview(binding->action)) {
					server->no_repeat_key = keycode;
				}
				binding_run(server, binding->action, &binding->arg);
				return true;
			}
		}
	}
	/* The overview has the keyboard and no layer surface has taken it. */
	if (server->overview_open && server->keyboard_layer == NULL) {
		for (int i = 0; i < nsyms; i++) {
			for (size_t j = 0; j < LENGTH(overview_bindings); j++) {
				const struct tw_binding *binding = &overview_bindings[j];
				if (binding->sym == syms[i] &&
						binding_mods_match(server, binding->mods, mods)) {
					if (repeat && toggles_overview(binding->action)) {
						return true;
					}
					if (toggles_overview(binding->action)) {
						server->no_repeat_key = keycode;
					}
					binding_run(server, binding->action, &binding->arg);
					return true;
				}
			}
		}
	}
	return false;
}

/* Kept one higher than they are: 0 marks a free place, and is a key's code
 * too, if one only a program's keyboard has. */
static void consumed_add(struct tw_keyboard *keyboard, uint32_t keycode) {
	for (size_t i = 0; i < LENGTH(keyboard->consumed); i++) {
		if (keyboard->consumed[i] == 0) {
			keyboard->consumed[i] = keycode + 1;
			return;
		}
	}
}

static bool consumed_remove(struct tw_keyboard *keyboard, uint32_t keycode) {
	for (size_t i = 0; i < LENGTH(keyboard->consumed); i++) {
		if (keyboard->consumed[i] == keycode + 1) {
			keyboard->consumed[i] = 0;
			return true;
		}
	}
	return false;
}

static bool consumed_contains(struct tw_keyboard *keyboard, uint32_t keycode) {
	for (size_t i = 0; i < LENGTH(keyboard->consumed); i++) {
		if (keyboard->consumed[i] == keycode + 1) {
			return true;
		}
	}
	return false;
}

static void handle_key(struct wl_listener *listener, void *data) {
	struct tw_keyboard *keyboard = wl_container_of(listener, keyboard, key);
	struct wlr_keyboard_key_event *event = data;
	struct wlr_seat *seat = keyboard->server->seat;

	bool handled;
	if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		/* Only presses count as activity. Otherwise letting go of the keys
		 * that blanked the screen would wake it again at once. */
		idle_activity(keyboard->server);
		cursor_typing(keyboard->server);
		/* A locked session whose lock screen died gets a new one. */
		lock_key_pressed(keyboard->server);
		/* A repeat is a press whose key is already down and was taken. */
		bool repeat = consumed_contains(keyboard, event->keycode);
		if (keyboard->server->no_repeat_key == event->keycode + 8) {
			/* A toggle's repeats do nothing and reach no client, even
			 * once the overview has closed and the window has the
			 * keyboard back. */
			handled = true;
		} else {
			/* libinput keycode -> xkbcommon keycode */
			handled = run_bindings(keyboard, event->keycode + 8, repeat) ||
				(!keyboard->server->locked && agent_user_key(keyboard->server,
					keyboard->wlr_keyboard, event->keycode));
		}
		/* One entry per physical press, not one per repeat: its release
		 * removes it, and a held binding must not fill the slots. */
		if (handled && !repeat) {
			consumed_add(keyboard, event->keycode);
		}
	} else {
		if (keyboard->server->no_repeat_key == event->keycode + 8) {
			keyboard->server->no_repeat_key = 0;
		}
		handled = consumed_remove(keyboard, event->keycode);
	}

	if (!handled) {
		wlr_seat_set_keyboard(seat, keyboard->wlr_keyboard);
		wlr_seat_keyboard_notify_key(seat, event->time_msec, event->keycode, event->state);
	}
}

static void handle_modifiers(struct wl_listener *listener, void *data) {
	struct tw_keyboard *keyboard = wl_container_of(listener, keyboard, modifiers);
	struct wlr_seat *seat = keyboard->server->seat;
	/* A seat exposes one keyboard; make it the one that was just used. */
	wlr_seat_set_keyboard(seat, keyboard->wlr_keyboard);
	wlr_seat_keyboard_notify_modifiers(seat, &keyboard->wlr_keyboard->modifiers);
}

static void keyboard_forget(struct tw_keyboard *keyboard) {
	wl_list_remove(&keyboard->link);
	wl_list_remove(&keyboard->modifiers.link);
	wl_list_remove(&keyboard->key.link);
	wl_list_remove(&keyboard->destroy.link);
	free(keyboard);
}

/* The keyboard for the seat when the one it had is gone: another that is
 * there, a real one before a program's, else the one that stands in. */
static struct wlr_keyboard *keyboard_left(struct tw_server *server) {
	struct wlr_keyboard *left = &server->no_keyboard;
	struct tw_keyboard *keyboard;
	wl_list_for_each(keyboard, &server->keyboards, link) {
		if (!keyboard->is_virtual) {
			return keyboard->wlr_keyboard;
		}
		/* A program's has no keymap until the program sends one. */
		if (left == &server->no_keyboard && keyboard->wlr_keyboard->keymap != NULL) {
			left = keyboard->wlr_keyboard;
		}
	}
	return left;
}

static void handle_keyboard_destroy(struct wl_listener *listener, void *data) {
	struct tw_keyboard *keyboard = wl_container_of(listener, keyboard, destroy);
	struct tw_server *server = keyboard->server;
	bool used = wlr_seat_get_keyboard(server->seat) == keyboard->wlr_keyboard;
	keyboard_forget(keyboard);
	if (used) {
		/* This also tells the window with the keyboard which modifiers are
		 * held now. One that went with a modifier down (a program typing for
		 * the user that died halfway) sends no key to say otherwise. */
		wlr_seat_set_keyboard(server->seat, keyboard_left(server));
	}
}

/*
 * The keymap of every real keyboard, from the XKB_DEFAULT_* variables. If
 * they name a layout xkeyboard-config does not have (an update renamed a
 * variant, or they came from another machine), xkbcommon's built-in default
 * (US) instead: without a keymap nobody can type, not even a password into
 * the lock screen, and there is no Ctrl+Alt+F<n> to another console.
 */
static struct xkb_keymap *keymap_compile(void) {
	static const enum xkb_context_flags tries[] = {
		XKB_CONTEXT_NO_FLAGS, XKB_CONTEXT_NO_ENVIRONMENT_NAMES,
	};
	for (size_t i = 0; i < LENGTH(tries); i++) {
		struct xkb_context *context = xkb_context_new(tries[i]);
		if (context == NULL) {
			continue;
		}
		struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, NULL,
			XKB_KEYMAP_COMPILE_NO_FLAGS);
		xkb_context_unref(context);
		if (keymap != NULL) {
			if (i > 0) {
				wlr_log(WLR_ERROR, "the keymap XKB_DEFAULT_* names does not "
					"compile; using xkbcommon's default layout instead");
			}
			return keymap;
		}
	}
	wlr_log(WLR_ERROR, "failed to compile any keymap: no key bindings, "
		"and no Ctrl+Alt+F<n> to another console");
	return NULL;
}

/* All keyboards share one keymap. The seat sends the keymap to every client
 * whenever the keyboard in use has a different one, and a laptop has several
 * keyboards: the hotkeys and the power button are keyboards too. */
static void keyboard_setup(struct tw_server *server, struct wlr_keyboard *wlr_keyboard) {
	if (server->keymap != NULL) {
		wlr_keyboard_set_keymap(wlr_keyboard, server->keymap);
	}
	wlr_keyboard_set_repeat_info(wlr_keyboard, repeat_rate, repeat_delay);
}

static bool is_modifier(struct xkb_keymap *keymap, uint32_t keycode) {
	const xkb_keysym_t *syms;
	return keymap != NULL &&
		xkb_keymap_key_get_syms_by_level(keymap, keycode + 8, 0, 0, &syms) == 1 &&
		((syms[0] >= XKB_KEY_Shift_L && syms[0] <= XKB_KEY_Hyper_R) ||
		(syms[0] >= XKB_KEY_ISO_Lock && syms[0] <= XKB_KEY_ISO_Level5_Lock));
}

size_t keyboard_held(struct tw_server *server, uint32_t keys[], size_t most, bool *typing) {
	struct wlr_keyboard *wlr_keyboard = wlr_seat_get_keyboard(server->seat);
	struct wl_listener *listener = wl_signal_get(&wlr_keyboard->events.key, handle_key);
	size_t count = 0;
	if (listener == NULL) { /* server->no_keyboard */
		return 0;
	}
	struct tw_keyboard *keyboard = wl_container_of(listener, keyboard, key);
	for (size_t i = 0; i < wlr_keyboard->num_keycodes; i++) {
		uint32_t keycode = wlr_keyboard->keycodes[i];
		if (consumed_contains(keyboard, keycode)) {
			continue;
		}
		if (count < most) {
			keys[count++] = keycode;
		}
		if (typing != NULL && !is_modifier(wlr_keyboard->keymap, keycode)) {
			*typing = true;
		}
	}
	return count;
}

/*
 * `is_virtual` keyboards come from the virtual-keyboard protocol (wtype, the
 * tests): their client supplies the keymap, so ours must not replace it.
 */
static void new_keyboard(struct tw_server *server, struct wlr_keyboard *wlr_keyboard,
		bool is_virtual) {
	struct tw_keyboard *keyboard = calloc(1, sizeof(*keyboard));
	if (keyboard == NULL) {
		wlr_log(WLR_ERROR, "out of memory, ignoring keyboard %s", wlr_keyboard->base.name);
		return;
	}
	keyboard->server = server;
	keyboard->wlr_keyboard = wlr_keyboard;
	keyboard->is_virtual = is_virtual;
	wl_list_insert(&server->keyboards, &keyboard->link);

	keyboard->modifiers.notify = handle_modifiers;
	wl_signal_add(&wlr_keyboard->events.modifiers, &keyboard->modifiers);
	keyboard->key.notify = handle_key;
	wl_signal_add(&wlr_keyboard->events.key, &keyboard->key);
	keyboard->destroy.notify = handle_keyboard_destroy;
	wl_signal_add(&wlr_keyboard->base.events.destroy, &keyboard->destroy);

	/* After the listeners: the seat has one for the same end, which leaves it
	 * without a keyboard, and handle_keyboard_destroy() must come first. */
	if (!is_virtual) {
		keyboard_setup(server, wlr_keyboard);
		wlr_seat_set_keyboard(server->seat, wlr_keyboard);
	}
}

static void handle_new_virtual_keyboard(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_virtual_keyboard);
	struct wlr_virtual_keyboard_v1 *virtual_keyboard = data;
	new_keyboard(server, &virtual_keyboard->keyboard, true);
}

static void handle_new_virtual_pointer(struct wl_listener *listener, void *data) {
	/* Remote-control tools and the tests move the same cursor a mouse does. */
	struct tw_server *server = wl_container_of(listener, server, new_virtual_pointer);
	struct wlr_virtual_pointer_v1_new_pointer_event *event = data;
	wlr_cursor_attach_input_device(server->cursor, &event->new_pointer->pointer.base);
}

/* --- Pointer ---------------------------------------------------------------- */

static void new_pointer(struct tw_server *server, struct wlr_input_device *device) {
	if (wlr_input_device_is_libinput(device)) {
		struct libinput_device *libinput = wlr_libinput_get_device_handle(device);
		/* Only touchpads can tap. */
		if (libinput_device_config_tap_get_finger_count(libinput) > 0) {
			libinput_device_config_tap_set_enabled(libinput, touchpad_tap ?
				LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
			if (libinput_device_config_scroll_has_natural_scroll(libinput)) {
				libinput_device_config_scroll_set_natural_scroll_enabled(libinput,
					touchpad_natural_scroll);
			}
			if (libinput_device_config_dwt_is_available(libinput)) {
				libinput_device_config_dwt_set_enabled(libinput,
					touchpad_disable_while_typing ?
					LIBINPUT_CONFIG_DWT_ENABLED : LIBINPUT_CONFIG_DWT_DISABLED);
			}
		} else if (libinput_device_config_accel_is_available(libinput)) {
			if (mouse_flat && (libinput_device_config_accel_get_profiles(libinput) &
					LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT) != 0) {
				libinput_device_config_accel_set_profile(libinput,
					LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT);
			}
			libinput_device_config_accel_set_speed(libinput, mouse_speed);
		}
	}
	wlr_cursor_attach_input_device(server->cursor, device);
}

/* --- Lid switch ------------------------------------------------------------- */

static void lid_moved(struct tw_server *server, bool closed) {
	/* What happens to the laptop's own screen, and whether the session
	 * locks, depends on what else is plugged in: output.c decides. */
	outputs_lid(server, closed);
	if (!closed) {
		/* Opened: turn the screens back on if they were off, and put back
		 * what is kept for the laptop's own, which could not be while it
		 * was out of use. */
		idle_activity(server);
		outputs_restore(server);
	}
}

static void switch_open_check_cancel(struct tw_switch *lid) {
	if (lid->open_check != NULL) {
		wl_event_source_remove(lid->open_check);
		lid->open_check = NULL;
	}
}

static void handle_switch_toggle(struct wl_listener *listener, void *data) {
	struct tw_switch *lid = wl_container_of(listener, lid, toggle);
	struct wlr_switch_toggle_event *event = data;
	if (event->switch_type != WLR_SWITCH_TYPE_LID) {
		return;
	}
	switch_open_check_cancel(lid);
	lid_moved(lid->server, event->switch_state == WLR_SWITCH_STATE_ON);
}

/* The lid came back and said nothing in the same dispatch: it is open. */
static void switch_open_check(void *data) {
	struct tw_switch *lid = data;
	lid->open_check = NULL;
	if (lid->server->lid.closed) {
		lid_moved(lid->server, false);
	}
}

static void handle_switch_destroy(struct wl_listener *listener, void *data) {
	struct tw_switch *lid = wl_container_of(listener, lid, destroy);
	switch_open_check_cancel(lid);
	wl_list_remove(&lid->toggle.link);
	wl_list_remove(&lid->destroy.link);
	free(lid);
}

/*
 * A lid switch is also added again after every VT switch: libinput removes
 * all devices while the session is away and adds them back on return. On
 * adding a lid it reports only a closed one, so a lid opened while away is
 * never reported. If tw last saw it closed, it is taken to be open unless
 * libinput says otherwise in the same dispatch, before the idle callback
 * runs. A lid still closed says so then, and nothing flickers.
 */
static void new_switch(struct tw_server *server, struct wlr_input_device *device) {
	struct tw_switch *lid = calloc(1, sizeof(*lid));
	if (lid == NULL) {
		return;
	}
	struct wlr_switch *wlr_switch = wlr_switch_from_input_device(device);
	lid->server = server;
	lid->toggle.notify = handle_switch_toggle;
	wl_signal_add(&wlr_switch->events.toggle, &lid->toggle);
	lid->destroy.notify = handle_switch_destroy;
	wl_signal_add(&wlr_switch->base.events.destroy, &lid->destroy);
	if (server->lid.closed && wlr_input_device_is_libinput(device) &&
			libinput_device_switch_has_switch(wlr_libinput_get_device_handle(device),
				LIBINPUT_SWITCH_LID) > 0) {
		lid->open_check = wl_event_loop_add_idle(server->loop,
			switch_open_check, lid);
	}
}

static void handle_new_input(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_input);
	struct wlr_input_device *device = data;

	switch (device->type) {
	case WLR_INPUT_DEVICE_KEYBOARD:
		new_keyboard(server, wlr_keyboard_from_input_device(device), false);
		break;
	case WLR_INPUT_DEVICE_POINTER:
		new_pointer(server, device);
		break;
	case WLR_INPUT_DEVICE_SWITCH:
		new_switch(server, device);
		break;
	default:
		break;
	}
}

/*
 * In the overview only top and overlay layer surfaces keep the pointer, as in
 * niri: a launcher or a notification can still be clicked, while a window's
 * card is the overview's to hit-test. NULL means the overview has it.
 */
static struct wlr_surface *overview_layer_focus(struct wlr_surface *surface) {
	if (surface == NULL) {
		return NULL;
	}
	struct wlr_surface *root = wlr_surface_get_root_surface(surface);
	struct wlr_layer_surface_v1 *layer =
		wlr_layer_surface_v1_try_from_wlr_surface(root);
	if (layer == NULL || layer->current.layer < ZWLR_LAYER_SHELL_V1_LAYER_TOP) {
		return NULL;
	}
	return surface;
}

/* Gives the pointer to `surface`, at sx,sy in it, or to nothing. */
static void pointer_enter(struct tw_server *server, uint32_t time_msec,
		struct wlr_surface *surface, double sx, double sy) {
	/* While a window is moved with the mouse the pointer is over nothing,
	 * and keeps the grabbing hand (move_begin()); so while the agent has asked
	 * the user to point at something. A lock takes it back. */
	if ((server->moving || agent_picking(server)) && !server->locked) {
		return;
	}
	struct wlr_seat *seat = server->seat;
	agent_pointer_yield(server, surface);
	if (seat->drag != NULL) {
		wlr_scene_node_set_position(&server->drag_icon_tree->node,
			(int)server->cursor->x, (int)server->cursor->y);
	}
	/* A button held while a menu has the pointer: pressed on the window,
	 * to be let go on the menu. Asked to enter, the grab is, but past
	 * wlroots' wrapper, which forgets the buttons as the pointer changes
	 * surface: the menu would never hear the release. */
	struct wlr_seat_pointer_grab *grab = seat->pointer_state.grab;
	bool held = seat->drag == NULL && grab != seat->pointer_state.default_grab &&
		seat->pointer_state.button_count > 0;
	if (surface == NULL) {
		cursor_set_name(server, server->overview_dragging ? "grabbing" : "default");
		/* Through the grab, like the enter below: a drag over nothing
		 * must leave the window it was over, or it would drop there. */
		if (held) {
			grab->interface->clear_focus(grab);
		} else {
			wlr_seat_pointer_notify_clear_focus(seat);
		}
		return;
	}
	/* wlroots drops duplicate enter/motion events for us. During a drag
	 * these go to the drag, which tells the window under it. */
	if (held) {
		grab->interface->enter(grab, surface, sx, sy);
	} else {
		wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
	}
	wlr_seat_pointer_notify_motion(seat, time_msec, sx, sy);
	/* Moving within a surface can take the pointer into the region of
	 * a constraint, or out of it once the client shrinks the region. */
	pointer_constraint_update(server);
}

/*
 * A held button keeps the pointer on the surface the press went to, wherever
 * the pointer goes, as long as that surface is drawn: wlroots forgets the
 * buttons of a surface the pointer leaves, so the release would reach nobody,
 * and a selection or a scrollbar dragged past the window's edge would stay
 * stuck to the pointer. A grab has its own rules (a drag, or an open menu,
 * which a press-drag-release must reach), and a lock takes the pointer away.
 */
static void pointer_hold(struct tw_server *server, struct wlr_surface **surface,
		double *sx, double *sy) {
	struct wlr_seat *seat = server->seat;
	struct wlr_surface *held = seat->pointer_state.focused_surface;
	if (held == NULL || *surface == held || seat->pointer_state.button_count == 0 ||
			seat->pointer_state.grab != seat->pointer_state.default_grab ||
			server->locked) {
		return;
	}
	int x, y;
	if (surface_origin(server, held, &x, &y)) {
		*surface = held;
		*sx = server->cursor->x - x;
		*sy = server->cursor->y - y;
	}
}

/*
 * Focus follows the mouse: the pointer moved from (from_x, from_y) onto
 * another window gives it the focus, and onto another output, over no
 * window, gives that output the focus. Only moving onto it counts: the
 * window a glide brings under a resting pointer, or the one under it when a
 * key, a new window or a request took the focus elsewhere, gets the focus
 * only once the pointer leaves it and comes back. Not while a button is held
 * (a selection dragged over a neighbour), a window is carried, or a menu or
 * a drag holds the pointer: focusing would close the menu.
 */
static void focus_follow(struct tw_server *server, struct tw_window *under,
		double from_x, double from_y) {
	struct wlr_seat *seat = server->seat;
	struct tw_window *hovered = server->hovered;
	server->hovered = under;
	if (server->overview_open) {
		/* Cards have no hover focus; the output under the pointer is
		 * focused by pointer_update(). */
		return;
	}
	if (!focus_follows_mouse || server->locked || server->moving || agent_picking(server) ||
			seat->pointer_state.button_count > 0 ||
			seat->pointer_state.grab != seat->pointer_state.default_grab) {
		return;
	}
	if (under != NULL) {
		if (under != hovered && under != server->focused) {
			window_focus(server, under);
			strip_arrange(server);
		}
		return;
	}
	struct tw_output *output = output_at(server, server->cursor->x, server->cursor->y);
	if (output != NULL && output != output_at(server, from_x, from_y) &&
			output != output_focused(server)) {
		strip_focus_output(server, output);
	}
}

/*
 * The pointer moved: it goes to whatever is under it now, and a strip held
 * with the mouse (move_begin()) follows it. But a held button keeps it where
 * the press went (pointer_hold()).
 */
static void pointer_update(struct tw_server *server, uint32_t time_msec,
		double from_x, double from_y) {
	if (server->overview_open && !server->locked) {
		if (server->overview_dragging) {
			overview_drag_update(server);
		} else if (server->overview_pressed && server->overview_press_window != NULL) {
			double dx = server->cursor->x - server->overview_press_x;
			double dy = server->cursor->y - server->overview_press_y;
			if (dx * dx + dy * dy >= overview_drag_threshold * overview_drag_threshold) {
				overview_drag_begin(server);
			}
		}
		double sx = 0, sy = 0;
		struct wlr_surface *surface = NULL;
		window_at(server, server->cursor->x, server->cursor->y, &surface, &sx, &sy);
		struct wlr_surface *focus = overview_layer_focus(surface);
		/* Only what keeps its clicks here keeps a held button: a card's
		 * surface is scaled, and has no place to be told. */
		if (overview_layer_focus(server->seat->pointer_state.focused_surface) != NULL) {
			pointer_hold(server, &focus, &sx, &sy);
		}
		pointer_enter(server, time_msec, focus, sx, sy);
		if (server->overview_dragging && focus != NULL) {
			/* Over a layer surface, which may set a cursor of its own on
			 * entering: the hand still carries a card. */
			cursor_set_name(server, "grabbing");
		}
		/* Cards do not take the focus, but moving onto another monitor
		 * does focus that monitor, as in niri. */
		struct tw_output *output = output_at(server, server->cursor->x, server->cursor->y);
		if (output != NULL && output != output_focused(server)) {
			strip_focus_output(server, output);
		}
		server->hovered = NULL;
		return;
	}
	if (server->moving_strip && !server->locked) {
		strip_swipe_update(server, server->cursor->x - from_x, time_msec);
	}
	double sx, sy;
	struct wlr_surface *surface = NULL;
	struct tw_window *under =
		window_at(server, server->cursor->x, server->cursor->y, &surface, &sx, &sy);
	pointer_hold(server, &surface, &sx, &sy);
	pointer_enter(server, time_msec, surface, sx, sy);
	focus_follow(server, under, from_x, from_y);
}

void pointer_refocus(struct tw_server *server) {
	/* Not in the middle of a click: the button's release goes to where its
	 * press went. A drag and drop is the other way round: what it is over
	 * is where it lands. So is a lock: a window behind the curtain gets
	 * nothing more, not even the release. */
	struct wlr_seat *seat = server->seat;
	if (seat->pointer_state.button_count > 0 && seat->drag == NULL && !server->locked) {
		return;
	}
	double sx = 0, sy = 0;
	struct wlr_surface *surface = NULL;
	if (server->overview_open && !server->locked) {
		if (!server->blanked) {
			window_at(server, server->cursor->x, server->cursor->y, &surface, &sx, &sy);
		}
		server->hovered = NULL;
		pointer_enter(server, (uint32_t)now_ms(),
			overview_layer_focus(surface), sx, sy);
		return;
	}
	/* With the screens off the pointer is over nothing. Otherwise a cursor
	 * a client chose would stay on the dark screen, and an animated one
	 * ("busy") wakes tw at every image. The client gets the pointer back,
	 * and sets its cursor again, as the screens come on. */
	struct tw_window *window = NULL;
	if (!server->blanked) {
		window = window_at(server, server->cursor->x, server->cursor->y, &surface, &sx, &sy);
	}
	/* Come under the pointer without its moving: not one to follow. */
	server->hovered = window;
	/* Over nothing, as before: no cursor to set. That keeps the cursor
	 * theme unloaded until the pointer first moves. (A drag keeps the
	 * seat's own pointer focus empty, so it is not "as before".) */
	struct wlr_surface *before = seat->pointer_state.focused_surface;
	if (surface == NULL && before == NULL && seat->drag == NULL) {
		return;
	}
	/* Where the pointer was on it; with no focus wlroots keeps NaN there. */
	wl_fixed_t before_sx = 0, before_sy = 0;
	if (before != NULL) {
		before_sx = wl_fixed_from_double(seat->pointer_state.sx);
		before_sy = wl_fixed_from_double(seat->pointer_state.sy);
	}
	pointer_enter(server, (uint32_t)now_ms(), surface, sx, sy);
	/* The surface moved under a resting pointer: the motion needs a frame
	 * of its own, as a real device sends one after its events
	 * (handle_cursor_frame()), and clients hold motion until the frame.
	 * wlroots frames an enter or a leave itself, and sends no motion that
	 * did not move, so only this case is left. */
	if (before != NULL && seat->pointer_state.focused_surface == before &&
			(wl_fixed_from_double(seat->pointer_state.sx) != before_sx ||
			wl_fixed_from_double(seat->pointer_state.sy) != before_sy)) {
		wlr_seat_pointer_notify_frame(seat);
	}
}

/*
 * Pointer lock and confinement. A game or a 3D editor locks the pointer in
 * place and steers by raw mouse movement instead; other programs confine it
 * to a region. A constraint is in force only while its window has both the
 * pointer and the keyboard, so any focus binding gets the user out.
 */

/* A client that held the pointer locked may say where it should reappear. */
static void constraint_apply_hint(struct tw_server *server,
		struct wlr_pointer_constraint_v1 *constraint) {
	struct wlr_seat *seat = server->seat;
	if (constraint->type != WLR_POINTER_CONSTRAINT_V1_LOCKED ||
			!constraint->current.cursor_hint.enabled ||
			seat->pointer_state.focused_surface != constraint->surface) {
		return;
	}
	/* The locked pointer has not moved, so where it is on the surface tells
	 * us where the surface is on screen. */
	double sx = constraint->current.cursor_hint.x, sy = constraint->current.cursor_hint.y;
	wlr_cursor_warp(server->cursor, NULL,
		server->cursor->x - seat->pointer_state.sx + sx,
		server->cursor->y - seat->pointer_state.sy + sy);
	wlr_seat_pointer_warp(seat, sx, sy);
}

void pointer_constraint_update(struct tw_server *server) {
	struct wlr_seat *seat = server->seat;
	struct wlr_surface *pointed = seat->pointer_state.focused_surface;
	struct wlr_surface *typed = seat->keyboard_state.focused_surface;
	struct wlr_pointer_constraint_v1 *constraint = NULL;
	if (pointed != NULL && typed != NULL &&
			wlr_surface_get_root_surface(pointed) == wlr_surface_get_root_surface(typed)) {
		constraint = wlr_pointer_constraints_v1_constraint_for_surface(
			server->pointer_constraints, pointed, seat);
		/* One we could not attach a destroy listener to is never used, nor
		 * one whose region the pointer is outside: it takes hold as the
		 * pointer moves in (pointer_enter()). */
		if (constraint != NULL && (constraint->data == NULL ||
				!pixman_region32_contains_point(&constraint->region,
					(int)floor(seat->pointer_state.sx),
					(int)floor(seat->pointer_state.sy), NULL))) {
			constraint = NULL;
		}
	}
	struct wlr_pointer_constraint_v1 *old = server->active_constraint;
	if (constraint == old) {
		return;
	}
	server->active_constraint = constraint;
	if (old != NULL) {
		constraint_apply_hint(server, old);
		/* Destroys a one-shot constraint; handle_constraint_destroy() copes. */
		wlr_pointer_constraint_v1_send_deactivated(old);
	}
	if (constraint != NULL) {
		wlr_pointer_constraint_v1_send_activated(constraint);
	}
}

/* The region is first known at the commit after the request, and a client
 * may move it under a resting pointer. Only to take hold: letting go of an
 * active one-shot constraint destroys it, which must not happen inside its
 * own surface's commit. The next movement lets go instead (pointer_enter()). */
static void handle_constraint_set_region(struct wl_listener *listener, void *data) {
	struct tw_constraint *constraint = wl_container_of(listener, constraint, set_region);
	if (constraint->server->active_constraint == NULL) {
		pointer_constraint_update(constraint->server);
	}
}

static void handle_constraint_destroy(struct wl_listener *listener, void *data) {
	struct tw_constraint *constraint = wl_container_of(listener, constraint, destroy);
	struct tw_server *server = constraint->server;
	if (server->active_constraint == constraint->constraint) {
		/* How a client lets go of the pointer: by destroying its lock. */
		server->active_constraint = NULL;
		constraint_apply_hint(server, constraint->constraint);
	}
	constraint->constraint->data = NULL;
	wl_list_remove(&constraint->set_region.link);
	wl_list_remove(&constraint->destroy.link);
	free(constraint);
}

static void handle_new_constraint(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_constraint);
	struct wlr_pointer_constraint_v1 *wlr_constraint = data;
	struct tw_constraint *constraint = calloc(1, sizeof(*constraint));
	if (constraint == NULL) {
		return;
	}
	constraint->server = server;
	constraint->constraint = wlr_constraint;
	constraint->set_region.notify = handle_constraint_set_region;
	wl_signal_add(&wlr_constraint->events.set_region, &constraint->set_region);
	constraint->destroy.notify = handle_constraint_destroy;
	wl_signal_add(&wlr_constraint->events.destroy, &constraint->destroy);
	wlr_constraint->data = constraint;
	pointer_constraint_update(server);
}

/*
 * The hot corner: the top-left pixel of a monitor, on entering it only (a
 * pointer that sits there does nothing more), toggling the overview. Not
 * while a button, a move or a card held in the overview holds the pointer,
 * and, unlike niri, it does not open while a fullscreen window is showing on
 * any monitor: the user asked for that.
 */
static bool overview_hot_corner_check(struct tw_server *server) {
	bool was = server->pointer_in_hot_corner;
	server->pointer_in_hot_corner = false;
	if (!overview_hot_corner || server->locked || server->blanked) {
		return false;
	}
	double x = server->cursor->x, y = server->cursor->y;
	struct tw_output *output = output_at(server, x, y);
	if (output == NULL || !output_in_use(output)) {
		return false;
	}
	struct wlr_box area, full;
	if (!output_boxes(output, &area, &full)) {
		return false;
	}
	if (!(x >= full.x && x < full.x + 1 && y >= full.y && y < full.y + 1)) {
		return false;
	}
	server->pointer_in_hot_corner = true;
	if (was) {
		return false;
	}
	struct wlr_seat *seat = server->seat;
	/* Nor under a pointer a program keeps in its window: a game that scrolls
	 * its map at the edge of the screen goes to that corner. */
	/* A press on a card is tw's own and counts for no seat button. */
	if (server->moving || server->overview_pressed || server->overview_dragging ||
			seat->pointer_state.button_count > 0 ||
			seat->drag != NULL || server->active_constraint != NULL ||
			seat->pointer_state.grab != seat->pointer_state.default_grab) {
		return false;
	}
	/* In the overview a fullscreen window is a card like any other, and the
	 * corner closes it. */
	struct tw_output *other;
	wl_list_for_each(other, &server->outputs, link) {
		struct tw_workspace *workspace = output_workspace(other);
		if (!server->overview_open && workspace != NULL &&
				workspace_fullscreen(workspace) != NULL) {
			return false;
		}
	}
	union tw_arg arg = {0};
	action_overview(server, &arg);
	return true;
}

/* A plain wheel or touchpad scroll in the overview: one workspace or column
 * step per notch (or per 60 logical pixels of a touchpad), 50 ms apart. */
static void overview_axis(struct tw_server *server,
		const struct wlr_pointer_axis_event *event) {
	struct tw_output *output = output_at(server, server->cursor->x, server->cursor->y);
	if (output == NULL || server->overview_dragging) {
		/* A card being carried is dropped where it is; the column does not
		 * move under it. */
		return;
	}
	bool horizontal = event->orientation == WL_POINTER_AXIS_HORIZONTAL_SCROLL;
	uint32_t mods = wlr_keyboard_get_modifiers(wlr_seat_get_keyboard(server->seat)) &
		BINDING_MODS;
	/* Only unmodified scroll, or Shift, is the overview's; any other
	 * modifier either ran a binding already or goes nowhere, as in niri. */
	if (mods != 0 && mods != WLR_MODIFIER_SHIFT) {
		return;
	}
	/* Shift turns the wheel into a column step, as in niri. */
	bool column = horizontal || (mods & WLR_MODIFIER_SHIFT) != 0;

	/* Wheel parts and touchpad pixels are summed per axis, a notch being
	 * WLR_POINTER_AXIS_DISCRETE_STEP, so a high-resolution wheel that
	 * reports a notch in pieces steps once. The sum starts again when the
	 * kind of input changes or the direction turns. */
	bool wheel = event->delta_discrete != 0;
	double delta = wheel ? event->delta_discrete : event->delta;
	double step = wheel ? WLR_POINTER_AXIS_DISCRETE_STEP : 60;
	double *sum = &server->overview_scroll_sum[horizontal ? 1 : 0];
	if (wheel != server->overview_scroll_wheel) {
		server->overview_scroll_sum[0] = server->overview_scroll_sum[1] = 0;
		server->overview_scroll_wheel = wheel;
	}
	if (*sum * delta < 0) {
		*sum = 0;
	}
	*sum += delta;
	int steps = 0;
	if (*sum >= step || *sum <= -step) {
		/* A step less than 50 ms after the last is dropped, not kept. */
		bool back = *sum < 0;
		*sum = wheel ? fmod(*sum, step) : 0;
		if (!wheel || server->overview_scroll_ms == 0 ||
				(uint32_t)(event->time_msec - server->overview_scroll_ms) >= 50) {
			steps = back ? -1 : 1;
			server->overview_scroll_ms = event->time_msec;
		}
	}
	if (steps == 0) {
		return;
	}
	if (column) {
		overview_scroll_column(server, output, steps);
	} else {
		overview_scroll_workspace(server, output, steps);
	}
}

static void handle_cursor_motion(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, cursor_motion);
	struct wlr_pointer_motion_event *event = data;
	struct wlr_seat *seat = server->seat;
	double dx = event->delta_x, dy = event->delta_y;
	idle_activity(server);
	cursor_activity(server);

	/* Raw movement, for clients that asked for it: the mouse as a device
	 * rather than as a cursor position. */
	wlr_relative_pointer_manager_v1_send_relative_motion(server->relative_pointer_manager,
		seat, (uint64_t)event->time_msec * 1000, dx, dy, event->unaccel_dx, event->unaccel_dy);

	struct wlr_pointer_constraint_v1 *constraint = server->active_constraint;
	if (constraint != NULL) {
		if (constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) {
			return; /* the cursor stays where it is */
		}
		double sx = seat->pointer_state.sx, sy = seat->pointer_state.sy, cx, cy;
		if (seat->pointer_state.focused_surface == constraint->surface &&
				wlr_region_confine(&constraint->region, sx, sy, sx + dx, sy + dy, &cx, &cy)) {
			dx = cx - sx;
			dy = cy - sy;
		}
	}
	double from_x = server->cursor->x, from_y = server->cursor->y;
	wlr_cursor_move(server->cursor, &event->pointer->base, dx, dy);
	overview_hot_corner_check(server);
	pointer_update(server, event->time_msec, from_x, from_y);
}

static void handle_cursor_motion_absolute(struct wl_listener *listener, void *data) {
	/* What the nested backend and virtual pointers send: a position in 0..1
	 * across the screen. */
	struct tw_server *server = wl_container_of(listener, server, cursor_motion_absolute);
	struct wlr_pointer_motion_absolute_event *event = data;
	idle_activity(server);
	cursor_activity(server);
	if (server->active_constraint != NULL) {
		return; /* a position cannot be confined or turned into movement */
	}
	double from_x = server->cursor->x, from_y = server->cursor->y;
	wlr_cursor_warp_absolute(server->cursor, &event->pointer->base, event->x, event->y);
	overview_hot_corner_check(server);
	pointer_update(server, event->time_msec, from_x, from_y);
}

/* A mouse button's bit in server->buttons_taken; 0 for one beyond them. */
static uint32_t button_bit(uint32_t button) {
	return button >= BTN_MOUSE && button < BTN_MOUSE + 32 ? 1u << (button - BTN_MOUSE) : 0;
}

/*
 * The modifiers a mouse binding counts: those held on the keyboard last
 * used, and Mod while mod_button is held, so that the mouse alone does what
 * Mod and the mouse do.
 */
static uint32_t pointer_mods(struct tw_server *server) {
	struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(server->seat);
	uint32_t mods = wlr_keyboard_get_modifiers(keyboard) & BINDING_MODS;
	if (server->buttons_taken & button_bit(mod_button)) {
		mods |= server->mod;
	}
	return mods;
}

/*
 * A press focuses the window under the pointer. One on another screen
 * outside any window (on its empty part, its wallpaper, a notification)
 * moves the focus there, so that the next window opens on it.
 */
static void click_focus(struct tw_server *server) {
	if (server->overview_open) {
		/* A binding that acts on what is under the pointer, as a click
		 * would: the card's window, not the scene's scaled copy. */
		overview_focus_under(server, server->cursor->x, server->cursor->y);
		return;
	}
	double sx, sy;
	struct wlr_surface *surface = NULL;
	struct tw_window *window = window_at(server,
		server->cursor->x, server->cursor->y, &surface, &sx, &sy);
	if (window != NULL) {
		window_focus(server, window);
		strip_arrange(server);
	} else if (!server->locked) {
		struct tw_output *output = output_at(server, server->cursor->x, server->cursor->y);
		if (output != NULL) {
			strip_focus_output(server, output);
		}
	}
}

/*
 * Mod and the left button pick up the window under the pointer, to be let go
 * on another monitor or beside another column (strip_drop()). Mod and the
 * middle button take hold of the strip under the pointer, which follows the
 * mouse (pointer_update()) and settles on a column edge when the button is
 * let go, as after a swipe. The button is tw's: the client under the
 * pointer hears neither its press nor its release. Not while locked, nor
 * during a drag and drop or with another button held, whose release a
 * client is waiting for. Until the button is let go, the pointer is over no
 * window and shows a grabbing hand; a carried window does not move on
 * screen before then.
 */
static bool move_begin(struct tw_server *server, uint32_t button, uint32_t time_msec) {
	struct wlr_seat *seat = server->seat;
	if ((button != BTN_LEFT && button != BTN_MIDDLE) || server->locked || server->moving ||
			server->overview_open ||
			seat->drag != NULL || seat->pointer_state.button_count > 0 ||
			pointer_mods(server) != server->mod) {
		return false;
	}
	if (button == BTN_LEFT) {
		double sx, sy;
		struct wlr_surface *surface = NULL;
		struct tw_window *window = window_at(server,
			server->cursor->x, server->cursor->y, &surface, &sx, &sy);
		if (window == NULL) {
			return false;
		}
		server->moved = window;
		window_focus(server, window);
		strip_arrange(server);
	} else {
		click_focus(server);
		strip_swipe_begin(server, time_msec);
		server->moving_strip = true;
	}
	server->moving = true;
	server->moving_button = button;
	/* Leaving the window sets the default cursor (handle_pointer_focus_change()),
	 * and lets go of a pointer lock the window held. */
	wlr_seat_pointer_notify_clear_focus(seat);
	cursor_set_name(server, "grabbing");
	return true;
}

/* The button is let go: a carried window goes where the pointer is, unless
 * it closed meanwhile or the session was locked; the strip settles, or
 * glides back to where it was taken if the session was locked. */
static void move_end(struct tw_server *server, uint32_t time_msec) {
	struct tw_window *window = server->moved;
	bool strip = server->moving_strip;
	server->moving = server->moving_strip = false;
	server->moving_button = 0;
	server->moved = NULL;
	if (strip) {
		strip_swipe_end(server, server->locked, time_msec);
	} else if (window != NULL && !server->locked) {
		strip_drop(server, window, server->cursor->x, server->cursor->y);
	}
	/* Over nothing the hand would stay; a window sets its own cursor. */
	cursor_set_name(server, "default");
	pointer_refocus(server);
}

/*
 * The buttons that are tw's: mod_button, Mod with the left or middle button,
 * and button_bindings, which run on what is under the pointer, as a click
 * would focus it. True if the event is one; the client under the pointer
 * then hears of neither the press nor its release. mod_button is tw's even
 * while locked, like Mod's key it has no use for the lock screen; nothing
 * else is then.
 */
static bool button_take(struct tw_server *server, const struct wlr_pointer_button_event *event) {
	uint32_t bit = button_bit(event->button);
	if (event->state == WL_POINTER_BUTTON_STATE_RELEASED) {
		bool taken = (server->buttons_taken & bit) != 0;
		server->buttons_taken &= ~bit;
		return taken;
	}
	if (bit != 0 && event->button == mod_button) {
		server->buttons_taken |= bit;
		return true;
	}
	if (move_begin(server, event->button, event->time_msec)) {
		return true;
	}
	if (bit == 0 || server->locked || server->moving) {
		return false;
	}
	uint32_t mods = pointer_mods(server);
	for (size_t i = 0; i < LENGTH(button_bindings); i++) {
		const struct tw_button_binding *binding = &button_bindings[i];
		if (binding->button == event->button &&
				binding_mods_match(server, binding->mods, mods)) {
			server->buttons_taken |= bit;
			click_focus(server);
			binding_run(server, binding->action, &binding->arg);
			return true;
		}
	}
	return false;
}

static void handle_cursor_button(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, cursor_button);
	struct wlr_pointer_button_event *event = data;

	idle_activity(server);
	cursor_activity(server);
	if (event->state == WL_POINTER_BUTTON_STATE_PRESSED) {
		server->buttons_down++;
	} else if (server->buttons_down > 0) {
		server->buttons_down--;
	}
	if (event->button == BTN_LEFT &&
			event->state == WL_POINTER_BUTTON_STATE_PRESSED) {
		/* A press whose release tw never saw cannot own the next one. */
		server->overview_pressed = false;
		server->overview_press_window = NULL;
	}
	/* A press that turned into a drag: its release drops what it carries.
	 * A click (a press that moved less than the threshold) selects. */
	if (server->overview_dragging && event->button == BTN_LEFT &&
			event->state == WL_POINTER_BUTTON_STATE_RELEASED) {
		overview_drag_end(server, server->cursor->x, server->cursor->y);
		return;
	}
	if (server->overview_pressed && event->button == BTN_LEFT &&
			event->state == WL_POINTER_BUTTON_STATE_RELEASED) {
		bool select = server->overview_open && !server->locked;
		double x = server->overview_press_x, y = server->overview_press_y;
		server->overview_pressed = false;
		server->overview_press_window = NULL;
		if (select) {
			overview_click(server, x, y);
		}
		return;
	}
	if (server->moving && event->button == server->moving_button) {
		if (event->state == WL_POINTER_BUTTON_STATE_RELEASED) {
			move_end(server, event->time_msec);
		}
		return;
	}
	if (event->state == WL_POINTER_BUTTON_STATE_PRESSED && agent_picks(server, event->button)) {
		server->buttons_taken |= button_bit(event->button);
		return;
	}
	if (button_take(server, event)) {
		return;
	}
	agent_user_button(server, event->button, event->state == WL_POINTER_BUTTON_STATE_PRESSED);
	if (server->overview_open && !server->locked) {
		struct wlr_seat *seat = server->seat;
		double sx = 0, sy = 0;
		struct wlr_surface *surface = NULL;
		window_at(server, server->cursor->x, server->cursor->y, &surface, &sx, &sy);
		/* Top and overlay layer surfaces keep their clicks, as do grabs
		 * (an open menu). The cards belong to the overview. */
		if (seat->drag != NULL || seat->pointer_state.button_count > 0 ||
				seat->pointer_state.grab != seat->pointer_state.default_grab ||
				overview_layer_focus(surface) != NULL) {
			/* A press that went to a layer keeps its release, wherever the
			 * pointer is by then. */
			wlr_seat_pointer_notify_button(seat, event->time_msec,
				event->button, event->state);
			if (event->state == WL_POINTER_BUTTON_STATE_RELEASED &&
					seat->pointer_state.button_count == 0) {
				pointer_refocus(server);
			}
			return;
		}
		if (event->button == BTN_LEFT &&
				event->state == WL_POINTER_BUTTON_STATE_PRESSED) {
			server->overview_pressed = true;
			server->overview_press_x = server->cursor->x;
			server->overview_press_y = server->cursor->y;
			/* What a drag would carry: the window on the card the press
			 * is on, else nothing (the backdrop). */
			server->overview_press_window = NULL;
			struct tw_output *output =
				output_at(server, server->cursor->x, server->cursor->y);
			int index = output != NULL ? overview_workspace_at(output,
				server->cursor->x, server->cursor->y) : -1;
			if (index >= 0) {
				server->overview_press_window = overview_window_at(output, index,
					server->cursor->x, server->cursor->y);
			}
		}
		/* Everything else in the overview is tw's, press and release. */
		return;
	}
	wlr_seat_pointer_notify_button(server->seat, event->time_msec, event->button, event->state);

	if (event->state == WL_POINTER_BUTTON_STATE_RELEASED) {
		/* The last button is up: the pointer, held by the surface the
		 * press went to (pointer_update()), goes to what it is over. */
		if (server->seat->pointer_state.button_count == 0) {
			pointer_refocus(server);
		}
		return;
	}
	click_focus(server);
}

/*
 * The wheel with Mod (scroll_bindings): true if the event is tw's. A wheel
 * that reports parts of a notch (a high-resolution one) runs the binding
 * once they add up to one; turning back starts again from nothing. A
 * binding that ran less than its cooldown ago swallows the notch, so a
 * wheel spinning freely does not race through the workspaces. Scrolling on
 * a touchpad has no notches and is never tw's.
 */
static bool scroll_take(struct tw_server *server, const struct wlr_pointer_axis_event *event) {
	if (server->locked || server->moving || event->delta_discrete == 0 ||
			(event->source != WL_POINTER_AXIS_SOURCE_WHEEL &&
			event->source != WL_POINTER_AXIS_SOURCE_WHEEL_TILT)) {
		return false;
	}
	bool horizontal = event->orientation == WL_POINTER_AXIS_HORIZONTAL_SCROLL;
	bool back = event->delta_discrete < 0;
	enum tw_scroll direction = horizontal ?
		(back ? TW_SCROLL_LEFT : TW_SCROLL_RIGHT) : (back ? TW_SCROLL_UP : TW_SCROLL_DOWN);
	uint32_t mods = pointer_mods(server);
	const struct tw_scroll_binding *binding = NULL;
	for (size_t i = 0; i < LENGTH(scroll_bindings) && binding == NULL; i++) {
		if (scroll_bindings[i].direction == direction &&
				binding_mods_match(server, scroll_bindings[i].mods, mods)) {
			binding = &scroll_bindings[i];
		}
	}
	int32_t *sum = &server->scroll_sum[horizontal];
	if (binding == NULL) {
		*sum = 0;
		return false;
	}
	if ((*sum < 0) != back) {
		*sum = 0;
	}
	*sum += event->delta_discrete;
	int32_t step = back ? -WLR_POINTER_AXIS_DISCRETE_STEP : WLR_POINTER_AXIS_DISCRETE_STEP;
	for (; back ? *sum <= step : *sum >= step; *sum -= step) {
		if (binding == server->scroll_last && binding->cooldown_ms > 0 &&
				event->time_msec - server->scroll_last_msec < (uint32_t)binding->cooldown_ms) {
			continue;
		}
		server->scroll_last = binding;
		server->scroll_last_msec = event->time_msec;
		binding_run(server, binding->action, &binding->arg);
	}
	return true;
}

static void handle_cursor_axis(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, cursor_axis);
	struct wlr_pointer_axis_event *event = data;
	idle_activity(server);
	cursor_activity(server);
	if (scroll_take(server, event)) {
		return;
	}
	if (server->overview_open && !server->locked) {
		struct wlr_seat *seat = server->seat;
		double sx = 0, sy = 0;
		struct wlr_surface *surface = NULL;
		window_at(server, server->cursor->x, server->cursor->y, &surface, &sx, &sy);
		if (seat->drag == NULL &&
				seat->pointer_state.grab == seat->pointer_state.default_grab &&
				overview_layer_focus(surface) == NULL) {
			overview_axis(server, event);
			return;
		}
	}
	wlr_seat_pointer_notify_axis(server->seat, event->time_msec, event->orientation,
		event->delta, event->delta_discrete, event->source, event->relative_direction);
}

static void handle_cursor_frame(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, cursor_frame);
	wlr_seat_pointer_notify_frame(server->seat);
}

/* --- Touchpad gestures ------------------------------------------------------ */

/*
 * A swipe with `swipe_fingers` fingers is ours: sideways it drags the strip,
 * vertically it switches workspace. Which of the two is decided by the first
 * few pixels of movement. Every other gesture is passed to the application
 * under the pointer (pinch to zoom, swipe back in a browser).
 */
static void handle_swipe_begin(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, swipe_begin);
	struct wlr_pointer_swipe_begin_event *event = data;
	idle_activity(server);
	if (event->fingers == swipe_fingers && !server->locked) {
		server->swipe_ours = true;
		server->swipe_axis = TW_SWIPE_UNDECIDED;
		server->swipe_dx = server->swipe_dy = 0;
		return;
	}
	wlr_pointer_gestures_v1_send_swipe_begin(server->pointer_gestures, server->seat,
		event->time_msec, event->fingers);
}

static void handle_swipe_update(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, swipe_update);
	struct wlr_pointer_swipe_update_event *event = data;
	idle_activity(server);
	if (!server->swipe_ours) {
		wlr_pointer_gestures_v1_send_swipe_update(server->pointer_gestures, server->seat,
			event->time_msec, event->dx, event->dy);
		return;
	}
	if (server->locked) {
		return; /* the lid closed during the swipe; handle_swipe_end() drops it */
	}
	server->swipe_dx += event->dx;
	server->swipe_dy += event->dy;
	if (server->swipe_axis == TW_SWIPE_UNDECIDED &&
			fabs(server->swipe_dx) + fabs(server->swipe_dy) > 8) {
		if (fabs(server->swipe_dx) > fabs(server->swipe_dy)) {
			server->swipe_axis = TW_SWIPE_SIDEWAYS;
			strip_swipe_begin(server, event->time_msec);
			/* Do not lose the movement that made up our mind. */
			strip_swipe_update(server, server->swipe_dx - event->dx, event->time_msec);
		} else {
			server->swipe_axis = TW_SWIPE_VERTICAL;
		}
	}
	if (server->swipe_axis == TW_SWIPE_SIDEWAYS) {
		strip_swipe_update(server, event->dx, event->time_msec);
	}
}

static void handle_swipe_end(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, swipe_end);
	struct wlr_pointer_swipe_end_event *event = data;
	if (!server->swipe_ours) {
		wlr_pointer_gestures_v1_send_swipe_end(server->pointer_gestures, server->seat,
			event->time_msec, event->cancelled);
		return;
	}
	server->swipe_ours = false;
	/* A swipe the session was locked during does nothing. */
	bool cancelled = event->cancelled || server->locked;
	if (server->swipe_axis == TW_SWIPE_SIDEWAYS) {
		strip_swipe_end(server, cancelled, event->time_msec);
	} else if (server->swipe_axis == TW_SWIPE_VERTICAL && !cancelled &&
			fabs(server->swipe_dy) >= swipe_workspace_distance) {
		/* Workspaces are stacked: pushing the screen up shows the next one. */
		union tw_arg arg = {.i = server->swipe_dy < 0 ? +1 : -1};
		action_workspace_relative(server, &arg);
	}
}

static void handle_pinch_begin(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, pinch_begin);
	struct wlr_pointer_pinch_begin_event *event = data;
	idle_activity(server);
	wlr_pointer_gestures_v1_send_pinch_begin(server->pointer_gestures, server->seat,
		event->time_msec, event->fingers);
}

static void handle_pinch_update(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, pinch_update);
	struct wlr_pointer_pinch_update_event *event = data;
	idle_activity(server);
	wlr_pointer_gestures_v1_send_pinch_update(server->pointer_gestures, server->seat,
		event->time_msec, event->dx, event->dy, event->scale, event->rotation);
}

static void handle_pinch_end(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, pinch_end);
	struct wlr_pointer_pinch_end_event *event = data;
	wlr_pointer_gestures_v1_send_pinch_end(server->pointer_gestures, server->seat,
		event->time_msec, event->cancelled);
}

static void handle_hold_begin(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, hold_begin);
	struct wlr_pointer_hold_begin_event *event = data;
	idle_activity(server);
	wlr_pointer_gestures_v1_send_hold_begin(server->pointer_gestures, server->seat,
		event->time_msec, event->fingers);
}

static void handle_hold_end(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, hold_end);
	struct wlr_pointer_hold_end_event *event = data;
	wlr_pointer_gestures_v1_send_hold_end(server->pointer_gestures, server->seat,
		event->time_msec, event->cancelled);
}

/* --- Seat ------------------------------------------------------------------- */

static void handle_request_set_cursor(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, request_set_cursor);
	struct wlr_seat_pointer_request_set_cursor_event *event = data;
	/* Any client may ask; only the one under the pointer gets its way. */
	if (server->seat->pointer_state.focused_client == event->seat_client &&
			!agent_cursor(server, event->serial)) {
		cursor_set_surface(server, event->surface, event->hotspot_x, event->hotspot_y);
	}
}

static void handle_pointer_focus_change(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, pointer_focus_change);
	struct wlr_seat_pointer_focus_change_event *event = data;
	if (event->new_surface == NULL) {
		/* Also as a card is carried off a layer surface. */
		cursor_set_name(server, server->overview_dragging ? "grabbing" : "default");
	}
	pointer_constraint_update(server);
}

static void handle_request_set_selection(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, request_set_selection);
	struct wlr_seat_request_set_selection_event *event = data;
	if (agent_set_selection(server, event->source, event->serial)) {
		return;
	}
	if (event->source == NULL) {
		clipboard_cleared(server);
	}
	wlr_seat_set_selection(server->seat, event->source, event->serial);
}

/*
 * Drag and drop: a client asks to start one from a button press, and gets
 * it if the press was real and the session is not locked. Its picture, if
 * it has one, follows the cursor; the drag's own grab tells the windows it
 * passes over.
 */
static void handle_request_start_drag(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, request_start_drag);
	struct wlr_seat_request_start_drag_event *event = data;
	if (!server->locked && !agent_drag_refused(server, event->serial) &&
			wlr_seat_validate_pointer_grab_serial(server->seat, event->origin, event->serial)) {
		wlr_seat_start_pointer_drag(server->seat, event->drag, event->serial);
		return;
	}
	/* Refused: the client hears that its drag was cancelled. */
	wlr_data_source_destroy(event->drag->source);
}

/*
 * The drag is over. While it lasted no surface had the keyboard, and the
 * keyboard stayed where it was even if the focus moved (Mod+2 to drop on
 * another workspace): it goes to the focused window now. The pointer goes
 * to what is under it, which the drag kept to itself.
 */
static void handle_drag_destroy(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, drag_destroy);
	wl_list_remove(&server->drag_destroy.link);
	wl_list_init(&server->drag_destroy.link);
	focus_update(server);
	pointer_refocus(server);
}

static void handle_start_drag(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, start_drag);
	struct wlr_drag *drag = data;
	if (drag->icon != NULL) {
		/* Destroyed with the icon. */
		wlr_scene_drag_icon_create(server->drag_icon_tree, drag->icon);
	}
	wlr_scene_node_set_position(&server->drag_icon_tree->node,
		(int)server->cursor->x, (int)server->cursor->y);
	/* One drag at a time: the seat refuses a second while this one runs. */
	wl_list_remove(&server->drag_destroy.link);
	wl_signal_add(&drag->events.destroy, &server->drag_destroy);
}

static void handle_request_set_primary_selection(struct wl_listener *listener, void *data) {
	/* Select-to-copy, middle-click-to-paste. */
	struct tw_server *server =
		wl_container_of(listener, server, request_set_primary_selection);
	struct wlr_seat_request_set_primary_selection_event *event = data;
	if (agent_set_primary_selection(server, event->source, event->serial)) {
		return;
	}
	wlr_seat_set_primary_selection(server->seat, event->source, event->serial);
}

static void handle_request_set_shape(struct wl_listener *listener, void *data) {
	/* A client names a cursor ("text", "pointer") instead of sending an
	 * image, so it does not have to load a cursor theme of its own. */
	struct tw_server *server = wl_container_of(listener, server, request_set_shape);
	struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
	if (event->device_type == WLR_CURSOR_SHAPE_MANAGER_V1_DEVICE_TYPE_POINTER &&
			server->seat->pointer_state.focused_client == event->seat_client &&
			!agent_cursor(server, event->serial)) {
		cursor_set_name(server, wlr_cursor_shape_v1_name(event->shape));
	}
}

void input_init(struct tw_server *server) {
	server->cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(server->cursor, server->output_layout);
	server->cursor_name = "default";
	server->cursor_surface_destroy.notify = handle_cursor_surface_destroy;
	wl_list_init(&server->cursor_surface_destroy.link);
	server->cursor_timer = wl_event_loop_add_timer(server->loop, handle_cursor_timer, server);
	/* The theme and size come from XCURSOR_THEME and XCURSOR_SIZE, which
	 * programs read too, so that the pointer looks the same over a window
	 * as over the empty desktop. */
	const char *size = getenv("XCURSOR_SIZE");
	int cursor_size = size != NULL ? atoi(size) : 0;
	server->cursor_manager = wlr_xcursor_manager_create(getenv("XCURSOR_THEME"),
		cursor_size > 0 ? (uint32_t)cursor_size : 24);

	server->cursor_motion.notify = handle_cursor_motion;
	wl_signal_add(&server->cursor->events.motion, &server->cursor_motion);
	server->cursor_motion_absolute.notify = handle_cursor_motion_absolute;
	wl_signal_add(&server->cursor->events.motion_absolute, &server->cursor_motion_absolute);
	server->cursor_button.notify = handle_cursor_button;
	wl_signal_add(&server->cursor->events.button, &server->cursor_button);
	server->cursor_axis.notify = handle_cursor_axis;
	wl_signal_add(&server->cursor->events.axis, &server->cursor_axis);
	server->cursor_frame.notify = handle_cursor_frame;
	wl_signal_add(&server->cursor->events.frame, &server->cursor_frame);

	server->pointer_gestures = wlr_pointer_gestures_v1_create(server->display);
	server->swipe_begin.notify = handle_swipe_begin;
	wl_signal_add(&server->cursor->events.swipe_begin, &server->swipe_begin);
	server->swipe_update.notify = handle_swipe_update;
	wl_signal_add(&server->cursor->events.swipe_update, &server->swipe_update);
	server->swipe_end.notify = handle_swipe_end;
	wl_signal_add(&server->cursor->events.swipe_end, &server->swipe_end);
	server->pinch_begin.notify = handle_pinch_begin;
	wl_signal_add(&server->cursor->events.pinch_begin, &server->pinch_begin);
	server->pinch_update.notify = handle_pinch_update;
	wl_signal_add(&server->cursor->events.pinch_update, &server->pinch_update);
	server->pinch_end.notify = handle_pinch_end;
	wl_signal_add(&server->cursor->events.pinch_end, &server->pinch_end);
	server->hold_begin.notify = handle_hold_begin;
	wl_signal_add(&server->cursor->events.hold_begin, &server->hold_begin);
	server->hold_end.notify = handle_hold_end;
	wl_signal_add(&server->cursor->events.hold_end, &server->hold_end);

	server->seat = wlr_seat_create(server->display, "seat0");
	/* Always advertise both: a laptop always has them, and virtual keyboards
	 * come and go without making every client rebind its keyboard. */
	wlr_seat_set_capabilities(server->seat,
		WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
	/* So it must have one too: a client that is told of modifiers before any
	 * keymap crashes, if it is Chromium. */
	server->keymap = keymap_compile();
	wl_list_init(&server->keyboards);
	static const struct wlr_keyboard_impl no_keyboard = {.name = "tw-no-keyboard"};
	wlr_keyboard_init(&server->no_keyboard, &no_keyboard, no_keyboard.name);
	keyboard_setup(server, &server->no_keyboard);
	wlr_seat_set_keyboard(server->seat, &server->no_keyboard);
	server->request_set_cursor.notify = handle_request_set_cursor;
	wl_signal_add(&server->seat->events.request_set_cursor, &server->request_set_cursor);
	server->pointer_focus_change.notify = handle_pointer_focus_change;
	wl_signal_add(&server->seat->pointer_state.events.focus_change, &server->pointer_focus_change);
	server->request_set_selection.notify = handle_request_set_selection;
	wl_signal_add(&server->seat->events.request_set_selection, &server->request_set_selection);
	server->request_start_drag.notify = handle_request_start_drag;
	wl_signal_add(&server->seat->events.request_start_drag, &server->request_start_drag);
	server->start_drag.notify = handle_start_drag;
	wl_signal_add(&server->seat->events.start_drag, &server->start_drag);
	server->drag_destroy.notify = handle_drag_destroy;
	wl_list_init(&server->drag_destroy.link);

	server->primary_selection_manager =
		wlr_primary_selection_v1_device_manager_create(server->display);
	server->request_set_primary_selection.notify = handle_request_set_primary_selection;
	wl_signal_add(&server->seat->events.request_set_primary_selection,
		&server->request_set_primary_selection);

	server->cursor_shape_manager = wlr_cursor_shape_manager_v1_create(server->display, 1);
	server->request_set_shape.notify = handle_request_set_shape;
	wl_signal_add(&server->cursor_shape_manager->events.request_set_shape,
		&server->request_set_shape);

	server->new_input.notify = handle_new_input;
	wl_signal_add(&server->backend->events.new_input, &server->new_input);

	server->virtual_keyboard_manager = wlr_virtual_keyboard_manager_v1_create(server->display);
	server->new_virtual_keyboard.notify = handle_new_virtual_keyboard;
	wl_signal_add(&server->virtual_keyboard_manager->events.new_virtual_keyboard,
		&server->new_virtual_keyboard);
	server->virtual_pointer_manager = wlr_virtual_pointer_manager_v1_create(server->display);
	server->new_virtual_pointer.notify = handle_new_virtual_pointer;
	wl_signal_add(&server->virtual_pointer_manager->events.new_virtual_pointer,
		&server->new_virtual_pointer);

	/* Mouse-look in games and 3D editors (Godot, Blender), also for X11
	 * programs, whose pointer grabs Xwayland turns into these. */
	server->relative_pointer_manager = wlr_relative_pointer_manager_v1_create(server->display);
	server->pointer_constraints = wlr_pointer_constraints_v1_create(server->display);
	server->shortcuts_inhibit_manager = wlr_keyboard_shortcuts_inhibit_v1_create(server->display);
	server->new_shortcuts_inhibitor.notify = handle_new_shortcuts_inhibitor;
	wl_signal_add(&server->shortcuts_inhibit_manager->events.new_inhibitor,
		&server->new_shortcuts_inhibitor);
	server->new_constraint.notify = handle_new_constraint;
	wl_signal_add(&server->pointer_constraints->events.new_constraint, &server->new_constraint);
}

void input_finish(struct tw_server *server) {
	wl_list_remove(&server->new_input.link);
	wl_list_remove(&server->new_virtual_keyboard.link);
	wl_list_remove(&server->new_virtual_pointer.link);
	wl_list_remove(&server->new_constraint.link);
	wl_list_remove(&server->new_shortcuts_inhibitor.link);
	cursor_surface_forget(server);
	if (server->cursor_timer != NULL) {
		wl_event_source_remove(server->cursor_timer);
	}
	wl_list_remove(&server->cursor_motion.link);
	wl_list_remove(&server->cursor_motion_absolute.link);
	wl_list_remove(&server->cursor_button.link);
	wl_list_remove(&server->cursor_axis.link);
	wl_list_remove(&server->cursor_frame.link);
	wl_list_remove(&server->swipe_begin.link);
	wl_list_remove(&server->swipe_update.link);
	wl_list_remove(&server->swipe_end.link);
	wl_list_remove(&server->pinch_begin.link);
	wl_list_remove(&server->pinch_update.link);
	wl_list_remove(&server->pinch_end.link);
	wl_list_remove(&server->hold_begin.link);
	wl_list_remove(&server->hold_end.link);
	wl_list_remove(&server->request_set_cursor.link);
	wl_list_remove(&server->pointer_focus_change.link);
	wl_list_remove(&server->request_set_selection.link);
	wl_list_remove(&server->request_start_drag.link);
	wl_list_remove(&server->start_drag.link);
	wl_list_remove(&server->drag_destroy.link);
	wl_list_remove(&server->request_set_primary_selection.link);
	wl_list_remove(&server->request_set_shape.link);
	wlr_xcursor_manager_destroy(server->cursor_manager);
	wlr_cursor_destroy(server->cursor);
	/* The keyboards themselves go with the backend, later. */
	struct tw_keyboard *keyboard, *next;
	wl_list_for_each_safe(keyboard, next, &server->keyboards, link) {
		keyboard_forget(keyboard);
	}
	wlr_keyboard_finish(&server->no_keyboard);
	/* The keyboards that use it hold a reference of their own. */
	xkb_keymap_unref(server->keymap);
	server->keymap = NULL;
}

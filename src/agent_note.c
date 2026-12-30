/*
 * What the user does, told to the agent while they show it how something is
 * done (docs/agent.md): which window they click in and where, which keys that
 * do something they press, and that they write, but not what.
 *
 * It is tw that makes sure that nothing is told unseen. There is one way to
 * tell anything, and it asks `noting`, which is true for as long as the frame
 * around every screen is there and at most for `note_most` seconds.
 */
#include <stdlib.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>

#include "agent.h"
#include "config.h"
#include "tw-agent-v1-protocol.h"

static const uint32_t note_most = 600;

/* --- The frame ----------------------------------------------------------------- */

static bool frame_put(struct tw_agent *agent) {
	struct tw_server *server = agent->server;
	if (agent->note_frame != NULL) {
		wlr_scene_node_destroy(&agent->note_frame->node);
	}
	/* Above every window and layer, and under the lock screen. */
	agent->note_frame = wlr_scene_tree_create(server->popup_tree);
	if (agent->note_frame == NULL) {
		return false;
	}
	bool drawn = true;
	struct wlr_output_layout_output *screen;
	wl_list_for_each(screen, &server->output_layout->outputs, link) {
		struct wlr_box box;
		wlr_output_layout_get_box(server->output_layout, screen->output, &box);
		int thick = agent_note_width;
		const struct wlr_box edges[] = {
			{box.x, box.y, box.width, thick},
			{box.x, box.y + box.height - thick, box.width, thick},
			{box.x, box.y + thick, thick, box.height - 2 * thick},
			{box.x + box.width - thick, box.y + thick, thick, box.height - 2 * thick},
		};
		for (size_t i = 0; i < LENGTH(edges); i++) {
			struct wlr_scene_rect *edge = wlr_scene_rect_create(agent->note_frame,
				edges[i].width, edges[i].height, agent_note_color);
			drawn = drawn && edge != NULL;
			if (edge != NULL) {
				wlr_scene_node_set_position(&edge->node, edges[i].x, edges[i].y);
			}
		}
	}
	return drawn;
}

/* A screen came or went, or has another size. */
static void handle_layout(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, note_layout);
	if (!frame_put(agent)) {
		agent_note_end(agent, TW_AGENT_V1_NOTE_END_CLOSED);
	}
}

/* --- Beginning and end ------------------------------------------------------------- */

static void say_over(const struct tw_agent *agent, uint32_t why) {
	if (agent->resource != NULL) {
		tw_agent_v1_send_note_over(agent->resource, why);
	}
}

void agent_note_end(struct tw_agent *agent, uint32_t why) {
	if (!agent->noting) {
		return;
	}
	agent->noting = false;
	agent->note_wrote = 0;
	wl_list_remove(&agent->note_layout.link);
	wl_event_source_remove(agent->note_timer);
	agent->note_timer = NULL;
	if (agent->note_frame != NULL) {
		wlr_scene_node_destroy(&agent->note_frame->node);
		agent->note_frame = NULL;
	}
	say_over(agent, why);
}

static int handle_time(void *data) {
	agent_note_end(data, TW_AGENT_V1_NOTE_END_TIME);
	return 0;
}

static void own_visit(const struct tw_window *window, void *data) {
	*(bool *)data = *(bool *)data || (window->mapped && agent_window_own(window));
}

void agent_note(struct tw_agent *agent, uint32_t seconds) {
	struct tw_server *server = agent->server;
	if (seconds == 0) {
		agent_note_end(agent, TW_AGENT_V1_NOTE_END_ASKED);
		return;
	}
	bool own = false;
	windows_each(server, own_visit, &own);
	if (server->locked || !own || agent->noting) {
		if (!agent->noting) {
			say_over(agent, server->locked ? TW_AGENT_V1_NOTE_END_LOCKED :
				TW_AGENT_V1_NOTE_END_CLOSED);
		}
		return;
	}
	agent->note_timer = wl_event_loop_add_timer(server->loop, handle_time, agent);
	if (agent->note_timer == NULL) {
		say_over(agent, TW_AGENT_V1_NOTE_END_CLOSED);
		return;
	}
	agent->note_layout.notify = handle_layout;
	wl_signal_add(&server->output_layout->events.change, &agent->note_layout);
	agent->noting = true;
	wl_event_source_timer_update(agent->note_timer,
		(int)(seconds < note_most ? seconds : note_most) * 1000);
	handle_layout(&agent->note_layout, NULL);
}

/* --- What is told -------------------------------------------------------------------- */

static void say(struct tw_agent *agent, uint32_t what, const struct tw_window *window, int x, int y,
		uint32_t detail) {
	if (!agent->noting || agent->resource == NULL || agent->server->locked || window == NULL ||
			agent_window_own(window)) {
		return;
	}
	/* That something is written in a window is told once. */
	if (what == TW_AGENT_V1_NOTED_TEXT && agent->note_wrote == window->id) {
		return;
	}
	agent->note_wrote = what == TW_AGENT_V1_NOTED_TEXT ? window->id : 0;
	const struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(agent->server->seat);
	uint32_t held = keyboard != NULL ? wlr_keyboard_get_modifiers((struct wlr_keyboard *)keyboard) : 0;
	uint32_t modifiers = (held & WLR_MODIFIER_SHIFT ? TW_AGENT_WINDOW_V1_MODIFIER_SHIFT : 0) |
		(held & WLR_MODIFIER_CTRL ? TW_AGENT_WINDOW_V1_MODIFIER_CTRL : 0) |
		(held & WLR_MODIFIER_ALT ? TW_AGENT_WINDOW_V1_MODIFIER_ALT : 0) |
		(held & WLR_MODIFIER_LOGO ? TW_AGENT_WINDOW_V1_MODIFIER_SUPER : 0);
	tw_agent_v1_send_noted(agent->resource, what, window->id, x, y, detail,
		what == TW_AGENT_V1_NOTED_TEXT ? 0 : modifiers);
}

void agent_note_key(struct tw_agent *agent, struct wlr_keyboard *keyboard, xkb_keysym_t sym,
		const struct wlr_surface *focus) {
	const struct tw_window *window = agent->server->focused;
	if (!agent->noting || window == NULL || agent->server->keyboard_layer != NULL ||
			wl_resource_get_client(focus->resource) !=
				wl_resource_get_client(window->xdg_toplevel->resource)) {
		return;
	}
	bool modifier = (sym >= XKB_KEY_Shift_L && sym <= XKB_KEY_Hyper_R) ||
		(sym >= XKB_KEY_ISO_Lock && sym <= XKB_KEY_ISO_Last_Group_Lock) ||
		sym == XKB_KEY_Num_Lock || sym == XKB_KEY_NoSymbol;
	bool acts = (wlr_keyboard_get_modifiers(keyboard) &
			(WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO)) != 0 ||
		sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_Escape ||
		(sym >= XKB_KEY_F1 && sym <= XKB_KEY_F35) ||
		(sym == XKB_KEY_Delete && agent->note_wrote != window->id);
	if (modifier) {
		return;
	}
	if (acts) {
		say(agent, TW_AGENT_V1_NOTED_KEY, window, 0, 0, sym);
	} else if (xkb_keysym_to_utf32(sym) >= ' ' && sym != XKB_KEY_Delete) {
		/* Which letter it was goes nowhere from here. */
		say(agent, TW_AGENT_V1_NOTED_TEXT, window, 0, 0, 0);
	}
}

void agent_note_button(struct tw_agent *agent, struct wlr_surface *under, uint32_t button) {
	struct tw_server *server = agent->server;
	double sx, sy;
	struct wlr_surface *surface = NULL;
	if (!agent->noting || server->overview_open) {
		return;
	}
	const struct tw_window *window =
		window_at(server, server->cursor->x, server->cursor->y, &surface, &sx, &sy);
	if (window == NULL || surface != under) {
		return;
	}
	struct wlr_box geometry = window_geometry(window);
	int width = geometry.width > 0 ? geometry.width : 1, height = geometry.height > 0 ? geometry.height : 1;
	say(agent, TW_AGENT_V1_NOTED_CLICK, window,
		(int)((server->cursor->x - window->to.x) * 1000 / width),
		(int)((server->cursor->y - window->to.y) * 1000 / height), button);
}

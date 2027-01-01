/*
 * The agent (docs/agent.md), between the files that make it up: agent.c has
 * the connection and what is asked of tw as a whole, agent_input.c what is
 * sent to a window, agent_note.c what the user shows, agent_clip.c what is copied and pasted, agent_look.c what
 * the window shows. What the rest of tw calls is in tw.h.
 *
 * None of this exists while no tw-agent runs: server->agent is NULL then.
 */
#ifndef TW_AGENT_H
#define TW_AGENT_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-server-core.h>
#include <wlr/util/box.h>
#include <xkbcommon/xkbcommon.h>

#include "tw.h"

struct wlr_buffer;
struct wlr_data_source;
struct wlr_primary_selection_source;
struct wlr_scene_buffer;
struct wlr_scene_tree;
struct wlr_seat_client;

#define TW_AGENT_MARKS 16
/* How many letters a keymap made for them holds: those the user's lacks. */
#define TW_AGENT_LETTERS 30
/* Input counts as what a new window or a menu came from for this long. */
#define TW_AGENT_CAUSE_MS 10000

/*
 * The serials of the events the agent's input was made of, a run of them for
 * each time something was sent. A program names one when it asks for
 * something: the clipboard, a cursor, the focus. That is how what it does for
 * the agent is told from what it does for the user.
 */
struct tw_agent_burst {
	uint32_t first, last, scope, window;
	const struct wl_client *client; /* who was sent them; compared, never followed */
	uint32_t returned; /* the user's pointer came back with this one; 0 if not */
};

/* A key of a keymap that writes something. */
struct tw_agent_key {
	uint32_t code; /* evdev's */
	uint32_t mods; /* a mask of the keymap */
	uint32_t group;
	bool looked, found;
};

/* A keymap a program is given for a moment, as a file it can map. */
struct tw_agent_keymap {
	int fd; /* -1: none */
	uint32_t size;
};

struct tw_agent {
	struct tw_server *server;
	struct wl_client *client;
	struct wl_resource *resource; /* NULL until it has bound the global */
	struct wl_global *global;
	struct wl_listener client_destroy;
	struct wl_listener grab_begin;
	bool summoned; /* the key was pressed before the client was there */
	bool stopped;
	struct wl_list held;   /* tw_agent_held.link */
	struct wl_list starts; /* tw_agent_start.link */
	unsigned started;      /* how many programs were started */
	bool picking;
	uint32_t pick_window;
	int pick_x, pick_y;
	struct wlr_box pick_area;
	struct wlr_scene_tree *pick_tree;
	struct wlr_scene_rect *pick_edges[4];
	/* What the user did last in any program, held or not: a window that is held
	 * after it takes it over. */
	const struct wl_client *user_client;   /* compared, never followed */
	const struct wlr_surface *user_typed;  /* the same */
	int64_t user_typed_ms, user_acted_ms;
	/* When they last had a program started, by a key of tw's or from a
	 * launcher or a bar, and no window has come of it yet; 0 otherwise. */
	int64_t user_called_ms;
	struct wl_list menus; /* tw_agent_menu.link, the newest first */

	/* agent_input.c. Where the agent's pointer is, and which surface has its
	 * keyboard: never one of a program in which the user's own is. */
	struct wlr_surface *pointer;
	struct wl_listener pointer_destroy;
	/* The one under way, whose button is down on `pointer`, or NULL. */
	const struct tw_agent_request *drag;
	struct wlr_surface *keyboard;
	struct wl_listener keyboard_destroy;
	struct tw_agent_burst bursts[64];
	size_t burst; /* the last one */
	struct xkb_keymap *keymap; /* the user's, as `keys` has looked it up */
	struct tw_agent_key keys[128];
	struct tw_agent_keymap letters;
	xkb_keysym_t letter[TW_AGENT_LETTERS]; /* on it */
	size_t letter_count;

	/* agent_clip.c: what the agent copied, and the program that has it as
	 * its clipboard now in place of the user's. */
	uint32_t input_scope, input_window, copied_scope, selected_scope, lent_scope, deprived_scope;
	struct wlr_data_source *copied;
	const struct wl_client *copied_by; /* NULL: it came from the agent */
	struct wl_listener copied_destroy;
	struct wlr_primary_selection_source *selected;
	const struct wl_client *selected_by;
	struct wl_listener selected_destroy;
	struct wl_list writers; /* tw_paste.link: programs that read what it was given */
	struct wl_client *lent; /* that was told of it last */
	struct wl_listener lent_gone;
	/* The program with the user's keyboard was told of the agent's, this one
	 * or one before it, and not of the user's again. */
	bool deprived;
	struct wl_listener keyboard_focus;
	struct wl_listener selection_set;
	struct wl_listener primary_selection_set;

	/* agent_note.c: what the user does is told, until the timer runs out. */
	bool noting;
	struct wl_event_source *note_timer;
	struct wlr_scene_tree *note_frame; /* around every screen, for as long */
	struct wl_listener note_layout;
	uint32_t note_wrote; /* the window they write in: that is told once */

	/* agent_look.c */
	struct wlr_buffer *outline_colour, *mark_colour, *arrow;
	bool recorded;     /* a screen is, as last looked at */
	bool out_of_sight; /* the marks are, as a picture of the screen is taken */
	struct wl_event_source *sight_timer;
	uint32_t observation_epoch;
};

/* A program started for the agent, for as long as its windows are awaited. */
struct tw_agent_start {
	struct wl_list link;
	uint32_t serial;
	unsigned number; /* TW_AGENT_STARTED in its environment */
	char *token;     /* XDG_ACTIVATION_TOKEN there, or NULL */
	uint32_t after;  /* its windows have ids above this one */
	uint32_t workspace;
	int64_t at_ms;
	bool seen; /* a window of it is there */
};

/* A menu that came of the agent's input and was not granted the seat. */
struct tw_agent_menu {
	struct wl_list link;
	struct wlr_xdg_popup *popup;
	struct tw_agent_held *held;
	struct wl_listener destroy;
};

enum tw_agent_kind {
	TW_AGENT_CLICK,
	TW_AGENT_DRAG,
	TW_AGENT_SCROLL,
	TW_AGENT_KEY,
	TW_AGENT_TEXT,
	TW_AGENT_STILL,
	TW_AGENT_PASTE,
	TW_AGENT_SETTLE,
	TW_AGENT_CAPTURE,
	TW_AGENT_OBSERVE,
};

struct tw_agent_revision {
	uint32_t epoch, layout, visual;
};

/* What was asked of a window and is not answered yet. */
struct tw_agent_request {
	struct wl_list link; /* tw_agent_held.requests, the oldest last */
	enum tw_agent_kind kind;
	uint32_t serial, scope;
	bool cancelled; /* the user pressed stop before it was its turn */
	bool if_still;  /* only if the user stayed still */
	bool guard;     /* establish a new baseline when still */
	struct tw_agent_revision observed;
	int64_t since;  /* when its turn came; 0 before */
	int x, y;
	int to_x, to_y; /* also a scroll's notches */
	int width, height;
	uint32_t button, count, modifiers;
	xkb_keysym_t sym;
	char *text; /* or a MIME type */
	size_t at;  /* how much of it is written */
	int fd;     /* -1: none */
	uint32_t size;
	uint32_t to_width, to_height;
	uint32_t quiet, first, limit;
	/* A drag: how many steps are done, and whether the program made a drag
	 * and drop of it. */
	int step, steps;
	bool dropped;
	double sx, sy; /* where on the surface it began */
};

/* A window the agent works in. */
struct tw_agent_held {
	struct wl_list link; /* tw_agent.held */
	struct tw_agent *agent;
	struct wl_resource *resource;
	struct tw_window *window; /* NULL once it is gone */
	struct wl_client *client; /* whose window it is */
	bool x11; /* one of the X11 programs, which are one client all together */
	struct wl_list requests;
	struct wl_event_source *timer; /* looks at the oldest request again */
	bool running;

	int64_t sent_ms;  /* when input was last sent to it; 0: never */
	int64_t typed_ms; /* when the user last typed in it, */
	int64_t program_typed_ms; /* in any window of the program, */
	int64_t program_acted_ms; /* did something there that may open a window */
	bool came;      /* they did any of it in this window since `still` was answered */
	bool next_if_still;
	struct tw_agent_revision next_observed;

	struct wl_list watches; /* tw_agent_watch.link */
	bool drawn;             /* anew since the last input */
	int64_t drawn_ms;
	struct tw_agent_revision observation;
	uint32_t notify_serial, input_scope;
	struct wl_event_source *notify_idle;
	uint32_t commits, damage;
	int64_t changed_ms;
	struct wlr_box observed_geometry;
	int observed_surface_width, observed_surface_height;
	int width, height; /* as last said, like what follows */
	uint32_t scale;
	uint32_t menu_count;
	struct wlr_box reach;
	struct wl_event_source *frames; /* frame callbacks while it is not seen */
	bool frames_due;
	/* It is waited for until it has stood still for so many ms, since then. */
	uint32_t wait_quiet;
	int64_t wait_ms;
	struct wl_event_source *wait_timer;
	bool only_waited; /* and nothing else was asked of it since */

	/* What the user sees of it: NULL while there is nothing to see. */
	struct wlr_scene_tree *marks;
	struct tw_agent_mark {
		struct wlr_scene_buffer *edges[4];
		struct wlr_box box;
	} outline, mark[TW_AGENT_MARKS];
	struct wlr_scene_buffer *arrow;
	int arrow_x, arrow_y;
	bool arrow_put;
};

/* agent.c */
void agent_done(struct tw_agent_held *held, const struct tw_agent_request *request,
	uint32_t status);
void agent_changed(struct tw_agent_held *held);
/* The menu a surface is part of, if it is one the agent opened. */
struct tw_agent_menu *agent_menu_of(struct tw_agent *agent, struct wlr_surface *surface);
bool agent_menus_open(const struct tw_agent *agent, const struct wl_client *client);
/* Has a program close the menus the agent opened in it. */
void agent_menus_close(struct tw_agent *agent, const struct wl_client *client);

/* agent_input.c */
/* Does the next part of a request that sends something. 0 if it is answered,
 * else in how many ms to look again. */
int agent_input(struct tw_agent_held *held, struct tw_agent_request *request);
/* Before a key and a click of the user's that closed a menu of the agent's. */
void agent_keyboard_again(struct tw_agent *agent, uint32_t keycode);
void agent_pointer_again(struct tw_agent *agent);
/* Lets go of everything: button, pointer and keyboard. */
void agent_let_go(struct tw_agent *agent);
/* Whom the agent's event with this serial was sent to; NULL: it was none. */
uint32_t agent_serial_scope(const struct tw_agent *agent, uint32_t serial);
uint32_t agent_serial_window(const struct tw_agent *agent, uint32_t serial);
const struct wl_client *agent_serial(const struct tw_agent *agent, uint32_t serial);
void agent_input_finish(struct tw_agent *agent);

/* agent_clip.c */
bool agent_paste(struct tw_agent_held *held, struct tw_agent_request *request);
void agent_clip_init(struct tw_agent *agent);
/* Gives a program the agent's clipboard, for input that may paste. */
/* The program is not to paste a copy of the user's that it has itself: toolkits
 * do not look at what they are offered then. In how many ms to look again;
 * 0: good; -1: it cannot be kept from it. */
int agent_clip_ready(struct tw_agent_held *held, const struct tw_agent_request *request);
void agent_clip_lend(struct tw_agent *agent, struct wlr_seat_client *client);
/* The user is about to work in that program: it has their clipboard again. */
void agent_clip_return(struct tw_agent *agent, struct wl_client *client);
void agent_clip_finish(struct tw_agent *agent);

/* agent_look.c */
bool agent_look_begin(struct tw_agent_held *held);
void agent_observe_layout(struct tw_agent_held *held);
void agent_look_end(struct tw_agent_held *held);
void agent_observe_tree(struct tw_agent_held *held);
void agent_look_finish(struct tw_agent *agent);
/* Input is about to be sent: what is drawn from here on comes of it. */
void agent_look_anew(struct tw_agent_held *held);
/* A window of the program came of the agent's input: it counts, for as long. */
void agent_look_also(struct tw_agent_held *held, struct tw_window *window);
int agent_settle(struct tw_agent_held *held, struct tw_agent_request *request);
uint32_t agent_capture(struct tw_agent_held *held, const struct tw_agent_request *request);
void agent_mark(struct tw_agent_held *held, uint32_t number, const struct wlr_box *box);
/* Shows the user where the agent's pointer is, in the window's pixels. */
void agent_arrow(struct tw_agent_held *held, int x, int y);
void agent_wait(struct tw_agent_held *held, uint32_t quiet);
void agent_wait_reset(struct tw_agent_held *held);
void agent_quiet(struct tw_agent_held *held);
/* Something else is asked of a window that was only waited for. */
void agent_works(struct tw_agent_held *held);

/* agent_note.c */
void agent_note(struct tw_agent *agent, uint32_t seconds);
void agent_note_end(struct tw_agent *agent, uint32_t why);
/* A key and a click of the user's, before they reach the window. */
void agent_note_key(struct tw_agent *agent, struct wlr_keyboard *keyboard, xkb_keysym_t sym,
	const struct wlr_surface *focus);
void agent_note_button(struct tw_agent *agent, struct wlr_surface *under, uint32_t button);
/* The window the user speaks to the agent in. */
bool agent_window_own(const struct tw_window *window);

#endif

#ifndef TW_H
#define TW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/util/box.h>
#include <xkbcommon/xkbcommon.h>

#include "layout.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

/* Modifier placeholder for bindings: Super on hardware, Alt when nested. */
#define TW_MOD (1u << 31)

/* Mod+1 .. Mod+9 */
#define TW_WORKSPACES 9
/* A tenth workspace of each monitor, the scratchpad: out of the numbering and
 * of the overview, reached by its own key (strip.c). Rules name it 10. */
#define TW_SCRATCH TW_WORKSPACES
#define TW_SLOTS (TW_WORKSPACES + 1)

/* In an output rule: let tw place the output, to the right of the others. */
#define TW_AUTO INT32_MIN

/* Where a pinned window is kept (tw_rule.pin): on every workspace of its
 * monitor, in this corner. */
enum tw_pin {
	TW_PIN_NONE,
	TW_PIN_TOP_LEFT,
	TW_PIN_TOP_RIGHT,
	TW_PIN_BOTTOM_LEFT,
	TW_PIN_BOTTOM_RIGHT,
};

struct tw_agent;
struct tw_agent_held;
struct tw_clipboard;
struct tw_column;
struct tw_desk;
struct tw_layer_surface;
struct tw_lock;
struct tw_overview_node;
struct tw_power;
struct tw_server;
struct tw_window;
struct tw_x11;
struct wlr_data_source;
struct wlr_keyboard;
struct wlr_output;
struct wlr_pointer_constraint_v1;
struct wlr_primary_selection_source;
struct wlr_surface;
struct wlr_xdg_activation_token_v1;
struct wlr_xdg_popup;
struct wlr_xdg_toplevel;
struct wlr_xdg_toplevel_decoration_v1;

/* What the open windows want of the graphics card (graphics.c), and which of
 * graphics_commands (config.h) says so. */
enum tw_graphics {
	TW_GRAPHICS_FREE,   /* nothing: other programs may fill it */
	TW_GRAPHICS_SHARED, /* a program that needs some is open: room beside it is fine */
	TW_GRAPHICS_TAKEN,  /* a game runs: all of it */
	TW_GRAPHICS_STATES,
};

/*
 * A command for each state something can be in, such as the power cable or
 * the screen: commands[1] for when it is in, say, and commands[0] for when it
 * is not (main.c). One runs at a time, as a child tw watches through a pidfd:
 * two started at once would race, and the one that lost could be the one
 * for the state that holds. When one exits and the state has changed since,
 * the command for the state now runs.
 */
struct tw_runner {
	struct tw_server *server;
	int (*state)(const struct tw_server *server); /* which of the commands */
	const char *commands[TW_GRAPHICS_STATES];
	pid_t pid;
	struct wl_event_source *exit; /* while a command runs */
	int ran;                      /* the state the running command is for */
};

/* One scrolling strip, one of a monitor's nine (tw_desk). It is on screen
 * while that monitor's output shows it. */
struct tw_workspace {
	struct tw_desk *desk;
	struct wl_list columns;  /* tw_column.link; the strip, left to right */
	struct wl_list floating; /* tw_window.link; dialogs, topmost first */
	/* Both are remembered while the workspace is hidden. */
	struct tw_window *focused; /* gets the keyboard; tiled or floating */
	struct tw_window *tiled;   /* last focused tiled window; the strip scrolls to it */

	/* view_x is the strip coordinate that belongs at the left edge of the
	 * output. view_pos is where the view is drawn right now: it trails
	 * view_x while animating and leads it during a touchpad swipe. */
	int view_x;
	double view_pos;
	double view_velocity; /* pixels per second */
	bool swiping;
	uint32_t swipe_time_msec; /* of the last swipe event, to measure speed */
	bool asleep; /* hidden, with no moving, captured or held window */
	bool on_output; /* an output showed it when it was last arranged */
	/* Columns slide to their places (strip.c, slide_ms): `placed` is set once
	 * the columns' places have been measured on an output, and while `sliding`
	 * their offsets (tw_column.off_x, cut) shrink to nothing over slide_ms
	 * from slide_start_ms. */
	bool placed;
	bool sliding;
	int64_t slide_start_ms;
	/* On its way out of sight (tw_desk.motion): where to, as an offset down
	 * from where it is when it is shown. */
	bool leaving;
	int out;
};

/*
 * A monitor's nine workspaces. Made the first time the monitor is seen and
 * kept until tw exits, so that it finds them again when it comes back: a desk
 * is known by the name the monitor gives itself (make, model, serial), else
 * by its connector. A desk with no output is out of sight: its monitor is
 * unplugged or behind a closed lid, or it is the spare that windows open on
 * before any output is there. After a while its windows go to the focused
 * monitor (strip.c), each remembering it (tw_window.home) to go back.
 */
struct tw_desk {
	struct wl_list link; /* tw_server.desks */
	char *name;          /* NULL for the spare */
	struct tw_output *output; /* NULL while out of sight */
	struct tw_workspace *pins_at; /* where pinned dialogs were last collected */
	size_t shown;        /* index of the workspace its output shows */
	size_t previous;     /* the one it showed before, for going back */
	/* Where the focus went when the output went with it, or NULL: the
	 * focus comes back if it is still there when the monitor does. */
	struct tw_workspace *focus_fell;
	/* What it showed when the overview opened, for Escape to go back to. */
	size_t overview_shown, overview_previous;
	int overview_view_x;
	/*
	 * A workspace sliding in as another slides out, or the overview's windows
	 * on their way to their cards or back (strip.c, "Motion"). It is only what
	 * is drawn: everything is already where it is going to be. `left` is how
	 * much of the way there still is, from 1 to 0, which is at rest; stepped
	 * once per frame of the output. `travel`: how far the workspaces go.
	 * `shade` is how much of the overview's dim is drawn, and `shade_away` how
	 * far that was from where it is going.
	 */
	struct {
		double left;
		int64_t start_ms;
		int ms;
		int travel;
		double shade, shade_away;
	} motion;
	/* What was on the screen when it was last arranged, for a motion to begin
	 * from; nothing, unless `drawn`. */
	bool drawn, drawn_overview;
	size_t drawn_shown;
	struct tw_workspace workspaces[TW_SLOTS]; /* the last is the scratchpad */
};

struct tw_output {
	struct wl_list link; /* tw_server.outputs */
	struct tw_server *server;
	struct wlr_output *wlr_output;
	struct wlr_box usable; /* layout box minus layer-shell exclusive zones */
	/* Its monitor's workspaces, one of which it shows; NULL while out of use
	 * (strip_output_enter(), strip_output_leave()). */
	struct tw_desk *desk;
	/* That workspace's view is gliding toward view_x, or its desk is in
	 * motion. Stepped once per frame of this output, which is also what stops
	 * it: no frame, no work. */
	bool animating;
	int64_t animation_last_ms;
	/* The lock curtain has been on this output's screen since the session
	 * was locked: a frame committed after lock_seq has been presented. */
	bool curtain_shown;
	uint32_t lock_seq;
	/* The laptop's own screen (eDP, LVDS, DSI), and while that is true,
	 * whether it is out of use: off and out of the layout, because the lid
	 * is closed and another output is there. */
	bool builtin;
	bool lid_off;
	/* What the monitors tool chose for it (output management, output.c),
	 * kept until it is unplugged; until then machines.h decides. `off`:
	 * turned off, out of use as behind a closed lid. */
	struct {
		bool off;
		struct wlr_output_mode *mode; /* NULL: its preferred one */
		float scale;                  /* 0: machines.h's */
		bool placed;
		int x, y;
	} chosen;
	/* The frame cap on battery (battery_idle_fps): when the last frame was
	 * shown, and the timer that shows a held-back one when its turn comes.
	 * frame_held while that timer is set. */
	int64_t last_frame_ms;
	struct wl_event_source *frame_timer; /* NULL: never capped */
	bool frame_held;
	/* The display refused to turn the variable refresh rate on or off for
	 * the fullscreen window coming or going; not asked again until that
	 * changes (output_draw()). */
	bool vrr_refused;
	/* Asked to show HDR (hdr.c); whether it does is in
	 * wlr_output->image_description. */
	bool hdr;
	/* The dim behind the overview's windows, made the first time it is
	 * needed (strip.c) and freed when the overview closes; NULL until
	 * then, and again after. */
	struct wlr_scene_rect *overview_backdrop;
	struct wl_listener frame;
	struct wl_listener present;
	struct wl_listener request_state;
	struct wl_listener destroy;
};

/*
 * One window. Where it is (link, workspace, column) and whether it is
 * fullscreen (fullscreen, float_after_fullscreen) are strip.c's to change;
 * the rest is window.c's, which carries them out.
 *
 * Its scene_tree lives under server->window_tree,
 * or fullscreen_tree while fullscreen, or float_tree while floating:
 *
 *   scene_tree          positioned at the window; node.data = window
 *   └── surface_tree    the client's surfaces, clipped to the window's box
 *                       while tiled; a dialog's are not clipped
 *
 * Its menus are drawn above every window, dialog and bar, so popup_tree
 * lives under server->popup_tree and follows scene_tree's position and
 * visibility:
 *
 *   popup_tree          the client's popups, unclipped; node.data = window
 *
 * xdg_surface.data points at the tree its popups attach to: popup_tree for a
 * toplevel, the popup's own tree for a popup. It is NULL once that tree is
 * gone, and for a popup once the popup is.
 */
struct tw_window {
	/* tw_column.windows, or tw_workspace.floating; valid only while mapped. */
	struct wl_list link;
	struct tw_server *server;
	uint32_t id; /* tw_windows_v1 names it by this; never another's */
	struct tw_workspace *workspace; /* NULL unless mapped */
	/* The desk it was taken from when that monitor went away, to go back
	 * to when it returns; NULL if it is where it belongs, or was moved by
	 * the user since. */
	struct tw_desk *home;
	struct tw_column *column;       /* NULL unless mapped and tiled; strip.c's */
	const struct tw_rule *rule;     /* the one its first commit matched, or NULL */
	struct wlr_xdg_toplevel *xdg_toplevel;
	struct wlr_xdg_toplevel_decoration_v1 *decoration; /* NULL if none */

	struct wlr_scene_tree *scene_tree;
	struct wlr_scene_tree *surface_tree;
	struct wlr_scene_tree *popup_tree;

	bool own_game; /* of a game somebody is making (graphics.c), from its first commit on */
	bool mapped;
	bool floating;   /* a dialog: centred, sized by the client, not in the strip */
	bool fullscreen; /* covers the whole output; alone in its column */
	/* A window of a fixed size (a game) floats, but is in the strip while
	 * fullscreen: it floats again when it leaves fullscreen. */
	bool float_after_fullscreen;
	/* Kept in a corner of whichever workspace its monitor shows, while it
	 * floats: from its rule, and changed by dropping it in another corner. */
	enum tw_pin pin;
	/* It asked for the focus and did not get it: when, in the order they
	 * asked (tw_server.urgent_count); 0 if not, or once it has the focus. */
	uint32_t urgent;

	/* The last state sent to the client or the scene, so that re-arranging
	 * an unchanged strip sends no configure and causes no damage. */
	int width, height;
	/* The size a dialog larger than the screen was asked to take, once. */
	int fit_width, fit_height;
	bool suspended;
	bool fullscreen_applied;
	struct wlr_box clip;
	/*
	 * Where it is and where it is drawn (window.c). `to` is its place: in the
	 * strip, in the overview its card, and for one that is leaving, somewhere
	 * out of sight. While its desk is in motion it is drawn `away` from there,
	 * less and less (`drifting`), or, before it is placed for the first time
	 * in a motion, sets off from `start` (`departs`). `seen`: it is on screen
	 * where it is; one that is only drawn because it is leaving is not.
	 */
	bool seen, drifting, departs;
	struct tw_spot to, away, start;
	struct tw_spot drawn;     /* where it is drawn now, on: */
	struct tw_desk *drawn_on; /* NULL while it is not drawn */
	/* The part of it on its monitor while it drifts beside another one, in
	 * its own pixels; -1 wide: all of it, no other monitor is near. */
	struct wlr_box trim;
	/* How much of the window's left and right side is cut off, because it
	 * sticks out of its output toward a neighbouring one. */
	int cut_left, cut_right;
	/* The same from below (a window uncovered from its top as it joins a
	 * stack), and where it was last placed in its column, to slide from
	 * (strip.c, workspace_slide()). */
	int cut_bottom;
	bool slid;
	int slide_y, slide_h, slide_off_y, slide_cut_y;

	/* The overview (window.c): the card it has while it is open, and the
	 * zoom of that. `scaled`: it is drawn at another size than its own, which
	 * it also is on the way back from its card; with the nodes whose positions
	 * and buffers were scaled so they can be put back, and its place in
	 * server->scaled. */
	bool overviewed;
	bool scaled;
	/* Being carried between workspaces in the overview, it is drawn above
	 * the other cards until it is let go. */
	bool overview_raised;
	struct wlr_box overview_box;
	double overview_zoom;
	struct wl_list overview_nodes; /* tw_overview_node.link */
	struct wl_list overview_link;  /* tw_server.scaled */
	/* The shade over it while another window is selected; NULL if not. */
	struct wlr_scene_rect *overview_dim;

	/* Its entry in the list of windows other programs see, which a screen
	 * recorder offers to choose from (ext-foreign-toplevel-list); NULL
	 * unless mapped. */
	struct wlr_ext_foreign_toplevel_handle_v1 *handle;
	/* Window capture (window.c): a scene of its own holding only this
	 * window, made at the first request to record it and gone when it
	 * unmaps; NULL until then. `captures` counts the recordings under way:
	 * while there are any, the window is not suspended, even off screen. */
	struct wlr_scene *capture_scene;
	struct wlr_ext_image_capture_source_v1 *capture_source;
	struct wl_list capture_link; /* server->captured, while capture_scene != NULL */
	int captures;

	/* The agent (agent.c): it works in this window; NULL if not. */
	struct tw_agent_held *held;
	/*
	 * The window came of the agent's doing and not of the user's: known as
	 * it makes its first commit, before it is placed. While `agents` it is
	 * where that put it, without the focus: beside another window, as long as
	 * there is one by that id, or on a workspace, 1 to 9, or 0 for the active
	 * one. Once it has the focus it is a window like any other.
	 */
	struct tw_opening {
		bool agents;
		uint32_t beside;
		uint32_t workspace;
		uint32_t holder;  /* the id of the window whose agent is told; 0: none */
		unsigned started; /* the program tw started for the agent; 0: none */
	} opening;

	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wl_listener request_maximize;
	struct wl_listener request_fullscreen;
	struct wl_listener set_parent;
	struct wl_listener set_title;
	struct wl_listener set_app_id;
	/* Linked only while decoration != NULL. */
	struct wl_listener decoration_request_mode;
	struct wl_listener decoration_destroy;
};

/*
 * Everything tw has, one instance. Grouped by the file that owns each part,
 * in the order main() sets them up; a field another file reads is described
 * where it is declared.
 */
struct tw_server {
	struct wl_display *display;
	struct wl_event_loop *loop;
	const struct tw_machine *machine; /* never NULL */
	struct wl_event_source *sigint, *sigterm;

	struct wlr_backend *backend;
	/* NULL when nested or headless, and once lost: seatd or logind gone.
	 * Losing it takes every screen and keyboard with it, so tw exits. */
	struct wlr_session *session;
	struct wl_listener session_destroy;
	struct wlr_renderer *renderer;   /* replaced when the GPU is reset, and for HDR */
	struct wlr_allocator *allocator; /* likewise */
	struct wlr_compositor *compositor;
	struct wlr_linux_dmabuf_v1 *linux_dmabuf; /* NULL with the software renderer */
	/* Screen and window capture (grim, xdg-desktop-portal-wlr). */
	struct wlr_ext_image_copy_capture_manager_v1 *image_copy_capture;
	struct wlr_screencopy_manager_v1 *screencopy;

	/* output.c */
	struct wlr_output_layout *output_layout;
	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;
	/* Stacking order, bottom to top: layer_trees[background], [bottom],
	 * overview_tree, window_tree, layer_trees[top], fullscreen_tree,
	 * float_tree, popup_tree, layer_trees[overlay], lock_tree,
	 * drag_icon_tree, dim_tree. */
	struct wlr_scene_tree *layer_trees[4]; /* by zwlr_layer_shell_v1_layer */
	/* The overview's dim, above the wallpaper and bottom layers and below
	 * every window (strip.c). */
	struct wlr_scene_tree *overview_tree;
	struct wlr_scene_tree *window_tree;
	struct wlr_scene_tree *fullscreen_tree;
	struct wlr_scene_tree *float_tree;
	/* Menus, above every window: the windows' own, and those of layer
	 * surfaces below the overlay layer (layer.c). */
	struct wlr_scene_tree *popup_tree;
	struct wlr_scene_tree *lock_tree; /* enabled only while locked */
	struct wlr_scene_tree *drag_icon_tree; /* at the cursor; what a drag shows */
	struct wl_list outputs; /* tw_output.link, in the order they appeared */
	struct tw_lid lid; /* the laptop's lid, as outputs_lid() last saw it */
	struct wl_listener new_output;
	struct wl_listener layout_change;
	struct wl_listener renderer_lost;
	/* What a fullscreen window asks of the display, and what a window says
	 * it shows (frame_capped()). */
	struct wlr_tearing_control_manager_v1 *tearing_control;
	struct wlr_content_type_manager_v1 *content_type;
	/* The monitors tool's protocol (wlr-output-management), and the idle
	 * callback that has it restore what it saved once the outputs changed. */
	struct wlr_output_manager_v1 *output_manager;
	struct wl_listener output_apply;
	struct wl_listener output_test;
	struct wl_event_source *monitors_restore;
	bool started; /* the socket is up: programs can be started */
	/* Idle: a new renderer takes over after a GPU reset. */
	struct wl_event_source *renderer_restart;

	/* hdr.c: a monitor shows HDR, and the renderer is the Vulkan one for it;
	 * the idle callback that sees to both; what programs name their colours
	 * through, NULL until the first time and hidden from them while off. */
	bool hdr;
	struct wl_event_source *hdr_due;
	struct wlr_color_manager_v1 *color_manager;

	/* layer.c */
	struct wlr_layer_shell_v1 *layer_shell;
	struct wl_list layer_surfaces; /* tw_layer_surface.link, newest first */
	struct tw_layer_surface *keyboard_layer; /* holds the keyboard, or NULL */
	struct wl_listener new_layer_surface;

	/* window.c */
	struct wlr_xdg_shell *xdg_shell;
	struct wlr_xdg_decoration_manager_v1 *decoration_manager;
	struct wlr_xdg_activation_v1 *activation;
	struct wlr_ext_foreign_toplevel_list_v1 *toplevel_list;
	struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1 *toplevel_capture;
	struct wl_list captured; /* tw_window.capture_link */
	int recordings;          /* of an output, through ext-image-copy-capture */
	struct wl_global *windows; /* tw_windows_v1 (window.c) */
	struct wl_list window_listers; /* its resources, one per client that bound it */
	/* main.c: commands of action_set_level() that are watched. */
	struct tw_level {
		struct tw_server *server;
		pid_t pid;
		struct wl_event_source *exit; /* NULL: the place is free */
	} levels[4];
	uint32_t window_ids;       /* the last window id given out */
	uint32_t urgent_count;     /* the last tw_window.urgent given out */
	struct wl_listener new_capture_request;
	struct wl_listener new_capture_session;
	struct wl_listener new_toplevel;
	struct wl_listener new_popup;
	struct wl_listener new_decoration;
	struct wl_listener request_activate;
	struct wl_listener new_token;

	/* strip.c */
	struct wl_list desks; /* tw_desk.link; the spare first */
	struct tw_desk spare;
	/* The workspace with the focus, never NULL, always the one its desk
	 * shows. Its desk's output is the focused output: new windows open
	 * there. */
	struct tw_workspace *active;
	/* Runs out monitor_wait_seconds after the screens are on with a desk
	 * out of sight that has windows (strip.c); disarmed otherwise. */
	struct wl_event_source *desk_timer;
	bool desk_timer_armed;
	int monitor_wait_ms; /* monitor_wait_seconds, or -m; 0 does not wait */
	struct tw_window *focused; /* the window whose client is told it is active */
	struct tw_window *previous; /* the one before it, or NULL; for going back */

	/* The overview is one state for every monitor: each shows its own
	 * desk's workspaces, one row each. It opens and closes at once, whatever
	 * is still being drawn of that (tw_desk.motion); the rest is the
	 * pointer's business (below). */
	bool overview_open;
	/* The monitor and window that had the focus when it opened, for Escape;
	 * the window is NULL if there was none or it has since closed. */
	struct tw_desk *overview_return_desk;
	struct tw_window *overview_return_window;
	int motion_ms; /* -a: how long every slide and zoom takes; -1: as config.h has it */
	/* The pointer was in a hot corner on the last movement, so entering it
	 * toggles once and not on every event. */
	bool pointer_in_hot_corner;
	/* A left press was taken by the overview: the window it was on (NULL on
	 * the backdrop), and whether the pointer has since carried it. A press
	 * that did not turn into a drag selects and closes on release. */
	bool overview_pressed;
	struct tw_window *overview_press_window;
	double overview_press_x, overview_press_y;
	/* The window whose column is being carried between workspaces, and the
	 * pointer position the cards were last moved to. */
	struct tw_window *overview_drag;
	int overview_drag_last_x, overview_drag_last_y;
	/* The last plain-wheel step, and the accumulated touchpad movement, so
	 * one gesture is one workspace step. */
	uint32_t overview_scroll_ms;
	double overview_scroll_sum[2];
	bool overview_scroll_wheel; /* which of the two the sum is of */
	/* Every window drawn at another size than its own (window.c). */
	struct wl_list scaled; /* tw_window.overview_link */
	/* The frame around the selected window, or around the empty row that is
	 * selected: top, bottom, left, right. NULL while the overview is closed
	 * (strip.c, overview_mark()). */
	struct wlr_scene_tree *overview_outline;
	struct wlr_scene_rect *overview_edges[4];
	/* A key an overview toggle was pressed with: its repeats are swallowed
	 * until it comes up, so holding O does not toggle and holding Return
	 * does not type into the window that gets the keyboard back. */
	uint32_t no_repeat_key;

	/* input.c */
	struct wlr_seat *seat;
	struct wlr_cursor *cursor;
	struct wlr_xcursor_manager *cursor_manager;
	struct xkb_keymap *keymap; /* every keyboard's but the virtual ones; NULL if none compiles */
	struct wl_list keyboards;  /* tw_keyboard.link */
	/* The seat's while there is no other: it always has one, so whoever is
	 * told of a key or a modifier has a keymap to read it by. */
	struct wlr_keyboard no_keyboard;
	struct wlr_virtual_keyboard_manager_v1 *virtual_keyboard_manager;
	struct wlr_cursor_shape_manager_v1 *cursor_shape_manager;
	struct wlr_primary_selection_v1_device_manager *primary_selection_manager;
	struct wlr_pointer_gestures_v1 *pointer_gestures;
	struct wlr_virtual_pointer_manager_v1 *virtual_pointer_manager;
	struct wlr_relative_pointer_manager_v1 *relative_pointer_manager;
	struct wlr_pointer_constraints_v1 *pointer_constraints;
	/* The pointer lock or confinement in force, or NULL. */
	struct wlr_pointer_constraint_v1 *active_constraint;
	/* What the pointer looks like, kept for when it comes back after being
	 * hidden: a client's surface and its hotspot, else a theme cursor by
	 * name, else nothing. The listener is linked only while there is a
	 * surface. */
	struct wlr_surface *cursor_surface;
	int cursor_hotspot_x, cursor_hotspot_y;
	const char *cursor_name;
	struct wl_listener cursor_surface_destroy;
	/* Hidden while typing and after a while without the pointer moving
	 * (hide_cursor_*); the timer is armed only while the pointer is shown
	 * and its delay is not out (`cursor_timer_armed`). */
	bool cursor_hidden;
	struct wl_event_source *cursor_timer;
	bool cursor_timer_armed;
	int64_t pointer_ms; /* when the pointer last did anything */
	int buttons_down;   /* mouse buttons held, whoever took them */
	int hide_cursor_ms; /* 0 never hides it for being still */
	/* A program holding the keyboard for itself (a virtual machine): while
	 * its surface has the keyboard no binding runs but the one that turns the
	 * holding off, or on again (input.c). */
	struct wlr_keyboard_shortcuts_inhibit_manager_v1 *shortcuts_inhibit_manager;
	struct wl_listener new_shortcuts_inhibitor;
	bool shortcuts_inhibited;
	/* A touchpad swipe tw is handling itself rather than passing on. */
	bool swipe_ours;
	enum tw_swipe_axis {
		TW_SWIPE_UNDECIDED,
		TW_SWIPE_SIDEWAYS, /* drags the strip */
		TW_SWIPE_VERTICAL, /* switches workspace */
	} swipe_axis;
	double swipe_dx, swipe_dy;
	/* The mouse carries something until `moving_button` comes up: with Mod
	 * and the left button a window, `moved`, NULL once it has gone
	 * (strip_remove()); with Mod and the middle button the strip
	 * (`moving_strip`). */
	bool moving;
	bool moving_strip;
	uint32_t moving_button;
	struct tw_window *moved;
	/* Mouse buttons whose press was tw's, so their release is too, by
	 * evdev code from BTN_MOUSE on. mod_button's bit is set while it is
	 * held. */
	uint32_t buttons_taken;
	/* Wheel movement towards the next step of a scroll binding, in 120ths
	 * of a notch, vertical and horizontal; and the binding that last ran,
	 * with when, for its cooldown. */
	int32_t scroll_sum[2];
	const struct tw_scroll_binding *scroll_last;
	uint32_t scroll_last_msec;
	/* The window under the pointer when it last moved or was given to what
	 * is under it, NULL over none or once that window has gone
	 * (strip_remove()). Focus follows the mouse only onto another one. */
	struct tw_window *hovered;
	uint32_t mod; /* what TW_MOD resolves to */
	struct wl_listener new_input;
	struct wl_listener new_virtual_keyboard;
	struct wl_listener new_virtual_pointer;
	struct wl_listener new_constraint;
	struct wl_listener request_set_shape;
	struct wl_listener request_set_primary_selection;
	struct wl_listener cursor_motion;
	struct wl_listener cursor_motion_absolute;
	struct wl_listener cursor_button;
	struct wl_listener cursor_axis;
	struct wl_listener cursor_frame;
	struct wl_listener swipe_begin;
	struct wl_listener swipe_update;
	struct wl_listener swipe_end;
	struct wl_listener pinch_begin;
	struct wl_listener pinch_update;
	struct wl_listener pinch_end;
	struct wl_listener hold_begin;
	struct wl_listener hold_end;
	struct wl_listener request_set_cursor;
	struct wl_listener pointer_focus_change;
	struct wl_listener request_set_selection;
	struct wl_listener request_start_drag;
	struct wl_listener start_drag;
	struct wl_listener drag_destroy; /* of the drag under way; linked only then */

	/* clipboard.c */
	struct tw_clipboard *clipboard; /* NULL when copies are not kept */

	/* idle.c */
	struct wlr_idle_notifier_v1 *idle_notifier;
	struct wlr_idle_inhibit_manager_v1 *idle_inhibit_manager;
	struct wl_listener new_idle_inhibitor;
	struct wl_listener session_active; /* only with a session */
	struct wl_event_source *idle_timer;
	int dim_after_ms;     /* 0 never dims */
	bool dimmed;
	struct wlr_scene_tree *dim_tree; /* the shade over OLED screens; only while dimmed */
	int blank_after_ms;   /* 0 never blanks */
	int lock_after_ms;    /* 0 never locks by itself */
	int64_t last_activity_ms;
	int64_t woken_ms; /* when a notification last turned the screen on */
	int64_t lit_check_ms; /* when input last looked for an output left dark */
	bool blanked; /* outputs are powered off */
	struct tw_runner screen_commands; /* screen_off_command, screen_on_command */
	/* A visible surface asked to keep the screen on, or a visible window is
	 * fullscreen. */
	bool idle_inhibited;
	int sleep_after_ms;  /* 0 never sends the machine to sleep */
	pid_t sleeper;       /* sleep_command, while `sleeper_exit` is set */
	struct wl_event_source *sleeper_exit;
	bool sleep_failed;   /* it could not: not tried again before the next input */

	/* graphics.c */
	enum tw_graphics graphics; /* what the open windows want of the graphics card */
	struct tw_runner graphics_commands;
	char *home;     /* the home directory, with no links in it; NULL if there is none */
	int own_games;  /* how many windows are of a game somebody is making */

	/* lock.c */
	struct wlr_session_lock_manager_v1 *lock_manager;
	struct wlr_scene_rect *lock_background;
	struct wl_listener new_lock;
	bool locked;
	/* The client holding the lock. NULL while locked means there is none:
	 * it died, or tw locked by itself and the locker has not arrived yet. */
	struct tw_lock *lock;
	/* When tw last tried to start the locker (it may not be installed); 0 if
	 * never. */
	int64_t locker_started_ms;

	/* power.c */
	/* NULL without a battery, or when tw does not run the machine (no
	 * session). */
	struct tw_power *power;
	bool on_battery; /* nothing but its battery supplies the machine */

	/* x11.c */
	struct tw_x11 *x11; /* NULL when X11 support is off */
	int x11_idle_ms;    /* 0 never stops the X11 helper */

	/* agent.c */
	struct tw_agent *agent; /* NULL unless a tw-agent is connected */
};

/* An output in use is in the layout and holds its monitor's desk: one
 * neither behind a closed lid nor turned off with the monitors tool. */
static inline bool output_in_use(const struct tw_output *output) {
	return !output->lid_off && !output->chosen.off;
}

/* The position of a workspace on its desk: 0 for Mod+1. */
static inline size_t workspace_index(const struct tw_workspace *workspace) {
	return (size_t)(workspace - workspace->desk->workspaces);
}

/* The workspace an output shows, or NULL while it is out of use. */
static inline struct tw_workspace *output_workspace(const struct tw_output *output) {
	return output->desk != NULL ? &output->desk->workspaces[output->desk->shown] : NULL;
}

/* The desk's monitor, even when another workspace is shown. */
static inline struct tw_output *window_output(const struct tw_window *window) {
	return window->workspace->desk->output;
}

/* Nested sessions leave the host alone. Tests supply their own hardware. */
static inline bool machine_managed(const struct tw_server *server) {
	return server->session != NULL || getenv("TW_SYS") != NULL;
}

/* Nothing is on screen while the outputs are off or the session is locked. */
static inline bool screen_on(const struct tw_server *server) {
	return !server->blanked && !server->locked;
}

/* For action_raise_or_spawn: a window of this program (by app_id), else the
 * command that starts it. */
struct tw_raise {
	const char *app_id;
	const char *command;
};

union tw_arg {
	int i;
	const char *s;
	const struct tw_raise *raise;
};

typedef void (*tw_action)(struct tw_server *server, const union tw_arg *arg);

struct tw_binding {
	uint32_t mods;
	xkb_keysym_t sym; /* unshifted keysym, e.g. XKB_KEY_h even with Shift */
	tw_action action;
	union tw_arg arg;
};

/* A mouse button: its press runs the action, on what is under the pointer. */
struct tw_button_binding {
	uint32_t mods;
	uint32_t button; /* evdev code: BTN_LEFT, BTN_SIDE, BTN_MOUSE + 5 */
	tw_action action;
	union tw_arg arg;
};

/* The wheel, or the wheel tilted: the action runs once a notch, and not
 * again until cooldown_ms after it last ran. */
enum tw_scroll {
	TW_SCROLL_UP,
	TW_SCROLL_DOWN,
	TW_SCROLL_LEFT,
	TW_SCROLL_RIGHT,
};
struct tw_scroll_binding {
	uint32_t mods;
	enum tw_scroll direction;
	tw_action action;
	union tw_arg arg;
	int cooldown_ms;
};

/*
 * What a window is told when it first appears (config.h, `window_rules`): the first
 * rule whose app_id and title match is used. It is looked up once, as the
 * window makes its first commit, so a program that sets its app_id or title
 * only after it has mapped gets none.
 */
struct tw_rule {
	const char *app_id; /* exactly; NULL for any */
	const char *title;  /* a part of it; NULL for any */
	bool floating;      /* a dialog: centred, at the size its program chooses */
	int workspace;      /* 1 to 9, or 10 for the scratchpad; 0 for where it would open */
	const char *output; /* a monitor (as machines.h names one) to open on; NULL for the focused one */
	struct tw_fraction width; /* its column's width; {0, 0} for the usual */
	bool maximized;     /* its column opens as wide as the output */
	bool centered;      /* its column opens centred, as Mod+C would */
	bool unfocused;     /* opens without taking the focus */
	bool inhibit_idle;  /* keeps the screen on while it is on screen */
	enum tw_pin pin;    /* a floating one: kept in this corner of every workspace */
};

struct tw_output_rule {
	const char *name; /* connector name such as "eDP-1" */
	float scale;
	int x, y; /* position in the screen area, or TW_AUTO */
	bool hdr; /* shows HDR as it appears, where it can (hdr.c) */
	bool oled; /* darkened before it goes off (idle.c) */
};

/* What depends on the machine (machines.h); main() picks one by its board. */
#define TW_MACHINE_OUTPUTS 4
struct tw_machine {
	const char *board; /* as the firmware names it; NULL for every other machine */
	int sleep_after_seconds; /* without input; 0 never sends it to sleep */
	struct tw_output_rule outputs[TW_MACHINE_OUTPUTS]; /* the unused have no name */
};

/* main.c */
/* Monotonic clock in milliseconds. */
int64_t now_ms(void);
/* Runs a shell command, detached from tw. */
void spawn(const char *cmd);
/* The same, with these in its environment, up to one with no name: a value, or
 * if that is NULL the number of a file of tw's it is given. */
struct tw_env {
	const char *name;
	const char *value;
	int fd;
};
void spawn_with(const char *cmd, const struct tw_env env[]);
/* In a child of tw, before exec: the signals as a new program expects them,
 * stdin from /dev/null, and no file of tw's left open across exec (a
 * caller that hands one on clears its close-on-exec flag afterwards). */
void child_reset(void);
/* Calls func when the forked child pid exits, through a pidfd: no polling
 * and no SIGCHLD. The caller reaps it then. On failure the child is killed
 * and reaped, and NULL returned. */
struct wl_event_source *child_watch(struct tw_server *server, pid_t pid,
	wl_event_loop_fd_func_t func, void *data);
/*
 * Looks up the program a shell command starts (its first word) on PATH,
 * without running anything. On success `path` holds where it is.
 */
bool program_find(const char *command, char *path, size_t size);
bool program_installed(const char *command);
/* spawn(), unless the command is "" or its program is not installed, which
 * is logged. True if it was started. For the commands in config.h. */
bool spawn_installed(const char *cmd);
/* Runs the runner's command for its state now, unless one is running (that
 * one's exit runs the next) or the command is "" or not installed. */
void runner_run(struct tw_runner *runner);
/* Stops watching a command still running; it finishes on its own. */
void runner_finish(struct tw_runner *runner);
void action_spawn(struct tw_server *server, const union tw_arg *arg);
/* action_spawn() for a command that sets a level (the volume, a backlight):
 * whoever has bound tw_windows_v1 is told when it has ended. */
void action_set_level(struct tw_server *server, const union tw_arg *arg);
void action_quit(struct tw_server *server, const union tw_arg *arg);

/* output.c */
void output_init(struct tw_server *server);
/* Frees what Mesa keeps of its shader compiler, once a new renderer has
 * built its shaders. Nothing for the software renderer. */
void renderer_release_compiler(struct wlr_renderer *renderer);
/* Has everything drawn by the Vulkan renderer, or again by the one tw starts
 * with. False, with nothing changed, if there is none. */
bool renderer_change(struct tw_server *server, bool vulkan);
void output_finish(struct tw_server *server);
/* The output with the focus (the one showing the active workspace), or NULL. */
struct tw_output *output_focused(struct tw_server *server);
/* The oldest output in use, other than `except`; NULL if there is none. */
struct tw_output *output_oldest(struct tw_server *server, struct tw_output *except);
struct tw_output *output_at(struct tw_server *server, double lx, double ly);
/* The nearest output in a direction (enum wlr_direction), or NULL. */
struct tw_output *output_adjacent(struct tw_output *output, int direction);
/* `area` is what windows may use on the output, `full` the whole of it.
 * False if the output is NULL or has no room. */
bool output_boxes(struct tw_output *output, struct wlr_box *area, struct wlr_box *full);
/* Runs monitors_command (config.h), soon and once however many outputs come
 * or go together. Call once programs can be started, and as outputs change. */
void outputs_restore(struct tw_server *server);
/* Puts every output that is on into that mode. Call when on_battery changed. */
void outputs_update_mode(struct tw_server *server);
/* Shows at once every frame the cap on battery is holding back. Call on
 * input. */
void outputs_release_frames(struct tw_server *server);
/*
 * Turns an output on or off. One that comes on takes the mode it should have
 * now, since the power cable may have gone in or out while it was off.
 */
bool output_set_power(struct tw_output *output, bool on);
/* Whether machines.h says that its pixels make their own light. */
bool output_oled(struct tw_output *output);
/*
 * The lid is `closed`: takes the laptop's own screen out of use while another
 * output is there, brings it back otherwise, and locks the session when that
 * screen is left the only one behind the lid. input.c calls it when the lid
 * moves; output.c when an output comes or goes.
 */
void outputs_lid(struct tw_server *server, bool closed);

/* hdr.c */
void hdr_init(void);
void hdr_finish(struct tw_server *server);
/* Whether programs are shown this global now (main.c). */
bool hdr_shows(const struct tw_server *server, const struct wl_global *global);
/* Soon brings the monitors and the renderer to what each output's `hdr` asks.
 * Call when that, or which outputs are on, has changed. */
void hdr_schedule(struct tw_server *server);
/* Gives every window's picture to another renderer, while the one that has
 * them still works. False if one is lost: its client has to draw it again. */
bool textures_carry(struct tw_server *server, struct wlr_renderer *renderer);
/* HDR on or off on the focused monitor. */
void action_hdr(struct tw_server *server, const union tw_arg *arg);

/* layer.c */
void layer_init(struct tw_server *server);
void layer_finish(struct tw_server *server);
/* Configures every layer surface and recomputes each output's usable area. */
void layers_arrange(struct tw_server *server);
/* Closes the layer surfaces of an output that is going away or leaving the
 * layout. */
void layers_output_destroyed(struct tw_server *server, struct wlr_output *output);
/* Surface of the layer that holds the keyboard, or NULL. */
struct wlr_surface *layer_keyboard_surface(struct tw_server *server);
/* The box of the output a layer surface's popup is on, in the coordinates of
 * that layer surface; false if the popup does not belong to one. */
bool layer_popup_box(struct tw_server *server, struct wlr_xdg_popup *popup, struct wlr_box *box);

/* window.c */
void window_init(struct tw_server *server);
void window_finish(struct tw_server *server);
/* NULL for one that is on its way out. */
struct tw_window *window_from_toplevel(struct wlr_xdg_toplevel *toplevel);
/* The window a menu, or a menu of a menu, hangs from; NULL for a layer
 * surface's. */
struct tw_window *popup_window(struct wlr_xdg_popup *popup);
/* A key has set a level (action_set_level()): says so over tw_windows_v1. */
const char *window_shortened(const char *text, char (*to)[256]);
void window_levels_changed(struct tw_server *server);
/* The session has just been locked: tells who has bound tw_windows_v1, so that
 * a recording of the screen (tw-clip) ends with it. */
void windows_locked(struct tw_server *server);
/* This monitor is about to go in or out of HDR. */
void windows_colors(struct tw_server *server, const char *monitor);
/*
 * Window under the layout coordinates, or NULL. *surface is set whenever a
 * client surface is under the point, including layer surfaces and popups.
 *
 * A window drawn on its way somewhere is where it is going to be, and one on
 * its way out of sight is nowhere: a workspace sliding in or an overview
 * opening or closing is, to the mouse, already done.
 */
struct tw_window *window_at(struct tw_server *server, double lx, double ly,
	struct wlr_surface **surface, double *sx, double *sy);
/* Whether the window or layer surface this surface belongs to is on screen. */
bool surface_visible(struct tw_server *server, struct wlr_surface *surface);
/* Gives a popup its tree in the scene, under `parent`: a window's menus get
 * theirs as they appear, a layer surface's when its client attaches them.
 * The tree goes with the popup, or with `parent` if that goes first. */
void popup_attach(struct wlr_xdg_popup *popup, struct wlr_scene_tree *parent);
/*
 * What strip.c places windows with. Each sends the client and the scene only
 * what changed since the last call, so arranging an unchanged strip costs
 * nothing.
 *
 * window_place() puts the window's outer box at `box` (layout coordinates).
 * With `configure` the client is asked for that size; a dialog chose its
 * own. `hide` is how much of its right side is not uncovered yet. What
 * sticks out of `monitor` toward a neighbouring one is hidden; NULL: there is
 * none.
 *
 * While its desk is in motion it is drawn on its way there instead, which
 * window_step() takes one step further, by tw_desk.motion.left.
 */
void window_place(struct tw_window *window, const struct wlr_box *box, bool configure,
	int hide, const struct wlr_box *monitor);
void window_step(struct tw_window *window);
/* The next place the window is given is one it goes to from `start`, or if
 * NULL from where it is drawn now. */
void window_departs(struct tw_window *window, const struct tw_spot *start);
/* A window that is not shown any more goes to x,y at its own size, out of
 * sight, from where it is drawn now. */
void window_leaves(struct tw_window *window, int x, int y);
/* The size of window_place() and none of its cuts, leaving the window where
 * it is: for the overview, where window_scale() then takes it to its card. */
void window_fit(struct tw_window *window, int width, int height, bool configure);
/* Puts a dialog where it goes in `area`, at whatever size its client chose:
 * in the middle, or a pinned one in its corner. */
void window_place_floating(struct tw_window *window, const struct wlr_box *area);
/* Where that is. */
struct wlr_box window_floating_box(const struct tw_window *window, const struct wlr_box *area);
/* The window geometry its client claims, held to a size no sum of a layout
 * can overflow on (a viewport lets a client claim 2 billion pixels). */
struct wlr_box window_geometry(const struct tw_window *window);
/*
 * `on_screen`: draw it. `wanted`: it is, or is about to be, on screen, so the
 * client should be drawing. The two differ while the strip is moving. One that
 * is on its way out of sight goes on being drawn, and its client goes on
 * drawing, until the motion ends.
 *
 * The battery win of a scrolling layout: most windows are off-screen or on
 * another workspace. A disabled node gets no frame callbacks, and `suspended`
 * tells the client outright to stop drawing.
 */
void window_show(struct tw_window *window, bool on_screen, bool wanted);
/*
 * Brings the client and the scene in line with window->fullscreen: the
 * client is told, and the window gets a place above the bars. With nothing
 * else left to draw, wlroots then hands the client's buffer straight to the
 * display instead of compositing it (direct scanout).
 */
void window_apply_fullscreen(struct tw_window *window);
/* Sets window->floating and tells the client: a dialog picks its own size
 * and is not tiled. */
void window_set_floating(struct tw_window *window, bool floating);
/* Ends every window capture: what records them was made with a renderer that
 * is about to go. */
void windows_capture_stop(struct tw_server *server);

/*
 * The overview (strip.c places, window.c draws):
 *
 * window_scale() moves the window into `box` (output coordinates), its card,
 * and scales its surface tree's nodes and buffers by `zoom`, without
 * configuring the client. window_scale_apply() re-applies it, for a client
 * commit that reset a buffer's destination size. window_uncard() takes the
 * card away: the next place it is given is an ordinary one, and once it is
 * drawn there the nodes and buffers are put back.
 * window_show_overview() draws a window in the overview but leaves its menus
 * out, and keeps a frozen (suspended) workspace's last frame on screen.
 * window_overview_dim() shades a window over its box, or takes the shade away;
 * it goes too once a window without a card is back at its size.
 */
void window_scale(struct tw_window *window, const struct wlr_box *box, double zoom);
void window_scale_apply(struct tw_window *window);
void window_uncard(struct tw_window *window);
void window_show_overview(struct tw_window *window, bool on_screen, bool wanted);
void window_overview_dim(struct tw_window *window, bool dimmed);
/* Draws the window above the other overview cards while it is carried. */
void window_overview_raise(struct tw_window *window, bool raised);
/* Where the surface's own corner is in the layout, for a pointer kept on it:
 * where its window is, not where it is drawn on the way there. False for one
 * that is not on screen. */
bool surface_origin(struct tw_server *server, struct wlr_surface *surface, int *x, int *y);

/* strip.c */
void strip_init(struct tw_server *server);
/*
 * A window has mapped: it goes on the active workspace and gets the focus,
 * into the strip in a column of its own, or in front of it as a dialog, and
 * fullscreen if its client asked. False if out of memory.
 */
bool strip_add(struct tw_window *window);
/* The window with this id on whichever workspace, or NULL. */
struct tw_window *window_by_id(const struct tw_server *server, uint32_t id);
/* A window has unmapped: it leaves its workspace and its focus passes on. */
void strip_remove(struct tw_window *window);
/* The size a window that maps now will get, fullscreen or in a column of its
 * own. False, leaving both untouched, if no output shows the active
 * workspace. */
bool strip_initial_size(const struct tw_window *window, bool fullscreen, int *width,
	int *height);
/* What the agent arranges; none of it moves the user's focus unless it is the
 * window that has it. To a workspace (1 to 9) of the window's own monitor,
 * into a column of its own; its column's width, in thousandths of the output;
 * and its column's place, so many to the right, or to the left. */
void strip_send(struct tw_window *window, unsigned number);
void strip_set_width(struct tw_window *window, int thousandths);
void strip_shift(struct tw_window *window, int places);
/* The output boxes for a workspace: `area` is what its windows may use,
 * `full` the whole output (for fullscreen). False if no output shows it. */
bool workspace_boxes(const struct tw_workspace *workspace,
	struct wlr_box *area, struct wlr_box *full);
/*
 * A fullscreen window is alone in its column, so one that shares a column
 * leaves it first. A dialog stays with its parent, but a window that floats
 * only for its fixed size (a game) goes into the strip, and back out when it
 * leaves fullscreen. Follow with strip_arrange().
 */
void window_set_fullscreen(struct tw_window *window, bool fullscreen);
/* Focuses the window and arranges the strip. */
void window_focus(struct tw_window *window);
/*
 * Re-derives which window is the active one and which surface has the
 * keyboard, from the active workspace, server->keyboard_layer and the lock.
 * Call after changing any of them; nothing else sends focus events.
 */
void focus_update(struct tw_server *server);
/* Scrolls the focused column into view and places every window. */
void strip_arrange(struct tw_server *server);
/* Advances what moves on this output by one frame: the scroll and the slides
 * of its workspace, and the motion of its desk; true if it needs another. */
bool strip_animate(struct tw_output *output);
/* Calls visit for every window on the monitors that are here, in an order
 * that is the same each time: monitor by monitor, workspace by workspace
 * (the scratchpad last), the strip left to right and top to bottom, then the
 * dialogs. The layout must not change in it. */
void strip_each_window(struct tw_server *server,
	void (*visit)(struct tw_window *window, void *data), void *data);
/* Shows a workspace (1 to 9, or 10 for the scratchpad) of the monitor with
 * this connector name, and moves the focus there; nothing for none. */
void strip_show_workspace(struct tw_server *server, const char *monitor, unsigned number);
/* Every open window, on whichever workspace, in no order of use. */
void windows_each(const struct tw_server *server,
	void (*each)(struct tw_window *window, void *data), void *data);
/* A fullscreen window of this workspace that is on screen, or NULL. */
struct tw_window *workspace_fullscreen(const struct tw_workspace *workspace);
/* Whether a window of this workspace that a rule has keep the screen on
 * (`inhibit_idle`) is on screen. */
bool workspace_holds_idle(const struct tw_workspace *workspace);
/* Moves the focus to the workspace this output shows. */
void strip_focus_output(struct tw_server *server, struct tw_output *output);
/*
 * An output comes into use: it gets its monitor's desk, made now if this is
 * the first time, and shows the workspace that desk showed last. Windows
 * taken from that desk while it was gone come back, and so does the focus if
 * it has not moved since. Before the output joins the layout.
 */
void strip_output_enter(struct tw_output *output);
/* An output goes out of use (unplugged, behind the lid). Its desk is out of
 * sight; the focus goes to the oldest other output if it was here. */
void strip_output_leave(struct tw_output *output);
/* The screens went off or came on: the wait for a monitor that went away
 * counts only while they are on. */
void strip_screens_changed(struct tw_server *server);
void strip_finish(struct tw_server *server);
/*
 * Where the focus comes to rest once the view has glided there: the active
 * window and its box, or with none (NULL) the usable area of the focused
 * output. False if no output shows the active workspace.
 */
bool strip_focus_box(struct tw_server *server, struct tw_window **window, struct wlr_box *box);
/* Puts a window moved with the mouse where it was let go, at lx,ly: beside
 * the column there, or onto that monitor's workspace. */
void strip_drop(struct tw_server *server, struct tw_window *window, double lx, double ly);
/* A touchpad swipe, or Mod and the middle button, drags the strip. `dx` is
 * the movement of the fingers or the cursor in pixels. */
void strip_swipe_begin(struct tw_server *server, uint32_t time_msec);
void strip_swipe_update(struct tw_server *server, double dx, uint32_t time_msec);
/* Lets go: the strip glides to the nearest column edge. */
void strip_swipe_end(struct tw_server *server, bool cancelled, uint32_t time_msec);

/* Actions on the focused column. arg.i is a direction (-1 left, +1 right). */
void action_close(struct tw_server *server, const union tw_arg *arg);
void action_focus(struct tw_server *server, const union tw_arg *arg);
/* Along the strip and no further: a wheel spun past its end stops there. */
void action_focus_column(struct tw_server *server, const union tw_arg *arg);
void action_focus_edge(struct tw_server *server, const union tw_arg *arg);
void action_move(struct tw_server *server, const union tw_arg *arg);
void action_move_edge(struct tw_server *server, const union tw_arg *arg);
/* arg.raise: the focus goes to a window of that program, on whichever
 * workspace or monitor it is (the next one if the focused window is one of
 * several); with none, its command is started. */
void action_raise_or_spawn(struct tw_server *server, const union tw_arg *arg);
/* Windows within a column. arg.i is -1 up, +1 down. */
void action_focus_window(struct tw_server *server, const union tw_arg *arg);
void action_move_window(struct tw_server *server, const union tw_arg *arg);
/* A window alone in its column joins the column on that side (arg.i); a
 * window that shares a column leaves it for a column of its own. */
void action_consume_or_expel(struct tw_server *server, const union tw_arg *arg);
/* Pulls the top window of the column on the right into the focused column. */
void action_consume(struct tw_server *server, const union tw_arg *arg);
/* Puts the focused window into a column of its own, to the right. */
void action_expel(struct tw_server *server, const union tw_arg *arg);
void action_cycle_width(struct tw_server *server, const union tw_arg *arg);
/* arg.i is +1 for a step wider, -1 for a step narrower. */
void action_resize_width(struct tw_server *server, const union tw_arg *arg);
/* The column takes the room the other columns in view leave free. */
void action_expand_width(struct tw_server *server, const union tw_arg *arg);
void action_center_column(struct tw_server *server, const union tw_arg *arg);
void action_maximize(struct tw_server *server, const union tw_arg *arg);
void action_fullscreen(struct tw_server *server, const union tw_arg *arg);
/* Workspace actions. arg.i is a zero-based index, or -1 up / +1 down for the
 * _relative variants. Moving a column takes the focus along, like niri. */
void action_workspace(struct tw_server *server, const union tw_arg *arg);
void action_workspace_relative(struct tw_server *server, const union tw_arg *arg);
void action_move_to_workspace(struct tw_server *server, const union tw_arg *arg);
void action_move_to_workspace_relative(struct tw_server *server, const union tw_arg *arg);
/* The same by direction (arg.i is an enum wlr_direction): to the workspace
 * on the monitor on that side, or with no monitor there, to the previous
 * (up, left) or next (down, right) workspace. */
void action_workspace_toward(struct tw_server *server, const union tw_arg *arg);
void action_move_to_workspace_toward(struct tw_server *server, const union tw_arg *arg);

/* Back to the previous workspace of this monitor, or window. */
void action_workspace_previous(struct tw_server *server, const union tw_arg *arg);
void action_focus_previous(struct tw_server *server, const union tw_arg *arg);
/* To the window that last asked for the focus without getting it (a terminal's
 * bell, a program that is done); again, to the one that asked before it. */
void action_focus_urgent(struct tw_server *server, const union tw_arg *arg);
/* The scratchpad: show it or leave it; put the focused column in it or take
 * it out. */
void action_scratchpad(struct tw_server *server, const union tw_arg *arg);
void action_scratchpad_move(struct tw_server *server, const union tw_arg *arg);

/* The overview (Mod+O, the hot corner, and the overview's own keys). */
void action_overview(struct tw_server *server, const union tw_arg *arg);
/* Escape in the overview: closes it and goes back to the window, and to what
 * each monitor showed, when it was opened. What was moved stays moved. */
void action_overview_cancel(struct tw_server *server, const union tw_arg *arg);
/* Plain Up/Down in the overview: the window above or below in its column, else
 * into the row above or below, to the column nearest across. */
void action_focus_window_or_workspace(struct tw_server *server, const union tw_arg *arg);
/* Closes the overview if it is open, putting every window back. */
void strip_overview_close(struct tw_server *server);
void overview_backdrop_clear(struct tw_output *output);
/* Focuses the window under the point, keeping the overview open. */
bool overview_focus_under(struct tw_server *server, double lx, double ly);
/* A left click: switch/focus and close; on the backdrop, focus that output
 * and stay open. */
void overview_click(struct tw_server *server, double lx, double ly);
/* A plain wheel step: the workspace shown by the output under the pointer, or
 * a column of its workspace. */
void overview_scroll_workspace(struct tw_server *server, struct tw_output *output,
	int direction);
void overview_scroll_column(struct tw_server *server, struct tw_output *output,
	int direction);
/*
 * Carrying a window between workspaces in the overview. A press on a card
 * starts it once the pointer has moved overview_drag_threshold; the window's
 * column follows the pointer. overview_drag_end() drops it on the workspace
 * under the pointer (beside the column there, on the side its middle is on)
 * and keeps the overview open; overview_drag_cancel() puts it back.
 */
void overview_press(struct tw_server *server, double x, double y);
void overview_press_cancel(struct tw_server *server);
void overview_motion(struct tw_server *server);
void overview_drag_end(struct tw_server *server, double lx, double ly);
void overview_drag_cancel(struct tw_server *server);

/* input.c */
void input_init(struct tw_server *server);
void input_finish(struct tw_server *server);
/*
 * Re-derives which pointer lock or confinement is in force: the one of the
 * surface under the pointer, if that window also has the keyboard. Call
 * after the keyboard or pointer focus changes.
 */
void pointer_constraint_update(struct tw_server *server);
/* Gives the pointer to the surface under it now, which may have changed
 * without the pointer moving. strip_arrange() and each step of a glide or
 * swipe call it. */
void pointer_refocus(struct tw_server *server);
/* What the pointer looks like while a program or tw wants a theme cursor;
 * after the pointer was hidden it comes back like this. */
void cursor_set_name(struct tw_server *server, const char *name);
/* Re-derives whether the surface with the keyboard holds the shortcuts for
 * itself. focus_update() calls it. */
void shortcuts_inhibit_update(struct tw_server *server);
/* Turns the holding off, or on again, for the surface that has it. */
void action_shortcuts_override(struct tw_server *server, const union tw_arg *arg);
/* The keys that are down on the keyboard last used and whose press went to a
 * window, up to `most` of them: how many. *typing, if not NULL: one of them is
 * no modifier. */
size_t keyboard_held(struct tw_server *server, uint32_t keys[], size_t most, bool *typing);

/* clipboard.c */
/* The bytes of one format. Programs offer the same text under several
 * names, so formats with the same bytes share one of these. */
struct tw_blob {
	size_t users;
	size_t size;
	unsigned char data[];
};

void blob_release(struct tw_blob *blob);
/* Takes fd. True if a blocked write retained the bytes on the owner's list. */
bool paste_send(struct tw_server *server, struct wl_list *pastes, struct tw_blob *blob, int fd);
void pastes_finish(struct wl_list *pastes);
/* Keeps what is copied for when its program exits. Call after input_init(). */
void clipboard_init(struct tw_server *server);
void clipboard_finish(struct tw_server *server);
/* A program asked for an empty clipboard: the copy kept so far goes too.
 * Call before the seat is told. */
void clipboard_cleared(struct tw_server *server);
/* tw offers the copy itself from now on, and its program hears that it is no
 * longer the owner. 1: done, or it did already; 0: not all of it is read yet; -1: it is not kept
 * (a password, too large). */
int clipboard_take(struct tw_server *server);

/* idle.c */
void idle_init(struct tw_server *server);
void idle_finish(struct tw_server *server);
/* The user did something: restarts the idle clock and wakes the outputs. */
void idle_activity(struct tw_server *server);
/* The screens, or where they are, changed: what is dimmed is looked at anew. */
void idle_outputs_changed(struct tw_server *server);
/* The session has been unlocked: the idle clock starts over. */
void idle_unlocked(struct tw_server *server);
/* Re-checks whether a visible surface or fullscreen window is keeping the
 * screen on. */
void idle_update_inhibited(struct tw_server *server);
/* Turns the screen on, if it is off or dimmed, for another blank_after_seconds, as a
 * notification does: something wants to be seen. Not behind a closed lid with
 * no monitor, where nothing would be. Not input: the lock clock goes on, so
 * notifications never keep an empty desk unlocked. */
void idle_wake(struct tw_server *server);
/* Powers the outputs off until the next input. */
void action_blank(struct tw_server *server, const union tw_arg *arg);

/* graphics.c */
void graphics_init(struct tw_server *server);
void graphics_finish(struct tw_server *server);
/* A window opened or closed, went fullscreen or left it, or changed its
 * app_id: looks again at what the open windows want of the graphics card. */
void graphics_update(struct tw_server *server);
/* A window's first commit, before it has drawn anything, and its end. */
void graphics_window_new(struct tw_window *window);
void graphics_window_gone(struct tw_window *window);

/* lock.c */
void lock_init(struct tw_server *server);
void lock_finish(struct tw_server *server);
/* Resizes the lock surfaces and the curtain behind them to the outputs. */
void lock_arrange(struct tw_server *server);
/* Surface that gets the keyboard while locked, or NULL. */
struct wlr_surface *lock_keyboard_surface(struct tw_server *server);
/* An output presented a frame, went off or went away: the lock client is
 * told the session is locked once the curtain is on every screen. */
void lock_confirm(struct tw_server *server);
/*
 * Locks the session right now and starts the locker (config.h) to draw the
 * lock screen and take the password. Does nothing if the locker is not
 * installed: a lock nobody can open would be worse than none.
 */
void lock_now(struct tw_server *server);
void action_lock(struct tw_server *server, const union tw_arg *arg);
/* A key was pressed. If the session is locked and has no lock screen (the
 * locker crashed), this starts one. */
void lock_key_pressed(struct tw_server *server);

/* power.c */
/* Finds out what supplies the machine and acts on it. Call before the
 * backend starts, so that the outputs come up in the right mode. */
void power_init(struct tw_server *server);
void power_finish(struct tw_server *server);

/*
 * agent.c, agent_input.c, agent_clip.c, agent_look.c, agent_note.c: the agent, which works
 * in some of the windows while the user works in others (docs/agent.md). Each
 * of these does nothing, and says false, while there is none.
 */
/* Starts it, or says that the user calls. */
void action_agent(struct tw_server *server, const union tw_arg *arg);
void action_agent_stop(struct tw_server *server, const union tw_arg *arg);
/* Which globals this client sees and whether it may go to a window or workspace. */
bool agent_shows(const struct tw_server *server, const struct wl_client *client,
	const struct wl_global *global);
bool agent_may_go(const struct tw_server *server, const struct wl_client *client);
/* The session has just been locked. */
void agent_lock_changed(struct tw_server *server);
/* A window makes its first commit, or names its parent: finds out whether it
 * came of the agent (tw_window.opening). It has been placed; it is gone. */
void agent_window_new(struct tw_window *window);
void agent_window_mapped(struct tw_window *window);
void agent_window_gone(struct tw_window *window);
void agent_window_changed(struct tw_window *window);
/* It was at work just now in a window that is seen, which is to draw at once. */
bool agent_lively(const struct tw_server *server);
/* It is kept awake, seen or not. */
bool agent_window_wanted(const struct tw_window *window);
/* It is drawn somewhere else, or at another size: so are its marks. */
void agent_window_drawn(struct tw_window *window);
/* Where a menu the agent opened may be, in the coordinates of its window's
 * surface; false for one it did not open. */
bool agent_popup_box(const struct tw_window *window, const struct wlr_xdg_popup *popup,
	struct wlr_box *box);
/* A token for the focus was made of the agent's input; a window comes with
 * one tw made for a program it started for the agent. */
bool agent_token(const struct tw_server *server, const struct wlr_xdg_activation_token_v1 *token);
void agent_token_used(struct tw_window *window, struct wlr_xdg_activation_token_v1 *token);
/* The user presses a key that goes to a window: true if it goes no further. A
 * mouse button, down or up again, to what is under the pointer. */
bool agent_user_key(struct tw_server *server, struct wlr_keyboard *keyboard, uint32_t keycode);
void agent_user_button(struct tw_server *server, uint32_t button, bool pressed);
/* The user had a program started: the next new window is theirs. */
void agent_user_called(struct tw_server *server);
/* The user is to point at something, and the next press is that: true for
 * that press. */
bool agent_picking(const struct tw_server *server);
void agent_pick_motion(struct tw_server *server);
void agent_pick_release(struct tw_server *server);
bool agent_picks(struct tw_server *server, uint32_t button);
/* The user's pointer or keyboard is about to enter the surface. */
void agent_pointer_yield(struct tw_server *server, struct wlr_surface *surface);
void agent_keyboard_yield(struct tw_server *server, struct wlr_surface *surface);
/* What a program asks for because of the agent's input, by the serial of that:
 * a cursor nobody is to see; the clipboard, or the selection, which goes to the
 * agent; and a drag and drop, which there is none of. True: it is dealt with. */
bool agent_cursor(struct tw_server *server, uint32_t serial);
bool agent_set_selection(struct tw_server *server, struct wlr_data_source *source,
	uint32_t serial);
bool agent_set_primary_selection(struct tw_server *server,
	struct wlr_primary_selection_source *source, uint32_t serial);
bool agent_drag_refused(struct tw_server *server, uint32_t serial);
/* An output is about to draw, or server->recordings has changed: the marks are
 * left out of a picture of the screen. */
void agent_screens_taken(struct tw_server *server);

/* x11.c */
/* Opens the X11 display sockets and sets DISPLAY for the programs tw starts,
 * or removes DISPLAY if X11 support is off. Call before the session's
 * programs start. (The power command power_init() runs earlier has no use
 * for X11.) */
void x11_init(struct tw_server *server);
void x11_finish(struct tw_server *server);
/* A window closed: its program may have been the last X11 application. */
void x11_window_closed(struct tw_server *server);
/* Whether it is the helper, through which all X11 programs come as one. */
bool x11_client(const struct tw_server *server, struct wl_client *client);

#endif

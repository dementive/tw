/*
 * What a window the agent works in shows: to the agent, when it has come to
 * rest and pictures of it; and to the user, where the agent works in it.
 *
 * Every surface of the window is watched, its menus' and those of windows it
 * opened too. A held window draws also while nobody sees it: it is not
 * suspended (window_suspend()), and here it gets the frame callbacks an output
 * would send it.
 */
#define _GNU_SOURCE /* the seals of a memfd */
#include <drm_fourcc.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/pass.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_color_management_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

#include "agent.h"
#include "config.h"
#include "tw-agent-v1-protocol.h"

/* wlroots keeps these to itself; tw is built with it. */
const struct wlr_drm_format_set *wlr_renderer_get_render_formats(struct wlr_renderer *renderer);
void wlr_color_transfer_function_get_default_luminance(enum wlr_color_transfer_function tf,
	struct wlr_color_luminances *lum);

/* A part no larger than this, in pixels of the buffer, may be a caret or a
 * spinner. */
#define SMALL 96
/* A window nobody sees draws at a screen's rate for a while after input, and
 * slower after that. */
#define FRAME_MS 16
#define FRAME_SLOW_MS 100
#define LIVELY_MS 3000
/* How long after the last picture of a screen the marks are back on it. */
#define SIGHT_MS 500
/* And one that is only waited for. */
#define FRAME_WAITED_MS 1000

/* --- Watching ------------------------------------------------------------------ */

struct tw_agent_watch {
	struct wl_list link; /* tw_agent_held.watches */
	struct tw_agent_held *held;
	struct wlr_surface *surface;
	struct wlr_xdg_surface *xdg_surface; /* NULL for a subsurface */
	bool also; /* of another window, which the agent's input opened */
	bool menu; /* a popup of the window's, and open */
	struct wlr_box observed_placement, observed_geometry;
	const struct wl_list *observed_below; /* stacking predecessor or the parent's list head */
	/* Small parts that were drawn lately, each with how often. */
	struct {
		pixman_box32_t box;
		int times;
		int64_t at_ms;
	} spots[4];
	struct wl_listener commit;
	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener destroy;
	struct wl_listener new_subsurface;
	struct wl_listener new_popup;   /* these two while xdg_surface != NULL */
	struct wl_listener xdg_destroy;
};

static void watch_add(struct tw_agent_held *held, struct wlr_surface *surface, bool also);

void agent_window_changed(struct tw_window *window) {
	agent_observe_layout(window->held);
}

void agent_observe_layout(struct tw_agent_held *held) {
	if (held != NULL && held->observation.epoch != 0) {
		held->observation.layout++;
		agent_changed(held);
		held->changed_ms = now_ms();
	}
}

static void observe_visual(struct tw_agent_watch *watch) {
	if (!watch->also && watch->held->observation.epoch != 0) {
		watch->held->observation.visual++;
		agent_changed(watch->held);
		watch->held->changed_ms = now_ms();
	}
}

/* A parent commit can move or restack buffers without damaging any of them. */
static bool remember_placement(struct tw_agent_watch *watch) {
	struct wlr_box placement = {0}, geometry = {0};
	const struct wl_list *below = NULL;
	struct wlr_subsurface *sub = wlr_subsurface_try_from_wlr_surface(watch->surface);
	struct wlr_xdg_popup *popup = wlr_xdg_popup_try_from_wlr_surface(watch->surface);
	if (sub != NULL) {
		placement = (struct wlr_box){sub->current.x, sub->current.y,
			watch->surface->current.width, watch->surface->current.height};
		below = sub->current.link.prev;
	} else if (popup != NULL) {
		placement = popup->current.geometry;
		geometry = popup->base->geometry;
		below = popup->link.prev;
	}
	bool changed = !wlr_box_equal(&placement, &watch->observed_placement) ||
		!wlr_box_equal(&geometry, &watch->observed_geometry) || below != watch->observed_below;
	watch->observed_placement = placement;
	watch->observed_geometry = geometry;
	watch->observed_below = below;
	return changed;
}

void agent_observe_tree(struct tw_agent_held *held) {
	struct tw_agent_watch *watch;
	wl_list_for_each(watch, &held->watches, link) {
		if (!watch->also) {
			remember_placement(watch);
		}
	}
}

static void observe_placement(struct tw_agent_watch *watch) {
	struct wlr_surface *surface = watch->surface;
	bool changed = remember_placement(watch);
	if (!wl_list_empty(&surface->current.subsurfaces_below) || !wl_list_empty(&surface->current.subsurfaces_above)) {
		struct tw_agent_watch *child;
		wl_list_for_each(child, &watch->held->watches, link) {
			struct wlr_subsurface *sub = wlr_subsurface_try_from_wlr_surface(child->surface);
			if (sub != NULL && sub->parent == surface && remember_placement(child)) {
				changed = true;
			}
		}
	}
	if (changed) {
		agent_observe_layout(watch->held);
	}
}

static void drew(struct tw_agent_held *held) {
	if (!held->drawn && !wl_list_empty(&held->requests)) {
		/* What waits for the first drawing now waits for the last. */
		wl_event_source_timer_update(held->timer, 1);
	}
	held->drawn = true;
	held->drawn_ms = now_ms();
}

/*
 * Whether what was drawn is a small part that is drawn again and again. The
 * first time after input it counts whatever it is: a box that is ticked, or a
 * number that goes up, is as small as a caret, and where one was before.
 */
static bool blinks(struct tw_agent_watch *watch) {
	const pixman_box32_t *box = pixman_region32_extents(&watch->surface->buffer_damage);
	int64_t now = now_ms();
	if (box->x2 - box->x1 > SMALL || box->y2 - box->y1 > SMALL) {
		return false;
	}
	size_t place = 0;
	for (size_t i = 0; i < LENGTH(watch->spots); i++) {
		const pixman_box32_t *spot = &watch->spots[i].box;
		if (watch->spots[i].times > 0 && now - watch->spots[i].at_ms < 3000 &&
				box->x1 < spot->x2 + 4 && box->x2 > spot->x1 - 4 &&
				box->y1 < spot->y2 + 4 && box->y2 > spot->y1 - 4) {
			bool counts = watch->spots[i].at_ms < watch->held->sent_ms;
			watch->spots[i].box = *box;
			watch->spots[i].at_ms = now;
			return ++watch->spots[i].times > 2 && !counts;
		}
		if (watch->spots[i].at_ms < watch->spots[place].at_ms) {
			place = i;
		}
	}
	watch->spots[place].box = *box;
	watch->spots[place].times = 1;
	watch->spots[place].at_ms = now;
	return false;
}

static void frames_ask(struct tw_agent_held *held);

struct reach {
	uint32_t count;
	int x1, y1, x2, y2;
};

static void reach_surface(struct wlr_surface *surface, int x, int y, void *data) {
	struct reach *reach = data;
	struct wlr_xdg_popup *popup = wlr_xdg_popup_try_from_wlr_surface(surface);
	if (popup == NULL) {
		return;
	}
	/* Without the shadow around it. */
	struct wlr_box box = popup->base->geometry;
	x += box.x;
	y += box.y;
	reach->count++;
	reach->x1 = x < reach->x1 ? x : reach->x1;
	reach->y1 = y < reach->y1 ? y : reach->y1;
	reach->x2 = x + box.width > reach->x2 ? x + box.width : reach->x2;
	reach->y2 = y + box.height > reach->y2 ? y + box.height : reach->y2;
}

/* How many menus there are, and the box around the window and them. */
static void say_menus(struct tw_agent_held *held, bool first) {
	if (held->window == NULL) {
		return;
	}
	struct wlr_box geometry = window_geometry(held->window);
	struct reach reach = {0, geometry.x, geometry.y, geometry.x + geometry.width,
		geometry.y + geometry.height};
	wlr_xdg_surface_for_each_popup_surface(held->window->xdg_toplevel->base, reach_surface, &reach);
	struct wlr_box box = {reach.x1 - geometry.x, reach.y1 - geometry.y, reach.x2 - reach.x1,
		reach.y2 - reach.y1};
	if (first || reach.count != held->menu_count || !wlr_box_equal(&box, &held->reach)) {
		agent_observe_layout(held);
		held->menu_count = reach.count;
		held->reach = box;
		if (held->arrow != NULL) { /* a menu comes above what was there */
			wlr_scene_node_raise_to_top(&held->arrow->node);
		}
		tw_agent_window_v1_send_menus(held->resource, reach.count, box.x, box.y, box.width,
			box.height);
	}
}

struct scale_look {
	struct wlr_box window; /* without the shadow, in the first surface's own pixels */
	int area;
	double scale;
};

/* The scale is that of the surface that fills most of the window, the highest
 * of those: what a window shows may be in one above its own. GTK draws the
 * shadow in the window's own, which is the larger one then, and at a whole
 * scale while Firefox's page above it has the screen's. */
static void scale_surface(struct wlr_surface *surface, int x, int y, void *data) {
	struct scale_look *look = data;
	const struct wlr_surface_state *state = &surface->current;
	struct wlr_box box = {x, y, state->width, state->height}, seen;
	struct wlr_fbox source;
	if (surface->buffer == NULL || !wlr_box_intersection(&seen, &box, &look->window) ||
			seen.width * seen.height < look->area) {
		return;
	}
	wlr_surface_get_buffer_source_box(surface, &source);
	bool turned = (state->transform & WL_OUTPUT_TRANSFORM_90) != 0;
	look->area = seen.width * seen.height;
	look->scale = (turned ? source.height : source.width) / state->width;
}

static void say_size(struct tw_agent_held *held, bool first) {
	if (held->window == NULL) {
		return;
	}
	struct wlr_box geometry = window_geometry(held->window);
	struct scale_look look = {.window = geometry, .scale = 1};
	struct wlr_surface *root = held->window->xdg_toplevel->base->surface;
	wlr_surface_for_each_surface(root, scale_surface, &look);
	double scale = look.scale < 1 ? 1 : look.scale > 8 ? 8 : look.scale;
	uint32_t parts = (uint32_t)lround(scale * 120);
	if (held->observation.epoch != 0 && (!wlr_box_equal(&geometry, &held->observed_geometry) ||
			parts != held->scale || root->current.width != held->observed_surface_width ||
			root->current.height != held->observed_surface_height)) {
		held->observed_geometry = geometry;
		held->observed_surface_width = root->current.width;
		held->observed_surface_height = root->current.height;
		agent_observe_layout(held);
	}
	if (first || geometry.width != held->width || geometry.height != held->height ||
			parts != held->scale) {
		held->width = geometry.width;
		held->height = geometry.height;
		held->scale = parts;
		tw_agent_window_v1_send_size(held->resource, geometry.width, geometry.height, parts);
	}
}

static void handle_commit(struct wl_listener *listener, void *data) {
	struct tw_agent_watch *watch = wl_container_of(listener, watch, commit);
	struct tw_agent_held *held = watch->held;
	bool damaged = pixman_region32_not_empty(&watch->surface->buffer_damage);
	if (!watch->also && held->observation.epoch != 0) {
		held->commits++;
		held->damage += damaged;
		observe_placement(watch);
	}
	if (damaged && !blinks(watch)) {
		observe_visual(watch);
		drew(held);
	}
	if (!watch->also && watch->xdg_surface != NULL) {
		if (watch->xdg_surface->role == WLR_XDG_SURFACE_ROLE_TOPLEVEL) {
			say_size(held, false);
		}
		say_menus(held, false);
	} else if (!watch->also) {
		say_size(held, false);
	}
	frames_ask(held);
}

static void handle_map(struct wl_listener *listener, void *data) {
	struct tw_agent_watch *watch = wl_container_of(listener, watch, map);
	observe_visual(watch);
	drew(watch->held);
	if (!watch->also) {
		say_menus(watch->held, false);
	}
}

/* A menu that has gone is something drawn anew: what was under it shows. */
static void handle_unmap(struct wl_listener *listener, void *data) {
	struct tw_agent_watch *watch = wl_container_of(listener, watch, unmap);
	observe_visual(watch);
	drew(watch->held);
	if (!watch->also) {
		say_menus(watch->held, false);
	}
}

static void watch_xdg_end(struct tw_agent_watch *watch) {
	if (watch->xdg_surface != NULL) {
		wl_list_remove(&watch->new_popup.link);
		wl_list_remove(&watch->xdg_destroy.link);
		watch->xdg_surface = NULL;
	}
}

static void watch_end(struct tw_agent_watch *watch) {
	watch_xdg_end(watch);
	wl_list_remove(&watch->commit.link);
	wl_list_remove(&watch->map.link);
	wl_list_remove(&watch->unmap.link);
	wl_list_remove(&watch->destroy.link);
	wl_list_remove(&watch->new_subsurface.link);
	wl_list_remove(&watch->link);
	free(watch);
}

static void handle_surface_destroy(struct wl_listener *listener, void *data) {
	struct tw_agent_watch *watch = wl_container_of(listener, watch, destroy);
	observe_visual(watch);
	drew(watch->held);
	watch_end(watch);
}

static void handle_xdg_destroy(struct wl_listener *listener, void *data) {
	struct tw_agent_watch *watch = wl_container_of(listener, watch, xdg_destroy);
	watch_xdg_end(watch);
}

static void handle_new_subsurface(struct wl_listener *listener, void *data) {
	struct tw_agent_watch *watch = wl_container_of(listener, watch, new_subsurface);
	const struct wlr_subsurface *subsurface = data;
	watch_add(watch->held, subsurface->surface, watch->also);
}

static void handle_new_popup(struct wl_listener *listener, void *data) {
	struct tw_agent_watch *watch = wl_container_of(listener, watch, new_popup);
	const struct wlr_xdg_popup *popup = data;
	watch_add(watch->held, popup->base->surface, watch->also);
}

static void watch_add(struct tw_agent_held *held, struct wlr_surface *surface, bool also) {
	struct tw_agent_watch *watch = NULL, *old;
	wl_list_for_each(old, &held->watches, link) {
		if (old->surface == surface) {
			watch = old; /* it was a popup before, and is one again */
			watch_xdg_end(watch);
		}
	}
	if (watch == NULL) {
		watch = calloc(1, sizeof(*watch));
		if (watch == NULL) {
			return; /* what it draws goes unnoticed */
		}
		watch->held = held;
		watch->surface = surface;
		watch->also = also;
		wl_list_insert(&held->watches, &watch->link);
		watch->commit.notify = handle_commit;
		wl_signal_add(&surface->events.commit, &watch->commit);
		watch->map.notify = handle_map;
		wl_signal_add(&surface->events.map, &watch->map);
		watch->unmap.notify = handle_unmap;
		wl_signal_add(&surface->events.unmap, &watch->unmap);
		watch->destroy.notify = handle_surface_destroy;
		wl_signal_add(&surface->events.destroy, &watch->destroy);
		watch->new_subsurface.notify = handle_new_subsurface;
		wl_signal_add(&surface->events.new_subsurface, &watch->new_subsurface);
		struct wlr_subsurface *sub;
		wl_list_for_each(sub, &surface->current.subsurfaces_below, current.link) {
			watch_add(held, sub->surface, also);
		}
		wl_list_for_each(sub, &surface->current.subsurfaces_above, current.link) {
			watch_add(held, sub->surface, also);
		}
	}
	struct wlr_xdg_surface *xdg_surface = wlr_xdg_surface_try_from_wlr_surface(surface);
	if (xdg_surface != NULL) {
		watch->xdg_surface = xdg_surface;
		watch->new_popup.notify = handle_new_popup;
		wl_signal_add(&xdg_surface->events.new_popup, &watch->new_popup);
		watch->xdg_destroy.notify = handle_xdg_destroy;
		wl_signal_add(&xdg_surface->events.destroy, &watch->xdg_destroy);
		struct wlr_xdg_popup *popup;
		wl_list_for_each(popup, &xdg_surface->popups, link) {
			watch_add(held, popup->base->surface, also);
		}
	}
}

void agent_look_anew(struct tw_agent_held *held) {
	held->sent_ms = now_ms();
	held->drawn = false;
	outputs_release_frames(held->agent->server);
	struct tw_agent_watch *watch, *next;
	wl_list_for_each_safe(watch, next, &held->watches, link) {
		if (watch->also) {
			watch_end(watch);
		}
	}
	frames_ask(held);
}

void agent_look_also(struct tw_agent_held *held, struct tw_window *window) {
	drew(held);
	watch_add(held, window->xdg_toplevel->base->surface, true);
}

/* --- Frames nobody sees ------------------------------------------------------------ */

static void visible_surface(struct wlr_scene_buffer *buffer, int x, int y, void *data) {
	/* One beside every screen counts as visible in the scene, where nothing lies over it. */
	*(bool *)data = *(bool *)data || buffer->primary_output != NULL;
}

/* Whether an output draws the window, and sends it frame callbacks. */
static bool window_visible(const struct tw_window *window) {
	bool visible = false;
	if (window->seen && screen_on(window->server) && window->scene_tree->node.enabled) {
		wlr_scene_node_for_each_buffer(&window->surface_tree->node, visible_surface, &visible);
	}
	return visible;
}

/* The surfaces of a window that no output draws, one by one: a page in Firefox is a surface of its own, and
 * can lie under other windows while a strip of the window around it is seen. */
struct unseen {
	struct tw_window *window;
	const struct timespec *now; /* they are told to draw; NULL asks whether one waits for that */
	bool all;                   /* nothing of the window is seen */
	bool awaited;
};

struct surface_seen {
	const struct wlr_surface *surface;
	bool seen;
};

static void own_visible(struct wlr_scene_buffer *buffer, int x, int y, void *data) {
	struct surface_seen *at = data;
	const struct wlr_scene_surface *drawn = wlr_scene_surface_try_from_buffer(buffer);
	if (drawn != NULL && drawn->surface == at->surface) {
		visible_surface(buffer, x, y, &at->seen);
	}
}

static void unseen_visit(struct wlr_surface *surface, int x, int y, void *data) {
	struct unseen *unseen = data;
	if (wl_list_empty(&surface->current.frame_callback_list)) {
		return;
	}
	struct surface_seen at = {.surface = surface};
	if (!unseen->all) {
		wlr_scene_node_for_each_buffer(&unseen->window->surface_tree->node, own_visible, &at);
	}
	if (at.seen) {
		return;
	}
	unseen->awaited = true;
	if (unseen->now != NULL) {
		wlr_surface_send_frame_done(surface, unseen->now);
	}
}

static bool unseen_each(struct tw_window *window, const struct timespec *now) {
	struct unseen unseen = {.window = window, .now = now, .all = !window_visible(window)};
	wlr_xdg_surface_for_each_surface(window->xdg_toplevel->base, unseen_visit, &unseen);
	return unseen.awaited;
}

/* What is not seen of a window and waits to be told to draw is, soon. */
static void frames_ask(struct tw_agent_held *held) {
	if (held->window == NULL || held->frames_due || held->agent->server->locked) {
		return;
	}
	if (unseen_each(held->window, NULL)) {
		bool lively = held->sent_ms != 0 && now_ms() - held->sent_ms < LIVELY_MS;
		held->frames_due = true;
		wl_event_source_timer_update(held->frames,
			lively ? FRAME_MS : held->only_waited ? FRAME_WAITED_MS : FRAME_SLOW_MS);
	}
}

static int handle_frames(void *data) {
	struct tw_agent_held *held = data;
	held->frames_due = false;
	if (held->window != NULL && !held->agent->server->locked) {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		unseen_each(held->window, &now);
	}
	return 0;
}

bool agent_lively(const struct tw_server *server) {
	const struct tw_agent_held *held;
	if (server->agent == NULL) {
		return false;
	}
	wl_list_for_each(held, &server->agent->held, link) {
		if (held->window != NULL && held->sent_ms != 0 && now_ms() - held->sent_ms < LIVELY_MS &&
				window_visible(held->window)) {
			return true;
		}
	}
	return false;
}

/* --- At rest ------------------------------------------------------------------------ */

int agent_settle(struct tw_agent_held *held, struct tw_agent_request *request) {
	int64_t now = now_ms(), since = held->sent_ms != 0 ? held->sent_ms : request->since;
	int64_t limit = request->since + request->limit;
	int64_t due = held->drawn ? held->drawn_ms + request->quiet : since + request->first;
	bool locked = held->agent->server->locked;
	if (held->window != NULL && now < due && now < limit && !locked) {
		/* A window covered or put away since its last frame gets none. */
		frames_ask(held);
		return (int)((due < limit ? due : limit) - now);
	}
	enum tw_agent_window_v1_rest rest = held->window == NULL ? TW_AGENT_WINDOW_V1_REST_GONE :
		now < due || locked ? TW_AGENT_WINDOW_V1_REST_RESTLESS :
		held->drawn ? TW_AGENT_WINDOW_V1_REST_QUIET : TW_AGENT_WINDOW_V1_REST_UNCHANGED;
	tw_agent_window_v1_send_settled(held->resource, request->serial, rest, (uint32_t)(now - since));
	return 0;
}

static int handle_wait(void *data) {
	struct tw_agent_held *held = data;
	int64_t now = now_ms();
	int64_t since = held->drawn_ms > held->wait_ms ? held->drawn_ms : held->wait_ms;
	if (held->window == NULL || held->wait_quiet == 0 || held->agent->server->locked) {
		return 0;
	}
	if (now - since >= held->wait_quiet) {
		held->wait_quiet = 0;
		tw_agent_window_v1_send_rested(held->resource);
		return 0;
	}
	wl_event_source_timer_update(held->wait_timer, (int)(since + held->wait_quiet - now) + 1);
	return 0;
}

void agent_wait_reset(struct tw_agent_held *held) {
	uint32_t quiet = held->agent->server->locked ? 0 : held->wait_quiet;
	if (quiet && held->wait_timer == NULL) {
		held->wait_timer = wl_event_loop_add_timer(held->agent->server->loop, handle_wait, held);
		if (held->wait_timer == NULL) {
			wl_resource_post_no_memory(held->resource);
			return;
		}
	}
	if (held->wait_timer != NULL) {
		held->wait_ms = now_ms();
		wl_event_source_timer_update(held->wait_timer, (int)quiet);
	}
}

void agent_quiet(struct tw_agent_held *held) {
	if (held->window != NULL && !held->only_waited) {
		held->only_waited = true;
		agent_window_drawn(held->window);
	}
}

void agent_wait(struct tw_agent_held *held, uint32_t quiet) {
	enum { most = 600000 };
	if (held->window != NULL) {
		held->wait_quiet = quiet < most ? quiet : most;
		agent_wait_reset(held);
		agent_quiet(held);
	}
}

void agent_works(struct tw_agent_held *held) {
	if (held->only_waited) {
		held->only_waited = false;
		if (held->window != NULL) {
			agent_window_drawn(held->window);
		}
	}
}

/* --- Pictures ------------------------------------------------------------------------- */

/*
 * A picture is made of the window's surfaces by the renderer, wherever the
 * window is and whether anybody sees it, with its menus and nothing of tw's.
 *
 * It is read by a model, and small letters have to stay legible: drawn at a
 * third of their size with one look at the nearest four pixels they would
 * lose whole strokes. So what is made smaller is drawn at a size between one
 * and two and a half of the picture's for every halving, and halved: each
 * halving takes the mean of four pixels exactly.
 */
struct shot {
	struct wlr_renderer *renderer;
	struct wlr_render_pass *pass;
	double x, y;         /* of the part, in the coordinates of the window's surface */
	double wide, high;   /* pixels of the picture for one of the window's */
};

static void shot_surface(struct wlr_surface *surface, int x, int y, void *data) {
	const struct shot *shot = data;
	const struct wlr_surface_state *state = &surface->current;
	struct wlr_texture *texture = wlr_surface_get_texture(surface);
	if (texture == NULL || state->width <= 0 || state->height <= 0) {
		return;
	}
	struct wlr_box box = {
		.x = (int)lround((x - shot->x) * shot->wide),
		.y = (int)lround((y - shot->y) * shot->high),
	};
	box.width = (int)lround((x + state->width - shot->x) * shot->wide) - box.x;
	box.height = (int)lround((y + state->height - shot->y) * shot->high) - box.y;
	if (box.width <= 0 || box.height <= 0) {
		return;
	}
	struct wlr_fbox source;
	wlr_surface_get_buffer_source_box(surface, &source);

	/* The colours as the screen would show them (wlroots' scene/surface.c). */
	enum wlr_color_transfer_function curve = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
	struct wlr_color_primaries primaries;
	const struct wlr_image_description_v1_data *colours =
		wlr_surface_get_image_description_v1_data(surface);
	if (colours != NULL) {
		curve = wlr_color_manager_v1_transfer_function_to_wlr(colours->tf_named);
		wlr_color_primaries_from_named(&primaries,
			wlr_color_manager_v1_primaries_to_wlr(colours->primaries_named));
	}
	struct wlr_color_luminances from, to;
	wlr_color_transfer_function_get_default_luminance(curve, &from);
	wlr_color_transfer_function_get_default_luminance(WLR_COLOR_TRANSFER_FUNCTION_GAMMA22, &to);
	float brighter = (to.reference / from.reference) * (from.max / to.max);

	struct wlr_linux_drm_syncobj_surface_v1_state *sync =
		wlr_linux_drm_syncobj_v1_get_surface_state(surface);
	wlr_render_pass_add_texture(shot->pass, &(struct wlr_render_texture_options){
		.texture = texture,
		.src_box = source,
		.dst_box = box,
		.transform = wlr_output_transform_invert(state->transform),
		.filter_mode = WLR_SCALE_FILTER_BILINEAR,
		.blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
		.transfer_function = curve,
		.primaries = colours != NULL ? &primaries : NULL,
		.luminance_multiplier = &brighter,
		.wait_timeline = sync != NULL ? sync->acquire_timeline : NULL,
		.wait_point = sync != NULL ? sync->acquire_point : 0,
	});
}

static struct wlr_buffer *shot_buffer(struct tw_server *server, int width, int height) {
	const struct wlr_drm_format_set *formats = wlr_renderer_get_render_formats(server->renderer);
	const struct wlr_drm_format *format =
		formats != NULL ? wlr_drm_format_set_get(formats, DRM_FORMAT_XRGB8888) : NULL;
	return format != NULL ? wlr_allocator_create_buffer(server->allocator, width, height, format) :
		NULL;
}

/* Half as wide and high, each pixel the mean of the four it is made of. */
static struct wlr_buffer *shot_halve(struct tw_server *server, struct wlr_buffer *from) {
	struct wlr_buffer *to = shot_buffer(server, from->width / 2, from->height / 2);
	struct wlr_texture *texture =
		to != NULL ? wlr_texture_from_buffer(server->renderer, from) : NULL;
	struct wlr_render_pass *pass =
		texture != NULL ? wlr_renderer_begin_buffer_pass(server->renderer, to, NULL) : NULL;
	bool ok = pass != NULL;
	if (ok) {
		wlr_render_pass_add_texture(pass, &(struct wlr_render_texture_options){
			.texture = texture,
			.dst_box = {.width = to->width, .height = to->height},
			.filter_mode = WLR_SCALE_FILTER_BILINEAR,
			.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
		});
		ok = wlr_render_pass_submit(pass);
	}
	if (texture != NULL) {
		wlr_texture_destroy(texture);
	}
	if (!ok && to != NULL) {
		wlr_buffer_drop(to);
		to = NULL;
	}
	return to;
}

/* Into the client's memory. A file it made smaller meanwhile would kill
 * whoever writes past its end, so it is one that cannot be, or the picture
 * goes there by write(). */
static bool shot_write(struct wlr_texture *texture, int fd, uint32_t width, uint32_t height) {
	size_t size = (size_t)width * height * 4;
	struct stat file;
	if (fstat(fd, &file) != 0 || !S_ISREG(file.st_mode) || file.st_size < (off_t)size) {
		return false;
	}
	int seals = fcntl(fd, F_GET_SEALS);
	bool sealed = seals >= 0 && (seals & F_SEAL_SHRINK) != 0;
	void *memory = sealed ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) :
		malloc(size);
	if (memory == MAP_FAILED || memory == NULL) {
		return false;
	}
	bool ok = wlr_texture_read_pixels(texture, &(struct wlr_texture_read_pixels_options){
		.data = memory, .format = DRM_FORMAT_XRGB8888, .stride = width * 4});
	if (sealed) {
		munmap(memory, size);
		return ok;
	}
	for (size_t at = 0; ok && at < size;) {
		ssize_t wrote = pwrite(fd, (char *)memory + at, size - at, (off_t)at);
		ok = wrote > 0;
		at += ok ? (size_t)wrote : 0;
	}
	free(memory);
	return ok;
}

uint32_t agent_capture(struct tw_agent_held *held, const struct tw_agent_request *request) {
	enum { most = 8192 };
	struct tw_server *server = held->agent->server;
	struct wlr_box geometry = window_geometry(held->window);
	int width = (int)request->to_width, height = (int)request->to_height;
	if (request->width <= 0 || request->height <= 0 || request->width > most * 4 ||
			request->height > most * 4 || abs(request->x) > 1 << 20 || abs(request->y) > 1 << 20 ||
			request->to_width == 0 || request->to_height == 0 || request->to_width > most ||
			request->to_height > most) {
		return TW_AGENT_V1_STATUS_FAILED;
	}
	/* How many of the window's own pixels go into one of the picture's. */
	double scale = held->scale / 120.0, less_x = request->width * scale / width,
		less_y = request->height * scale / height;
	double less = less_x > less_y ? less_x : less_y;
	int halvings = less <= 1.02 ? 0 : 1;
	while (halvings > 0 && less / (1 << halvings) > 1.25 &&
			(width << (halvings + 1)) <= 2 * most && (height << (halvings + 1)) <= 2 * most) {
		halvings++;
	}
	struct shot shot = {
		.renderer = server->renderer,
		.x = geometry.x + request->x,
		.y = geometry.y + request->y,
		.wide = (double)(width << halvings) / request->width,
		.high = (double)(height << halvings) / request->height,
	};
	struct wlr_buffer *buffer = shot_buffer(server, width << halvings, height << halvings);
	shot.pass = buffer != NULL ? wlr_renderer_begin_buffer_pass(server->renderer, buffer, NULL) :
		NULL;
	bool ok = shot.pass != NULL;
	if (ok) {
		wlr_render_pass_add_rect(shot.pass, &(struct wlr_render_rect_options){
			.box = {.width = buffer->width, .height = buffer->height},
			.color = {.a = 1},
			.blend_mode = WLR_RENDER_BLEND_MODE_NONE,
		});
		wlr_xdg_surface_for_each_surface(held->window->xdg_toplevel->base, shot_surface, &shot);
		ok = wlr_render_pass_submit(shot.pass);
	}
	for (int i = 0; ok && i < halvings; i++) {
		struct wlr_buffer *half = shot_halve(server, buffer);
		wlr_buffer_drop(buffer);
		buffer = half;
		ok = half != NULL;
	}
	struct wlr_texture *texture = ok ? wlr_texture_from_buffer(server->renderer, buffer) : NULL;
	ok = texture != NULL &&
		shot_write(texture, request->fd, request->to_width, request->to_height);
	if (texture != NULL) {
		wlr_texture_destroy(texture);
	}
	if (buffer != NULL) {
		wlr_buffer_drop(buffer);
	}
	return ok ? TW_AGENT_V1_STATUS_OK : TW_AGENT_V1_STATUS_FAILED;
}

/* --- What the user sees ------------------------------------------------------------------ */

/*
 * An outline around the window, marks in it, and the agent's pointer. They are
 * buffers and not rectangles of the scene, as those take the mouse: a buffer
 * can say it is not there. They are in none of the pictures programs take of
 * the window, which have a scene of their own (window.c), and while one takes
 * the screen they are put away (agent_screens_taken()).
 */
struct picture { /* a few pixels of tw's own */
	struct wlr_buffer base;
	uint32_t pixels[];
};

static void picture_destroy(struct wlr_buffer *buffer) {
	struct picture *picture = wl_container_of(buffer, picture, base);
	wlr_buffer_finish(buffer);
	free(picture);
}

static bool picture_read(struct wlr_buffer *buffer, uint32_t flags, void **data,
		uint32_t *format, size_t *stride) {
	struct picture *picture = wl_container_of(buffer, picture, base);
	*data = picture->pixels;
	*format = DRM_FORMAT_ARGB8888;
	*stride = (size_t)buffer->width * 4;
	return (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) == 0;
}

static void picture_read_end(struct wlr_buffer *buffer) {
}

static const struct wlr_buffer_impl picture_impl = {
	.destroy = picture_destroy,
	.begin_data_ptr_access = picture_read,
	.end_data_ptr_access = picture_read_end,
};

static struct picture *picture_new(int width, int height) {
	struct picture *picture =
		calloc(1, sizeof(*picture) + (size_t)width * (size_t)height * sizeof(uint32_t));
	if (picture != NULL) {
		wlr_buffer_init(&picture->base, &picture_impl, width, height);
	}
	return picture;
}

static uint32_t pixel(const float colour[4]) {
	uint32_t value = 0;
	for (int i = 0; i < 4; i++) {
		float part = colour[(i + 3) % 4] * (i == 0 ? 1 : colour[3]);
		value = value << 8 | (uint32_t)lroundf(part * 255);
	}
	return value;
}

static struct wlr_buffer *picture_colour(const float colour[4]) {
	struct picture *picture = picture_new(1, 1);
	if (picture == NULL) {
		return NULL;
	}
	picture->pixels[0] = pixel(colour);
	return &picture->base;
}

/* The agent's pointer: an arrow in the outline's colour with a dark edge, so
 * that it is seen on anything and not taken for the user's. */
static struct wlr_buffer *picture_arrow(void) {
	static const char *const rows[] = {
		"X...........",
		"XX..........",
		"XoX.........",
		"XooX........",
		"XoooX.......",
		"XooooX......",
		"XoooooX.....",
		"XooooooX....",
		"XoooooooX...",
		"XooooooooX..",
		"XoooooooooX.",
		"XooooooXXXXX",
		"XoooXooX....",
		"XooX.XooX...",
		"XoX..XooX...",
		"XX....XooX..",
		"X.....XooX..",
		".......XX...",
	};
	int width = (int)strlen(rows[0]), height = LENGTH(rows);
	struct picture *picture = picture_new(width, height);
	if (picture == NULL) {
		return NULL;
	}
	static const float edge[4] = {0, 0, 0, 0.9f};
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			picture->pixels[y * width + x] = rows[y][x] == '.' ? 0 :
				pixel(rows[y][x] == 'X' ? edge : agent_outline_color);
		}
	}
	return &picture->base;
}

/* Locked for as long as the agent is there: the scene lets go of a buffer once
 * a renderer has a texture of it, and the next renderer (HDR, a reset of the
 * graphics card) makes its own. */
static struct wlr_buffer *picture_keep(struct wlr_buffer *picture) {
	if (picture != NULL) {
		wlr_buffer_lock(picture);
		wlr_buffer_drop(picture);
	}
	return picture;
}

static bool never(struct wlr_scene_buffer *buffer, double *sx, double *sy) {
	return false;
}

static struct wlr_scene_buffer *buffer_put(struct wlr_scene_tree *parent,
		struct wlr_buffer *picture) {
	struct wlr_scene_buffer *buffer = wlr_scene_buffer_create(parent, picture);
	if (buffer != NULL) {
		buffer->point_accepts_input = never;
		wlr_scene_buffer_set_filter_mode(buffer, WLR_SCALE_FILTER_NEAREST);
	}
	return buffer;
}

static void frame_remove(struct tw_agent_mark *mark) {
	for (size_t i = 0; i < LENGTH(mark->edges); i++) {
		if (mark->edges[i] != NULL) {
			wlr_scene_node_destroy(&mark->edges[i]->node);
		}
	}
	*mark = (struct tw_agent_mark){0};
}

/* Four edges inside the box, as far as they are in the part that is drawn. */
static void frame_put(struct tw_agent_held *held, struct tw_agent_mark *mark,
		struct wlr_buffer *colour, const struct wlr_box *part) {
	const struct wlr_box *box = &mark->box;
	int thick = agent_outline_width;
	const struct wlr_box edges[] = {
		{box->x, box->y, box->width, thick},
		{box->x, box->y + box->height - thick, box->width, thick},
		{box->x, box->y, thick, box->height},
		{box->x + box->width - thick, box->y, thick, box->height},
	};
	for (size_t i = 0; i < LENGTH(edges); i++) {
		if (mark->edges[i] == NULL) {
			mark->edges[i] = buffer_put(held->marks, colour);
		}
		if (mark->edges[i] == NULL) {
			continue;
		}
		struct wlr_box edge;
		bool drawn = wlr_box_intersection(&edge, &edges[i], part);
		wlr_scene_node_set_enabled(&mark->edges[i]->node, drawn);
		if (drawn) {
			wlr_scene_node_set_position(&mark->edges[i]->node, edge.x, edge.y);
			wlr_scene_buffer_set_dest_size(mark->edges[i], edge.width, edge.height);
		}
	}
}

/* The part of the window that is drawn, in its own pixels. */
static struct wlr_box window_part(const struct tw_window *window) {
	struct wlr_box geometry = window_geometry(window), part = window->clip;
	if (part.width < 0) {
		return (struct wlr_box){.width = geometry.width, .height = geometry.height};
	}
	part.x -= geometry.x;
	part.y -= geometry.y;
	return part;
}

void agent_window_drawn(struct tw_window *window) {
	struct tw_agent_held *held = window->held;
	if (held == NULL) {
		return;
	}
	/* A card of the overview is a small picture of the window, and marks of
	 * the window's own size would lie across it. */
	bool shown = window->mapped && !window->scaled && !held->agent->out_of_sight &&
		!held->only_waited;
	if (held->marks != NULL) {
		wlr_scene_node_set_enabled(&held->marks->node, shown);
	}
	if (held->arrow != NULL) {
		wlr_scene_node_set_enabled(&held->arrow->node, shown && held->arrow_put);
	}
	if (held->marks != NULL && shown) {
		struct wlr_box part = window_part(window);
		held->outline.box = window->floating ? part :
			(struct wlr_box){.width = window->width, .height = window->height};
		frame_put(held, &held->outline, held->agent->outline_colour, &part);
		for (size_t i = 0; i < LENGTH(held->mark); i++) {
			if (held->mark[i].box.width > 0) {
				frame_put(held, &held->mark[i], held->agent->mark_colour, &part);
			}
		}
	}
	frames_ask(held);
}

void agent_mark(struct tw_agent_held *held, uint32_t number, const struct wlr_box *box) {
	if (held->window == NULL || number >= LENGTH(held->mark)) {
		return;
	}
	struct tw_agent_mark *mark = &held->mark[number];
	if (box->width <= 0 || box->height <= 0) {
		frame_remove(mark);
		return;
	}
	mark->box = *box;
	agent_window_drawn(held->window);
}

void agent_arrow(struct tw_agent_held *held, int x, int y) {
	if (held->arrow == NULL) {
		return;
	}
	wlr_scene_node_set_position(&held->arrow->node, x, y);
	if (!held->arrow_put) {
		held->arrow_put = true;
		agent_window_drawn(held->window);
	}
}

/* --- Not in a picture of the screen ---------------------------------------------------- */

static void sight_change(struct tw_agent *agent, bool out_of_sight) {
	if (agent->out_of_sight != out_of_sight) {
		agent->out_of_sight = out_of_sight;
		struct tw_agent_held *held;
		wl_list_for_each(held, &agent->held, link) {
			if (held->window != NULL) {
				agent_window_drawn(held->window);
			}
		}
	}
}

static int handle_sight(void *data) {
	struct tw_agent *agent = data;
	sight_change(agent, agent->server->recordings > 0);
	return 0;
}

/* A recording goes on for a while (ext-image-copy-capture, counted in
 * window.c); a frame of wlr-screencopy is asked for, and taken as the output
 * next draws. */
void agent_screens_taken(struct tw_server *server) {
	struct tw_agent *agent = server->agent;
	if (agent == NULL || agent->sight_timer == NULL) {
		return;
	}
	if (server->recordings > 0) {
		sight_change(agent, true);
	} else if (server->screencopy != NULL && !wl_list_empty(&server->screencopy->frames)) {
		sight_change(agent, true);
		wl_event_source_timer_update(agent->sight_timer, SIGHT_MS);
	} else if (agent->recorded) {
		wl_event_source_timer_update(agent->sight_timer, SIGHT_MS);
	}
	agent->recorded = server->recordings > 0;
}

/* --- Beginning and end -------------------------------------------------------------------- */

bool agent_look_begin(struct tw_agent_held *held) {
	struct tw_agent *agent = held->agent;
	struct tw_window *window = held->window;
	if (agent->sight_timer == NULL) {
		agent->sight_timer = wl_event_loop_add_timer(agent->server->loop, handle_sight, agent);
		agent->outline_colour = picture_keep(picture_colour(agent_outline_color));
		agent->mark_colour = picture_keep(picture_colour(agent_mark_color));
		agent->arrow = picture_keep(picture_arrow());
	}
	agent_screens_taken(agent->server);
	held->frames = wl_event_loop_add_timer(agent->server->loop, handle_frames, held);
	if (held->frames == NULL || agent->sight_timer == NULL || agent->outline_colour == NULL ||
			agent->mark_colour == NULL || agent->arrow == NULL) {
		return false;
	}
	held->marks = wlr_scene_tree_create(window->scene_tree);
	held->arrow = buffer_put(window->popup_tree, agent->arrow);
	watch_add(held, window->xdg_toplevel->base->surface, false);
	say_size(held, true);
	say_menus(held, true);
	agent_window_drawn(window);
	return true;
}

void agent_look_end(struct tw_agent_held *held) {
	struct tw_agent_watch *watch, *next;
	wl_list_for_each_safe(watch, next, &held->watches, link) {
		watch_end(watch);
	}
	if (held->marks != NULL) {
		wlr_scene_node_destroy(&held->marks->node); /* and the marks in it */
	}
	if (held->arrow != NULL) {
		wlr_scene_node_destroy(&held->arrow->node);
	}
	held->marks = NULL;
	held->arrow = NULL;
	held->outline = (struct tw_agent_mark){0};
	memset(held->mark, 0, sizeof(held->mark));
	if (held->frames != NULL) {
		wl_event_source_remove(held->frames);
		held->frames = NULL;
	}
	if (held->wait_timer != NULL) {
		wl_event_source_remove(held->wait_timer);
		held->wait_timer = NULL;
	}
}

void agent_look_finish(struct tw_agent *agent) {
	if (agent->sight_timer != NULL) {
		wl_event_source_remove(agent->sight_timer);
	}
	wlr_buffer_unlock(agent->outline_colour);
	wlr_buffer_unlock(agent->mark_colour);
	wlr_buffer_unlock(agent->arrow);
}

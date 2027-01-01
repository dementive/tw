/*
 * One window: its client (xdg-shell), its nodes in the scene, the size and
 * state it is told, its menus and its title bar. Where it goes and whether it
 * has the focus is strip.c's business; this file carries that out, sending
 * the client only what has changed.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/edges.h>
#include <wlr/util/log.h>

#include "tw-windows-v1-protocol.h"
#include "tw.h"
#include "config.h"

#define ALL_EDGES (WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT)

struct tw_popup {
	struct tw_server *server;
	struct wlr_xdg_popup *xdg_popup;
	/* Its place in the scene, also in xdg_popup->base->data: NULL until it
	 * has one, and again once the tree is gone, whichever goes first, the
	 * popup or what it hangs from. */
	struct wlr_scene_tree *tree;
	struct wl_listener commit;
	struct wl_listener reposition;
	struct wl_listener destroy;
	struct wl_listener tree_destroy; /* linked while tree != NULL */
};

struct tw_window *window_from_toplevel(struct wlr_xdg_toplevel *toplevel) {
	struct wlr_scene_tree *tree = toplevel->base->data;
	return tree != NULL ? tree->node.data : NULL;
}

bool surface_visible(struct tw_server *server, struct wlr_surface *surface) {
	struct wlr_surface *root = wlr_surface_get_root_surface(surface);
	struct wlr_xdg_toplevel *toplevel = wlr_xdg_toplevel_try_from_wlr_surface(root);
	if (toplevel != NULL) {
		struct tw_window *window = window_from_toplevel(toplevel);
		return window != NULL && window->mapped && window->seen;
	}
	/* Layer surfaces stay in the scene behind the lock curtain and on a
	 * screen that is off; nobody sees them there either. */
	return wlr_layer_surface_v1_try_from_wlr_surface(root) != NULL && root->mapped &&
		screen_on(server);
}

/* The window or surface of a node the scene has found under a point. */
static struct tw_window *node_window(struct wlr_scene_node *node,
		struct wlr_surface **surface) {
	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_surface *scene_surface =
			wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
		if (scene_surface != NULL) {
			*surface = scene_surface->surface;
		}
	}
	for (struct wlr_scene_tree *tree = node->parent; tree != NULL; tree = tree->node.parent) {
		if (tree->node.data != NULL) {
			return tree->node.data;
		}
	}
	return NULL;
}

/* Whether a window that is drawn somewhere else is at this point, and which of
 * its surfaces: asked of its client's surfaces, not of the scene. Its menus
 * are not drawn meanwhile, and not there. */
static bool window_covers(struct tw_window *window, double lx, double ly,
		struct wlr_surface **surface, double *sx, double *sy) {
	struct wlr_box area, full, geometry = window_geometry(window);
	if (!window->seen || !output_boxes(window_output(window), &area, &full) ||
			!wlr_box_contains_point(&full, lx, ly)) {
		return false;
	}
	if (window->overviewed) {
		/* A card is the overview's, not its client's: only that it is there
		 * counts. */
		if (!wlr_box_contains_point(&window->overview_box, lx, ly)) {
			return false;
		}
		*surface = window->xdg_toplevel->base->surface;
		*sx = *sy = 0;
		return true;
	}
	double x = lx - window->to.x, y = ly - window->to.y;
	if (!window->floating &&
			(x < 0 || y < 0 || x >= window->width || y >= window->height)) {
		return false;
	}
	*surface = wlr_surface_surface_at(window->xdg_toplevel->base->surface,
		x + geometry.x, y + geometry.y, sx, sy);
	return *surface != NULL;
}

struct tw_window *window_at(struct tw_server *server, double lx, double ly,
		struct wlr_surface **surface, double *sx, double *sy) {
	bool drifts = false;
	struct tw_desk *desk;
	wl_list_for_each(desk, &server->desks, link) {
		drifts = drifts || desk->motion.left > 0;
	}
	struct wlr_scene_node *node;
	if (server->locked || (!drifts && server->dim_tree == NULL)) {
		/* While locked, only the lock screen can be pointed at. */
		struct wlr_scene_node *root = server->locked ?
			&server->lock_tree->node : &server->scene->tree.node;
		node = wlr_scene_node_at(root, lx, ly, sx, sy);
		return node != NULL ? node_window(node, surface) : NULL;
	}
	/* The scene knows where things are drawn. It is asked layer by layer, and
	 * within those of the windows one by one, for all but those that are drawn
	 * somewhere other than where they are, and the shade on a dimmed screen. */
	struct wlr_scene_node *layer, *child;
	wl_list_for_each_reverse(layer, &server->scene->tree.children, link) {
		if (server->dim_tree != NULL && layer == &server->dim_tree->node) {
			continue; /* seen through, and pointed through */
		}
		if (layer != &server->window_tree->node && layer != &server->fullscreen_tree->node &&
				layer != &server->float_tree->node) {
			node = wlr_scene_node_at(layer, lx, ly, sx, sy);
			if (node != NULL) {
				return node_window(node, surface);
			}
			continue;
		}
		wl_list_for_each_reverse(child, &wlr_scene_tree_from_node(layer)->children, link) {
			struct tw_window *window = child->data;
			if (window != NULL && window->drifting) {
				if (window_covers(window, lx, ly, surface, sx, sy)) {
					return window;
				}
				continue;
			}
			node = wlr_scene_node_at(child, lx, ly, sx, sy);
			if (node != NULL) {
				return node_window(node, surface);
			}
		}
	}
	return NULL;
}

struct origin_look {
	struct wlr_surface *surface;
	bool found;
	int x, y;
};

/* wlroots draws each surface as a buffer node inside a tree at the surface's
 * origin, offset from it only by the clip (window_update_clip()). */
static void origin_find(struct wlr_scene_buffer *buffer, int lx, int ly, void *data) {
	struct origin_look *look = data;
	if (look->found) {
		return;
	}
	struct wlr_scene_surface *scene_surface = wlr_scene_surface_try_from_buffer(buffer);
	if (scene_surface != NULL && scene_surface->surface == look->surface) {
		look->found = true;
		look->x = lx - buffer->node.x;
		look->y = ly - buffer->node.y;
	}
}

bool surface_origin(struct tw_server *server, struct wlr_surface *surface, int *x, int *y) {
	struct wlr_surface *root = wlr_surface_get_root_surface(surface);
	struct wlr_xdg_toplevel *toplevel = wlr_xdg_toplevel_try_from_wlr_surface(root);
	struct tw_window *window = toplevel != NULL ? window_from_toplevel(toplevel) : NULL;
	if (window != NULL && window->drifting) {
		struct wlr_box geometry = window_geometry(window);
		*x = (int)window->to.x - geometry.x;
		*y = (int)window->to.y - geometry.y;
		struct wlr_subsurface *sub;
		while ((sub = wlr_subsurface_try_from_wlr_surface(surface)) != NULL) {
			*x += sub->current.x;
			*y += sub->current.y;
			surface = sub->parent;
		}
		return window->seen;
	}
	struct origin_look look = {.surface = surface};
	struct wlr_scene_node *node = &server->scene->tree.node;
	int ox = 0, oy = 0;
	if (window != NULL && window->surface_tree != NULL) {
		node = &window->surface_tree->node;
		if (!wlr_scene_node_coords(node, &ox, &oy)) {
			return false;
		}
		ox -= node->x;
		oy -= node->y;
	}
	wlr_scene_node_for_each_buffer(node, origin_find, &look);
	look.x += ox;
	look.y += oy;
	*x = look.x;
	*y = look.y;
	return look.found;
}

/* --- What the window is told, and how it is drawn --------------------------- */

/* Moves the scene node to the tree for what the window is now (dialog,
 * fullscreen, or tiled). */
static void window_restack(struct tw_window *window) {
	struct tw_server *server = window->server;
	struct wlr_scene_tree *layer = server->window_tree;
	if (window->overviewed) {
		/* Above the top layer? No: in the overview even a fullscreen
		 * window is an ordinary card under the bars. One being carried is
		 * above the other cards, but still under the bars. */
		if (window->overview_raised) {
			layer = server->float_tree;
		} else {
			layer = window->floating ? server->float_tree : server->window_tree;
		}
	} else if (window->floating) {
		layer = server->float_tree;
	} else if (window->fullscreen_applied) {
		layer = server->fullscreen_tree;
	}
	wlr_scene_node_reparent(&window->scene_tree->node, layer);
}

/* Draws the window, at x,y. */
static void window_move(struct tw_window *window, int x, int y, double zoom) {
	wlr_scene_node_set_position(&window->scene_tree->node, x, y);
	window->drawn = (struct tw_spot){x, y, zoom};
	window->drawn_on = window->workspace->desk;
}

/* Has the window and its menus in the picture, or leaves them out. Its menus
 * stay out while it is a card or is on its way. */
static void window_draw(struct tw_window *window) {
	bool visible = window->trim.width != 0 && window->trim.height != 0;
	wlr_scene_node_set_enabled(&window->scene_tree->node,
		(window->seen || window->drifting) && visible);
	wlr_scene_node_set_enabled(&window->popup_tree->node,
		window->seen && !window->drifting && !window->overviewed);
	agent_window_drawn(window);
}

void window_apply_fullscreen(struct tw_window *window) {
	if (window->fullscreen_applied == window->fullscreen) {
		return;
	}
	window->fullscreen_applied = window->fullscreen;
	window_restack(window);
	wlr_xdg_toplevel_set_fullscreen(window->xdg_toplevel, window->fullscreen);
}

struct wlr_box window_geometry(const struct tw_window *window) {
	enum { most = 1 << 16 };
	struct wlr_box box = window->xdg_toplevel->base->geometry;
	box.x = box.x < -most ? -most : box.x > most ? most : box.x;
	box.y = box.y < -most ? -most : box.y > most ? most : box.y;
	box.width = box.width > most ? most : box.width;
	box.height = box.height > most ? most : box.height;
	return box;
}

static int at_least_zero(int value) {
	return value > 0 ? value : 0;
}

/* A client may ignore the size it was given; never let a tiled window draw
 * outside its box, or outside its output. The clip is in surface
 * coordinates, hence the geometry offset. A dialog is not clipped: it has no
 * neighbours, its size is its own, and the shadow it draws outside its
 * geometry is meant to be seen. window->clip is then NO_CLIP, which is also
 * what a window starts from, mapped or not, with no clip set. It has a width
 * no clip can have: any two empty boxes are equal to wlr_box_equal(), and an
 * empty clip is a window switched off. */
#define NO_CLIP ((struct wlr_box){0, 0, -1, -1})

static bool clip_equal(const struct wlr_box *a, const struct wlr_box *b) {
	return a->x == b->x && a->y == b->y && a->width == b->width && a->height == b->height;
}

static struct wlr_box window_clip_box(const struct tw_window *window) {
	const struct wlr_box *trim = &window->trim;
	if (window->floating && trim->width < 0) {
		return NO_CLIP;
	}
	struct wlr_box clip = *trim;
	if (!window->floating) {
		clip = (struct wlr_box){
			.x = window->cut_left,
			.width = at_least_zero(window->width - window->cut_left - window->cut_right),
			.height = at_least_zero(window->height - window->cut_bottom),
		};
		if (trim->width >= 0 && !wlr_box_intersection(&clip, &clip, trim)) {
			clip = (struct wlr_box){0};
		}
	}
	struct wlr_box geometry = window_geometry(window);
	clip.x += geometry.x;
	clip.y += geometry.y;
	return clip;
}

static void window_update_clip(struct tw_window *window) {
	struct wlr_box clip = window_clip_box(window);
	if (clip_equal(&clip, &window->clip)) {
		return;
	}
	window->clip = clip;
	if (clip.width < 0) {
		wlr_scene_node_set_enabled(&window->surface_tree->node, true);
		wlr_scene_subsurface_tree_set_clip(&window->surface_tree->node, NULL);
		agent_window_drawn(window);
		return;
	}
	/* An empty clip would mean "do not clip": a window cut off entirely is
	 * left out of the picture instead. */
	bool visible = clip.width > 0 && clip.height > 0;
	/* The new clip first: switched on with the one from before, it would
	 * be drawn, for a moment, where that one let it. */
	if (visible) {
		wlr_scene_subsurface_tree_set_clip(&window->surface_tree->node, &clip);
	}
	wlr_scene_node_set_enabled(&window->surface_tree->node, visible);
	agent_window_drawn(window);
}

/* Records the window's size. With `configure` the client is also asked for
 * that size; a floating window picks its own. */
static void window_resize(struct tw_window *window, int width, int height, bool configure) {
	if (window->width == width && window->height == height) {
		return;
	}
	window->width = width;
	window->height = height;
	if (configure) {
		wlr_xdg_toplevel_set_size(window->xdg_toplevel, width, height);
	}
}

/*
 * The overview's scaling. wlroots' scene has no per-node scale, but a buffer
 * can be drawn at another destination size, and a node can be moved. So every
 * node under the window's surface tree has its position scaled, and every
 * buffer its destination size, by the card's zoom. wlroots resets a surface
 * buffer's destination on each commit and moves subsurface nodes back, so the
 * unscaled values are remembered here and re-applied before each frame.
 *
 * The cache holds only the nodes that exist right now. A walk takes what it
 * sees in order and the rest is dropped without being touched, since a client may
 * destroy a subsurface at any time.
 */
struct tw_overview_node {
	struct wl_list link; /* tw_window.overview_nodes */
	struct wlr_scene_node *node;
	bool buffer;
	double zoom;
	int base_x, base_y, applied_x, applied_y;
	int base_w, base_h, applied_w, applied_h;
};

static struct tw_overview_node *overview_node_find(struct wl_list *old,
		struct wlr_scene_node *node) {
	struct tw_overview_node *entry;
	wl_list_for_each(entry, old, link) {
		/* An address can be reused by a node of another type before the
		 * next walk drops the entry for the node that had it. */
		if (entry->node == node && entry->buffer == (node->type == WLR_SCENE_NODE_BUFFER)) {
			wl_list_remove(&entry->link);
			return entry;
		}
	}
	return NULL;
}

static void overview_node_apply(struct tw_overview_node *entry, double zoom) {
	/* A position wlroots put back is adopted as the unscaled one; the value
	 * written by this function is left alone. */
	bool resized = entry->zoom != zoom;
	entry->zoom = zoom;
	bool moved = entry->node->x != entry->applied_x || entry->node->y != entry->applied_y;
	if (moved) {
		entry->base_x = entry->node->x;
		entry->base_y = entry->node->y;
	}
	if (resized || moved) {
		int x = (int)lround(entry->base_x * zoom);
		int y = (int)lround(entry->base_y * zoom);
		wlr_scene_node_set_position(entry->node, x, y);
		entry->applied_x = x;
		entry->applied_y = y;
	}
	if (!entry->buffer) {
		return;
	}
	struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(entry->node);
	bool changed = buffer->dst_width != entry->applied_w || buffer->dst_height != entry->applied_h;
	if (changed) {
		entry->base_w = buffer->dst_width;
		entry->base_h = buffer->dst_height;
	}
	if (resized || changed) {
		int width = (int)lround(entry->base_w * zoom);
		int height = (int)lround(entry->base_h * zoom);
		/* Never down to 0: wlroots takes that for the buffer's own size. */
		width = width < 1 && entry->base_w > 0 ? 1 : width;
		height = height < 1 && entry->base_h > 0 ? 1 : height;
		wlr_scene_buffer_set_dest_size(buffer, width, height);
		entry->applied_w = width;
		entry->applied_h = height;
	}
	/* The opaque region is not scaled with it: it would reach past what is
	 * drawn, and what is behind would be left out there. None at all is
	 * right until the next commit, which puts the client's back. */
	if (zoom != 1.0 && pixman_region32_not_empty(&buffer->opaque_region)) {
		pixman_region32_t none;
		pixman_region32_init(&none);
		wlr_scene_buffer_set_opaque_region(buffer, &none);
		pixman_region32_fini(&none);
	}
}

/* Consume the previous walk in order. With an unchanged tree the first
 * entry always matches. New and reordered children can still search ahead. */
static void overview_walk(struct wl_list *old, struct wl_list *keep,
		struct wlr_scene_node *node, double zoom) {
	struct tw_overview_node *entry = overview_node_find(old, node);
	if (entry == NULL && keep != NULL) {
		entry = calloc(1, sizeof(*entry));
		if (entry == NULL) {
			wlr_log(WLR_ERROR, "out of memory: a window cannot be scaled");
			return;
		}
		entry->node = node;
		entry->buffer = node->type == WLR_SCENE_NODE_BUFFER;
		if (entry->buffer) {
			struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(node);
			entry->base_w = buffer->dst_width;
			entry->base_h = buffer->dst_height;
			entry->applied_w = entry->base_w;
			entry->applied_h = entry->base_h;
		}
		entry->base_x = node->x;
		entry->base_y = node->y;
		entry->applied_x = node->x;
		entry->applied_y = node->y;
	}
	if (entry != NULL) {
		overview_node_apply(entry, zoom);
		if (keep != NULL) {
			wl_list_insert(keep->prev, &entry->link);
		} else {
			free(entry);
		}
	}
	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_node *child;
		wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
			overview_walk(old, keep, child, zoom);
		}
	}
}

static void overview_apply(struct tw_window *window, double zoom, bool restore) {
	struct wl_list old;
	wl_list_init(&old);
	wl_list_insert_list(&old, &window->overview_nodes);
	wl_list_init(&window->overview_nodes);
	overview_walk(&old, restore ? NULL : &window->overview_nodes, &window->surface_tree->node, zoom);
	struct tw_overview_node *entry, *tmp;
	wl_list_for_each_safe(entry, tmp, &old, link) {
		wl_list_remove(&entry->link);
		free(entry);
	}
}

/* Draws the window's surfaces at `zoom` of their size. */
static void window_zoom(struct tw_window *window, double zoom) {
	if (!window->scaled) {
		window->scaled = true;
		wl_list_insert(&window->server->scaled, &window->overview_link);
	}
	overview_apply(window, zoom, false);
}

static void window_unscale(struct tw_window *window) {
	window_overview_dim(window, false);
	if (!window->scaled) {
		return;
	}
	/* Only the nodes still in the tree are touched; one the client has
	 * destroyed since the last frame is dropped unseen. A walk at zoom 1
	 * puts back every position and every destination size. The size must
	 * not be reset to 0x0 ("the buffer's own size") instead: wlroots sets
	 * it only when the surface commits, so a window that does not commit
	 * before the next overview would have 0x0 taken for its real size and
	 * be drawn unscaled there. */
	overview_apply(window, 1.0, true);
	wl_list_remove(&window->overview_link);
	window->scaled = false;
}

/* The shade over the window as large as that is drawn, and as dark as the
 * overview is open. */
static void window_shade(struct tw_window *window) {
	if (window->overview_dim == NULL) {
		return;
	}
	struct wlr_box box = {0, 0, window->overview_box.width, window->overview_box.height};
	if (window->drifting) {
		double zoom = window->drawn.zoom;
		box.width = (int)lround(window->width * zoom);
		box.height = (int)lround(window->height * zoom);
		if (window->trim.width >= 0) {
			struct wlr_box trim = {(int)ceil(window->trim.x * zoom),
				(int)ceil(window->trim.y * zoom), (int)floor(window->trim.width * zoom),
				(int)floor(window->trim.height * zoom)};
			wlr_box_intersection(&box, &box, &trim);
		}
	}
	const float *dim = overview_dim_color;
	float shade = (float)window->workspace->desk->motion.shade;
	wlr_scene_node_set_position(&window->overview_dim->node, box.x, box.y);
	wlr_scene_rect_set_size(window->overview_dim, box.width, box.height);
	wlr_scene_rect_set_color(window->overview_dim,
		(float[4]){dim[0] * shade, dim[1] * shade, dim[2] * shade, dim[3] * shade});
}

/*
 * A window on its way.
 *
 * When a workspace slides in or the overview opens or closes (strip.c,
 * "Motion"), every window is at once where it will be: `to`. What moves is the
 * drawing: from where it was drawn, less and less far from its place, as
 * tw_desk.motion.left goes to 0. One that was on its way already sets off from
 * wherever it had got to.
 */

/* Whether it is drawn away from its place. A window that has come from the
 * monitor of another desk is not: it is simply there. */
static bool window_drifts(const struct tw_window *window) {
	const struct tw_desk *desk = window->workspace != NULL ? window->workspace->desk : NULL;
	return desk != NULL && desk->motion.left > 0 &&
		(window->drawn_on == NULL || window->drawn_on == desk) &&
		(window->away.x != 0 || window->away.y != 0 || window->away.zoom != 0);
}

void window_departs(struct tw_window *window, const struct tw_spot *start) {
	window->departs = true;
	window->start = start != NULL ? *start : window->drawn;
}

/* Its place, from now on. */
static void window_goes(struct tw_window *window, struct tw_spot to) {
	window->to = to;
	if (window->drawn_on != NULL && window->drawn_on != window->workspace->desk) {
		window->departs = false;
		window->away = (struct tw_spot){0};
	}
	if (window->departs) {
		window->departs = false;
		window->away = tw_spot_away(window->start, to);
	}
}

/* Draws the window as far on its way as it is. Out of the picture while it is
 * changed: it is told of no monitor it would touch half way through, and what
 * it covered and covers is worked out once. */
static void window_put(struct tw_window *window) {
	const struct tw_desk *desk = window->workspace->desk;
	struct wlr_box area, full;
	window->drifting = window_drifts(window);
	struct tw_spot at = window->drifting ?
		tw_spot_at(window->to, window->away, desk->motion.left) : window->to;
	int x = (int)lround(at.x), y = (int)lround(at.y);

	wlr_scene_node_set_enabled(&window->scene_tree->node, false);
	if (window->scaled) {
		window_zoom(window, 1.0); /* the clip is reckoned at its own size */
	}
	window->trim = NO_CLIP;
	if (window->drifting && wl_list_length(&window->server->output_layout->outputs) > 1 &&
			output_boxes(desk->output, &area, &full)) {
		struct tw_box trim = tw_spot_trim((struct tw_box){full.x, full.y, full.width,
			full.height}, x, y, at.zoom);
		window->trim = (struct wlr_box){trim.x, trim.y, trim.width, trim.height};
	}
	window_update_clip(window);
	if (window->overviewed || at.zoom != 1.0) {
		window_zoom(window, at.zoom);
	} else {
		window_unscale(window);
	}
	window_move(window, x, y, at.zoom);
	window_shade(window);
	window_draw(window);
}

void window_step(struct tw_window *window) {
	const struct tw_desk *desk = window->workspace->desk;
	if (!window->drifting) {
		return;
	}
	struct tw_spot at = tw_spot_at(window->to, window->away, desk->motion.left);
	if (lround(at.x) != lround(window->drawn.x) || lround(at.y) != lround(window->drawn.y) ||
			at.zoom != window->drawn.zoom) {
		window_put(window);
	}
}

/* It is not drawn, and on its way nowhere. */
static void window_hide(struct tw_window *window) {
	window->drifting = window->departs = false;
	window->away = (struct tw_spot){0};
	window->drawn_on = NULL;
	window_draw(window);
	if (!window->overviewed) {
		window_unscale(window);
	}
	window->trim = NO_CLIP;
}

void window_leaves(struct tw_window *window, int x, int y) {
	window_departs(window, NULL);
	window_goes(window, (struct tw_spot){x, y, 1.0});
	window->seen = false;
	window_put(window);
}

void window_fit(struct tw_window *window, int width, int height, bool configure) {
	window_resize(window, width, height, configure);
	window->cut_left = window->cut_right = window->cut_bottom = 0;
}

void window_place(struct tw_window *window, const struct wlr_box *box, bool configure,
		int hide, const struct wlr_box *monitor) {
	int left = 0, right = hide;
	if (monitor != NULL) {
		int past = box->x + box->width - (monitor->x + monitor->width);
		left = at_least_zero(monitor->x - box->x);
		right = past > hide ? past : hide;
	}
	window_resize(window, box->width, box->height, configure);
	window_goes(window, (struct tw_spot){box->x, box->y, 1.0});
	wlr_scene_node_set_position(&window->popup_tree->node, box->x, box->y);
	bool drifts = window_drifts(window);
	if (drifts || window->drifting || window->scaled) {
		/* On its way it is cut where it is drawn, not where it will be. */
		window->cut_left = drifts ? 0 : left;
		window->cut_right = drifts ? hide : right;
		window_put(window);
		return;
	}
	/* Cut by the more of what it was and what it will be while it moves,
	 * and loosened only once there. Otherwise it would be drawn for a
	 * moment past the edge of its monitor, and be told it entered the one
	 * beside it. */
	window->cut_left = left > window->cut_left ? left : window->cut_left;
	window->cut_right = right > window->cut_right ? right : window->cut_right;
	window_update_clip(window);
	window_move(window, box->x, box->y, 1.0);
	window->cut_left = left;
	window->cut_right = right;
	window_update_clip(window);
	agent_window_drawn(window);
}

/*
 * A dialog picks its own size, and may pick one the screen has no room for:
 * GTK's file dialog takes 1203x970 on a laptop whose screen is 864 high, with
 * its buttons past the edge. One that can be resized is asked, once for each
 * size, to be no larger than the room there is.
 */
static void window_hold(struct tw_window *window, const struct wlr_box *area,
		const struct wlr_box *geometry) {
	const struct wlr_xdg_toplevel_state *state = &window->xdg_toplevel->current;
	int room_x = area->width - 2 * gap, room_y = area->height - 2 * gap;
	int width = geometry->width, height = geometry->height;
	if (window->fit_width > 0 && width > 0 && height > 0 && width <= room_x && height <= room_y &&
			(width != window->fit_width || height != window->fit_height)) {
		/* It has taken a size of its own that fits. The one it was asked for
		 * would go out again with the next change of its state, and it would
		 * grow back to that as the focus moves. */
		window->fit_width = window->fit_height = 0;
		wlr_xdg_toplevel_set_size(window->xdg_toplevel, width, height);
		return;
	}
	if ((width <= room_x && height <= room_y) || (state->min_width > 0 &&
			state->min_width == state->max_width && state->min_height == state->max_height)) {
		return;
	}
	/* Never below what it says it needs. */
	int least_x = state->min_width > room_x ? state->min_width : room_x;
	int least_y = state->min_height > room_y ? state->min_height : room_y;
	width = width < least_x ? width : least_x;
	height = height < least_y ? height : least_y;
	if (width <= 0 || height <= 0 ||
			(width == geometry->width && height == geometry->height) ||
			(width == window->fit_width && height == window->fit_height)) {
		return;
	}
	window->fit_width = width;
	window->fit_height = height;
	wlr_xdg_toplevel_set_size(window->xdg_toplevel, width, height);
}

struct wlr_box window_floating_box(const struct tw_window *window, const struct wlr_box *area) {
	struct wlr_box geometry = window_geometry(window);
	int width = geometry.width > 0 ? geometry.width : 1;
	int height = geometry.height > 0 ? geometry.height : 1;
	int left = area->x + gap, right = area->x + area->width - gap - width;
	int top = area->y + gap, bottom = area->y + area->height - gap - height;
	int x = area->x + (area->width - width) / 2;
	int y = area->y + (area->height - height) / 2;
	const struct tw_window *over = window->opening.agents && window->pin == TW_PIN_NONE ?
		window_by_id(window->server, window->opening.beside) : NULL;
	if (over != NULL && over->workspace == window->workspace) {
		/* One the agent opened, until the user goes to it: over the window it
		 * works in and not over what the user looks at. */
		x = (int)over->to.x + (over->width - width) / 2;
		y = (int)over->to.y + (over->height - height) / 2;
		x = x + width > area->x + area->width ? area->x + area->width - width : x;
		y = y + height > area->y + area->height ? area->y + area->height - height : y;
	}
	switch (window->pin) {
	case TW_PIN_NONE:
		break;
	case TW_PIN_TOP_LEFT:
		x = left;
		y = top;
		break;
	case TW_PIN_TOP_RIGHT:
		x = right;
		y = top;
		break;
	case TW_PIN_BOTTOM_LEFT:
		x = left;
		y = bottom;
		break;
	case TW_PIN_BOTTOM_RIGHT:
		x = right;
		y = bottom;
		break;
	}
	return (struct wlr_box){x > area->x ? x : area->x, y > area->y ? y : area->y, width, height};
}

void window_place_floating(struct tw_window *window, const struct wlr_box *area) {
	struct wlr_box geometry = window_geometry(window);
	window_hold(window, area, &geometry);
	struct wlr_box box = window_floating_box(window, area);
	window_place(window, &box, false, 0, NULL);
}

/* Tells the window whether it is `wanted` awake or may stop drawing. */
static void window_suspend(struct tw_window *window, bool wanted) {
	/* Being recorded, or worked in by the agent, it is seen even off screen. */
	wanted = wanted || window->captures > 0 || agent_window_wanted(window);
	if (window->suspended != wanted) {
		return;
	}
	window->suspended = !wanted;
	/* An older client has no such state: wlroots leaves it out, but sends
	 * a configure all the same, waking a hidden program for nothing. */
	if (wl_resource_get_version(window->xdg_toplevel->resource) >=
			XDG_TOPLEVEL_STATE_SUSPENDED_SINCE_VERSION) {
		wlr_xdg_toplevel_set_suspended(window->xdg_toplevel, !wanted);
	}
}

void window_show(struct tw_window *window, bool on_screen, bool wanted) {
	const struct tw_workspace *workspace = window->workspace;
	window->seen = on_screen;
	if (!on_screen && window_drifts(window) && (workspace->leaving ||
			workspace == &workspace->desk->workspaces[workspace->desk->shown])) {
		/* On its way out of sight: put away once it is there. One sent to
		 * a workspace that is not on the screen at all is just gone. */
		if (wanted) {
			window_suspend(window, true);
		}
		return;
	}
	window_suspend(window, wanted);
	if (on_screen) {
		window_draw(window);
	} else {
		window_hide(window);
	}
}

void window_scale(struct tw_window *window, const struct wlr_box *box, double zoom) {
	if (!window->overviewed) {
		window->overviewed = true;
		window_restack(window);
	}
	window->overview_box = *box;
	window->overview_zoom = zoom;
	window_goes(window, (struct tw_spot){box->x, box->y, zoom});
	struct wlr_box clip = window_clip_box(window);
	if (window_drifts(window) || window->drifting || !clip_equal(&clip, &window->clip)) {
		window_put(window);
		return;
	}
	/* Made small before it is moved: at full size at its card's place it
	 * could reach the monitor beside, and be told it entered it. */
	window_zoom(window, zoom);
	window_move(window, box->x, box->y, zoom);
	window_shade(window);
}

void window_scale_apply(struct tw_window *window) {
	if (!window->scaled || !window->scene_tree->node.enabled) {
		/* A card off screen draws nothing and its client is suspended.
		 * The card's next placement re-scales it anyway. */
		return;
	}
	window_zoom(window, window->drawn.zoom);
}

void window_uncard(struct tw_window *window) {
	if (window->overviewed) {
		window->overviewed = window->overview_raised = false;
		window_restack(window);
	}
}

void window_overview_dim(struct tw_window *window, bool dimmed) {
	if (!dimmed || overview_dim_color[3] <= 0) {
		if (window->overview_dim != NULL) {
			wlr_scene_node_destroy(&window->overview_dim->node);
			window->overview_dim = NULL;
		}
		return;
	}
	/* In the window's own tree, above its surfaces, so that it goes where
	 * the window goes; the walk that scales them does not reach it. */
	if (window->overview_dim == NULL) {
		window->overview_dim = wlr_scene_rect_create(window->scene_tree, 0, 0,
			(float[4]){0});
	}
	window_shade(window);
}

void window_overview_raise(struct tw_window *window, bool raised) {
	if (window->overview_raised == raised) {
		return;
	}
	window->overview_raised = raised;
	window_restack(window);
	if (raised) {
		wlr_scene_node_raise_to_top(&window->scene_tree->node);
	}
}

void window_show_overview(struct tw_window *window, bool on_screen, bool wanted) {
	/* A card shows the window, never its menus (window_draw()). */
	window->seen = on_screen;
	window_draw(window);
	window_suspend(window, wanted);
}

void window_set_floating(struct tw_window *window, bool floating) {
	window->floating = floating;
	window_restack(window);
	/* A tiled window is told so, and draws no shadow or rounded corners
	 * where it meets its neighbours; a dialog keeps its own. */
	wlr_xdg_toplevel_set_tiled(window->xdg_toplevel, floating ? WLR_EDGE_NONE : ALL_EDGES);
	/* A dialog was last told 0x0, whatever size window_place_floating() recorded
	 * for it since, so a window going into the strip is sent its size by
	 * the next window_place() even if it happens to match. */
	window->width = window->height = 0;
	window->fit_width = window->fit_height = 0;
	if (floating) {
		/* Its size is its own from now on; window_place_floating() records it. */
		window->cut_left = window->cut_right = window->cut_bottom = 0;
		wlr_xdg_toplevel_set_size(window->xdg_toplevel, 0, 0);
	}
}

/* The first rule that matches what the window has told us so far. */
static const struct tw_rule *rule_find(const struct wlr_xdg_toplevel *toplevel) {
	for (size_t i = 0; i < LENGTH(window_rules); i++) {
		const struct tw_rule *rule = &window_rules[i];
		if (rule->app_id != NULL &&
				(toplevel->app_id == NULL || strcmp(rule->app_id, toplevel->app_id) != 0)) {
			continue;
		}
		if (rule->title != NULL &&
				(toplevel->title == NULL || strstr(toplevel->title, rule->title) == NULL)) {
			continue;
		}
		return rule;
	}
	return NULL;
}

/* A dialog: has a parent, or cannot be resized. */
static bool wants_float(struct wlr_xdg_toplevel *toplevel) {
	const struct wlr_xdg_toplevel_state *state = &toplevel->current;
	return toplevel->parent != NULL ||
		(state->min_width > 0 && state->min_height > 0 &&
		state->min_width == state->max_width && state->min_height == state->max_height);
}

/* --- The window list and window capture ------------------------------------- */

/*
 * A screen recorder (OBS through xdg-desktop-portal-wlr) offers the windows
 * of ext-foreign-toplevel-list to choose from, and records the one chosen
 * through a capture source made for it. The source draws a scene of its own
 * that holds this window alone, so that what covers the window, or its being
 * scrolled off screen, does not show in the recording; the client draws for
 * that scene as for an output. Nothing of it exists until a recorder asks.
 */
struct tw_capture {
	struct tw_server *server;
	struct tw_window *window; /* NULL: of an output */
	struct wl_listener destroy;
};

static void window_capture_stop(struct tw_window *window) {
	if (window->capture_scene == NULL) {
		return;
	}
	/* Takes the source along, which ends its recordings: their destroy
	 * handlers below run before this returns. */
	wl_list_remove(&window->capture_link);
	wlr_scene_node_destroy(&window->capture_scene->tree.node);
	window->capture_scene = NULL;
	window->capture_source = NULL;
}

void windows_capture_stop(struct tw_server *server) {
	struct tw_window *window, *tmp;
	wl_list_for_each_safe(window, tmp, &server->captured, capture_link) {
		window_capture_stop(window);
	}
}

static bool window_capture_start(struct tw_window *window) {
	struct tw_server *server = window->server;
	struct wlr_scene *scene = wlr_scene_create();
	if (scene == NULL) {
		return false;
	}
	struct wlr_ext_image_capture_source_v1 *source = NULL;
	if (wlr_scene_xdg_surface_create(&scene->tree, window->xdg_toplevel->base) != NULL) {
		source = wlr_ext_image_capture_source_v1_create_with_scene_node(&scene->tree.node,
			server->loop, server->allocator, server->renderer);
	}
	if (source == NULL) {
		wlr_scene_node_destroy(&scene->tree.node);
		return false;
	}
	window->capture_scene = scene;
	window->capture_source = source;
	wl_list_insert(&server->captured, &window->capture_link);
	return true;
}

static void handle_capture_request(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_capture_request);
	struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request *request = data;
	/* A handle exists only while its window is mapped. */
	struct tw_window *window = request->toplevel_handle->data;
	struct wlr_ext_image_capture_source_v1 *source = NULL;
	/* The curtain hides nothing from this: the window draws into a scene of
	 * its own. Locked, nobody gets a source. */
	if (!server->locked) {
		if (window->capture_scene == NULL && !window_capture_start(window)) {
			wlr_log(WLR_ERROR, "out of memory, a window cannot be recorded");
		}
		source = window->capture_source;
	}
	/* Without a source the recorder gets one that records nothing. */
	wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(request, source);
}

static void capture_count(struct tw_capture *capture, int change) {
	struct tw_window *window = capture->window;
	if (window == NULL) {
		capture->server->recordings += change;
		agent_screens_taken(capture->server);
		return;
	}
	/* The first keeps it awake off screen, the last lets it suspend again.
	 * Unmapping already arranges the strip. */
	bool was_recorded = window->captures > 0;
	window->captures += change;
	if (was_recorded != (window->captures > 0) && window->mapped) {
		window->workspace->asleep = false;
		strip_arrange(capture->server);
	}
}

static void handle_capture_destroy(struct wl_listener *listener, void *data) {
	struct tw_capture *capture = wl_container_of(listener, capture, destroy);
	wl_list_remove(&capture->destroy.link);
	capture_count(capture, -1);
	free(capture);
}

/* A recording begins, of an output or of a window. */
static void handle_capture_session(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_capture_session);
	struct wlr_ext_image_copy_capture_session_v1 *session = data;
	struct tw_capture *capture = calloc(1, sizeof(*capture));
	if (capture == NULL) {
		return; /* recorded all the same, only maybe suspended */
	}
	struct tw_window *window;
	wl_list_for_each(window, &server->captured, capture_link) {
		if (window->capture_source == session->source) {
			capture->window = window;
			break;
		}
	}
	capture->server = server;
	capture->destroy.notify = handle_capture_destroy;
	wl_signal_add(&session->events.destroy, &capture->destroy);
	capture_count(capture, 1);
}

static struct wlr_ext_foreign_toplevel_handle_v1_state window_names(struct tw_window *window) {
	return (struct wlr_ext_foreign_toplevel_handle_v1_state){
		.title = window->xdg_toplevel->title,
		.app_id = window->xdg_toplevel->app_id,
	};
}

static void window_names_changed(struct tw_window *window) {
	agent_window_changed(window);
	if (window->handle != NULL) {
		struct wlr_ext_foreign_toplevel_handle_v1_state names = window_names(window);
		wlr_ext_foreign_toplevel_handle_v1_update_state(window->handle, &names);
	}
}

static void handle_set_title(struct wl_listener *listener, void *data) {
	struct tw_window *window = wl_container_of(listener, window, set_title);
	window_names_changed(window);
}

static void handle_set_app_id(struct wl_listener *listener, void *data) {
	struct tw_window *window = wl_container_of(listener, window, set_app_id);
	window_names_changed(window);
	graphics_update(window->server);
}

/* --- Toplevel lifecycle ----------------------------------------------------- */

static void decoration_apply(struct tw_window *window) {
	/* Windows are tiled and moved by key, so ask clients not to draw title
	 * bars. A mode can only be sent once the surface has made its initial
	 * commit. */
	if (window->decoration != NULL && window->xdg_toplevel->base->initialized) {
		wlr_xdg_toplevel_decoration_v1_set_mode(window->decoration,
			WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
	}
}

static void decoration_detach(struct tw_window *window) {
	wl_list_remove(&window->decoration_request_mode.link);
	wl_list_remove(&window->decoration_destroy.link);
	window->decoration = NULL;
}

static void window_unmap(struct tw_window *window) {
	struct tw_server *server = window->server;
	window->mapped = false;
	window->urgent = 0;
	agent_window_gone(window);
	window_uncard(window);
	window->seen = false;
	window_hide(window);
	strip_remove(window);
	x11_window_closed(server);
	graphics_update(server);
	window_capture_stop(window);
	if (window->handle != NULL) {
		wlr_ext_foreign_toplevel_handle_v1_destroy(window->handle);
		window->handle = NULL;
	}

	/* Nothing may be sent to the client until it commits again, and
	 * initial_commit() then tells it its whole state afresh. What the scene
	 * shows of it goes back to how a new window starts. */
	window->clip = NO_CLIP;
	wlr_scene_node_set_enabled(&window->surface_tree->node, true);
	wlr_scene_subsurface_tree_set_clip(&window->surface_tree->node, NULL);
	window->cut_left = window->cut_right = window->cut_bottom = 0;
}

static void handle_map(struct wl_listener *listener, void *data) {
	struct tw_window *window = wl_container_of(listener, window, map);
	struct tw_server *server = window->server;
	/* Mapped before it is arranged: an idle inhibitor it holds counts. */
	window->mapped = true;
	if (!strip_add(window)) {
		window->mapped = false;
		wlr_log(WLR_ERROR, "out of memory, closing a new window");
		wlr_xdg_toplevel_send_close(window->xdg_toplevel);
		return;
	}

	/* Out of memory, it is missing from the list. */
	struct wlr_ext_foreign_toplevel_handle_v1_state names = window_names(window);
	window->handle = wlr_ext_foreign_toplevel_handle_v1_create(server->toplevel_list, &names);
	if (window->handle != NULL) {
		window->handle->data = window;
	}

	agent_window_mapped(window);

	const char *app_id = window->xdg_toplevel->app_id;
	wlr_log(WLR_DEBUG, "map %s %dx%d workspace=%zu decorations=%s%s%s",
		app_id != NULL ? app_id : "(no app_id)", window->width, window->height,
		workspace_index(window->workspace) + 1, window->decoration != NULL ? "server" : "client",
		window->fullscreen ? " fullscreen" : "", window->floating ? " floating" : "");
	graphics_update(server);
}

static void handle_unmap(struct wl_listener *listener, void *data) {
	struct tw_window *window = wl_container_of(listener, window, unmap);
	if (window->mapped) {
		window_unmap(window);
	}
}

/*
 * The first commit, before the window has drawn anything: what it is decides
 * how it is configured. A tiled window is told the size of the column it will
 * get, so that its first frame already fits and nothing visibly resizes as it
 * maps. A dialog picks its own size. A window that asks to start fullscreen
 * (`mpv --fs`) is sized for that, even a game of a fixed size, which would
 * otherwise float: it is in the strip for as long as it stays fullscreen.
 * strip_add() settles where it goes, and whether it is fullscreen, as it maps.
 *
 * The whole state goes in one configure. A window that was mapped before
 * would otherwise be sent what it was last told then, which wlroots keeps:
 * suspended (it was hidden), a client that draws nothing while suspended
 * would never show up again; tiled, a dialog would draw no shadow.
 */
static void initial_commit(struct tw_window *window) {
	struct wlr_xdg_toplevel *toplevel = window->xdg_toplevel;
	decoration_apply(window);
	graphics_window_new(window);

	window->rule = rule_find(toplevel);
	window->floating = wants_float(toplevel) || (window->rule != NULL && window->rule->floating);
	agent_window_new(window);
	bool fullscreen = toplevel->requested.fullscreen &&
		(!window->floating || toplevel->parent == NULL);
	bool tiled = !window->floating || fullscreen;
	/* With no output showing the workspace, it picks its own size for now. */
	int width = 0, height = 0;
	if (tiled) {
		strip_initial_size(window, fullscreen, &width, &height);
	}
	struct wlr_xdg_toplevel_configure configure = {
		/* tw has no maximized or minimized state and no window menu: told
		 * otherwise, a program that draws its own title bar shows buttons
		 * for them that do nothing. */
		.fields = WLR_XDG_TOPLEVEL_CONFIGURE_WM_CAPABILITIES,
		.wm_capabilities = WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN,
		.fullscreen = fullscreen,
		.tiled = tiled ? ALL_EDGES : WLR_EDGE_NONE,
		.width = width,
		.height = height,
	};
	wlr_xdg_toplevel_configure(toplevel, &configure);

	window->width = width;
	window->height = height;
	window->fit_width = window->fit_height = 0;
	window->suspended = false;
	window->fullscreen_applied = fullscreen;
	window_restack(window);
}

/*
 * It names its parent after its first commit but before it has drawn anything,
 * as GTK does for a parent in another program (the portal's file dialog): it is
 * a dialog after all. Later, it stays where the user has seen it.
 */
static void handle_set_parent(struct wl_listener *listener, void *data) {
	struct tw_window *window = wl_container_of(listener, window, set_parent);
	if (window->xdg_toplevel->parent != NULL && window->xdg_toplevel->base->initialized &&
			!window->mapped) {
		if (!window->floating) {
			window_set_floating(window, true);
		}
		agent_window_new(window);
	}
}

static void handle_commit(struct wl_listener *listener, void *data) {
	struct tw_window *window = wl_container_of(listener, window, commit);
	if (window->xdg_toplevel->base->initial_commit) {
		initial_commit(window);
		return;
	}
	if (!window->mapped) {
		return;
	}
	struct wlr_box area, full;
	if (!window->floating) {
		/* Its geometry may have moved within its surface. */
		if (window->drifting && window->scaled) {
			window_put(window);
		} else {
			window_update_clip(window);
		}
	} else if (window->overviewed) {
		/* Re-place it in its card; a dialog that resized must not go back
		 * to its normal position for a frame. */
		strip_arrange(window->server);
	} else if (workspace_boxes(window->workspace, &area, &full)) {
		/* Its size is its own: put back in the middle, or in its corner,
		 * when it changes. */
		window_place_floating(window, &area);
	}
}

static void handle_destroy(struct wl_listener *listener, void *data) {
	struct tw_window *window = wl_container_of(listener, window, destroy);

	if (window->mapped) {
		window_unmap(window);
	}
	graphics_window_gone(window);
	/* The decoration object can outlive this handler; it must not call back
	 * into listeners that live in the memory freed below. */
	if (window->decoration != NULL) {
		decoration_detach(window);
	}
	wl_list_remove(&window->map.link);
	wl_list_remove(&window->unmap.link);
	wl_list_remove(&window->commit.link);
	wl_list_remove(&window->destroy.link);
	wl_list_remove(&window->request_maximize.link);
	wl_list_remove(&window->request_fullscreen.link);
	wl_list_remove(&window->set_parent.link);
	wl_list_remove(&window->set_title.link);
	wl_list_remove(&window->set_app_id.link);

	window->xdg_toplevel->base->data = NULL;
	wlr_scene_node_destroy(&window->popup_tree->node);
	wlr_scene_node_destroy(&window->scene_tree->node);
	free(window);
}

static void handle_request_maximize(struct wl_listener *listener, void *data) {
	/* Not supported, but xdg-shell requires a configure in reply. */
	struct tw_window *window = wl_container_of(listener, window, request_maximize);
	if (window->xdg_toplevel->base->initialized) {
		wlr_xdg_surface_schedule_configure(window->xdg_toplevel->base);
	}
}

static void handle_request_fullscreen(struct wl_listener *listener, void *data) {
	/* The client's own fullscreen button or key (F in a video player). */
	struct tw_window *window = wl_container_of(listener, window, request_fullscreen);
	struct wlr_xdg_toplevel *toplevel = window->xdg_toplevel;
	if (window->mapped) {
		window_set_fullscreen(window, toplevel->requested.fullscreen);
		strip_arrange(window->server);
		/* Out of sight nothing places it: it is told here. */
		window_apply_fullscreen(window);
	}
	/* xdg-shell wants a configure in reply even if nothing changed. A request
	 * made before mapping is picked up from `requested` when the window maps. */
	if (toplevel->base->initialized) {
		wlr_xdg_surface_schedule_configure(toplevel->base);
	}
}

static void handle_new_toplevel(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_toplevel);
	struct wlr_xdg_toplevel *toplevel = data;

	struct tw_window *window = calloc(1, sizeof(*window));
	if (window == NULL) {
		wl_resource_post_no_memory(toplevel->resource);
		return;
	}
	window->server = server;
	window->id = ++server->window_ids;
	window->clip = window->trim = NO_CLIP;
	window->xdg_toplevel = toplevel;
	wl_list_init(&window->overview_nodes);
	wl_list_init(&window->overview_link);

	bool ok = (window->scene_tree = wlr_scene_tree_create(server->window_tree)) != NULL;
	ok = ok && (window->surface_tree =
		wlr_scene_xdg_surface_create(window->scene_tree, toplevel->base)) != NULL;
	ok = ok && (window->popup_tree = wlr_scene_tree_create(server->popup_tree)) != NULL;
	if (!ok) {
		if (window->scene_tree != NULL) {
			wlr_scene_node_destroy(&window->scene_tree->node);
		}
		free(window);
		wl_resource_post_no_memory(toplevel->resource);
		return;
	}

	/* Hidden until mapped and arranged. */
	window_draw(window);
	window->scene_tree->node.data = window;
	window->popup_tree->node.data = window;
	toplevel->base->data = window->popup_tree;

	window->map.notify = handle_map;
	wl_signal_add(&toplevel->base->surface->events.map, &window->map);
	window->unmap.notify = handle_unmap;
	wl_signal_add(&toplevel->base->surface->events.unmap, &window->unmap);
	window->commit.notify = handle_commit;
	wl_signal_add(&toplevel->base->surface->events.commit, &window->commit);
	window->destroy.notify = handle_destroy;
	wl_signal_add(&toplevel->events.destroy, &window->destroy);
	window->request_maximize.notify = handle_request_maximize;
	wl_signal_add(&toplevel->events.request_maximize, &window->request_maximize);
	window->request_fullscreen.notify = handle_request_fullscreen;
	wl_signal_add(&toplevel->events.request_fullscreen, &window->request_fullscreen);
	window->set_parent.notify = handle_set_parent;
	wl_signal_add(&toplevel->events.set_parent, &window->set_parent);
	window->set_title.notify = handle_set_title;
	wl_signal_add(&toplevel->events.set_title, &window->set_title);
	window->set_app_id.notify = handle_set_app_id;
	wl_signal_add(&toplevel->events.set_app_id, &window->set_app_id);
}

/*
 * A token for the focus was made. wlroots has just checked its input event
 * against the surface it names: noted now, since that surface may be gone by
 * the time the token is used (a launcher's box, the last notification).
 */
static char agents_token; /* what the data of one that came of the agent points at */

static void handle_new_token(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_token);
	struct wlr_xdg_activation_token_v1 *token = data;
	token->data = agent_token(server, token) ? (void *)&agents_token :
		token->seat != NULL && token->surface != NULL ? (void *)token : NULL;
}

/*
 * A window asks for the focus (xdg-activation): a link was clicked and the
 * browser wants to come forward, or a notification was.
 */
static void handle_request_activate(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, request_activate);
	struct wlr_xdg_activation_v1_request_activate_event *event = data;

	/* It gets the focus only with a token made from an input event in a
	 * surface that had the keyboard or the pointer: proof that the user did
	 * something in the program that issued it. wlroots has checked both,
	 * but the surface only if the token names one (handle_new_token()).
	 * Without a surface, any serial the client was ever sent would do, the
	 * pointer merely passing over a window in the background; without an
	 * event, any client could make one at any time. Either would let a
	 * window steal the focus. */
	bool allowed = event->token->data != NULL && !server->locked;
	struct wlr_xdg_toplevel *toplevel = wlr_xdg_toplevel_try_from_wlr_surface(event->surface);
	struct tw_window *window = toplevel != NULL ? window_from_toplevel(toplevel) : NULL;
	if (window != NULL) {
		agent_token_used(window, event->token);
	}
	if (window != NULL && allowed && event->token->data == event->token) {
		/* The user's own doing in another program (a launcher, a link), however
		 * lately the agent was at work in this one. */
		window->opening = (struct tw_opening){0};
	}
	/* Something the agent did: it takes no focus, and there is nothing the
	 * user has to look at. */
	if (event->token->data == &agents_token || (window != NULL && window->opening.agents)) {
		return;
	}
	/* A window that is not mapped yet takes the focus when it maps anyway. */
	if (window == NULL || !window->mapped) {
		return;
	}
	if (!allowed) {
		/* It wants attention all the same (a bell in a terminal): noted,
		 * for the key that goes there. Nothing moves and nothing is drawn.
		 * Also while locked, which is when nobody saw it. */
		if (window != server->focused) {
			window->urgent = ++server->urgent_count;
			wlr_log(WLR_DEBUG, "urgent %s", toplevel->app_id != NULL ?
				toplevel->app_id : "(no app_id)");
		}
		return;
	}
	window_focus(window);
}

/* --- tw_windows_v1 ------------------------------------------------------------ */

/* The state of the world, said on request and kept nowhere: the windows
 * and workspaces tw-control lists and tw-shot takes pictures of, and the
 * requests to go to one. */

/* As much of a window's title or app_id as the list takes: a whole one can
 * fill more than a message holds, and whoever asked would be disconnected.
 * Cut between letters of UTF-8. */
const char *window_shortened(const char *text, char (*to)[256]) {
	if (text == NULL || strnlen(text, sizeof(*to)) < sizeof(*to)) {
		return text;
	}
	size_t length = sizeof(*to) - 1;
	for (int i = 0; i < 3 && ((unsigned char)text[length] & 0xc0) == 0x80; i++) {
		length--;
	}
	memcpy(*to, text, length);
	(*to)[length] = '\0';
	return *to;
}

/* Where a window on screen is, in the pixels of its monitor. */
static void windows_send_place(struct wl_resource *resource, struct tw_window *window) {
	const struct tw_output *output = window_output(window);
	struct wlr_box monitor;
	wlr_output_layout_get_box(window->server->output_layout, output->wlr_output, &monitor);
	if (!window->seen || wlr_box_empty(&monitor)) {
		return;
	}
	int x = (int)window->to.x, y = (int)window->to.y;
	int width = window->width, height = window->height;
	if (window->overviewed) {
		width = window->overview_box.width;
		height = window->overview_box.height;
	}
	double scale = output->wlr_output->scale;
	int left = (int)lround((x - monitor.x) * scale), top = (int)lround((y - monitor.y) * scale);
	tw_windows_v1_send_place(resource, window->id, left, top,
		(int)lround((x - monitor.x + width) * scale) - left,
		(int)lround((y - monitor.y + height) * scale) - top);
}

static void windows_send_window(struct tw_window *window, void *data) {
	struct wl_resource *resource = data;
	struct tw_workspace *workspace = window->workspace;
	struct tw_server *server = window->server;
	const char *monitor = workspace->desk->output->wlr_output->name;
	uint32_t flags = (window == server->focused ? TW_WINDOWS_V1_FLAGS_FOCUSED : 0) |
		(window->floating ? TW_WINDOWS_V1_FLAGS_FLOATING : 0);
	char app_id[256], title[256];
	tw_windows_v1_send_window(resource, window->id, monitor,
		(uint32_t)workspace_index(workspace) + 1, flags,
		window_shortened(window->xdg_toplevel->app_id, &app_id),
		window_shortened(window->xdg_toplevel->title, &title));
	if (wl_resource_get_version(resource) >= TW_WINDOWS_V1_IDENTIFIER_SINCE_VERSION &&
			window->handle != NULL) {
		tw_windows_v1_send_identifier(resource, window->id, window->handle->identifier);
	}
	if (wl_resource_get_version(resource) >= TW_WINDOWS_V1_PLACE_SINCE_VERSION) {
		windows_send_place(resource, window);
	}
}

static void windows_list(struct wl_client *client, struct wl_resource *resource) {
	struct tw_server *server = wl_resource_get_user_data(resource);
	if (server->locked) {
		/* Titles are not for whoever asks while the session is locked. */
		tw_windows_v1_send_done(resource);
		return;
	}
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (output->desk != NULL) {
			tw_windows_v1_send_monitor(resource, output->wlr_output->name,
				(uint32_t)output->desk->shown + 1);
		}
	}
	strip_each_window(server, windows_send_window, resource);
	output = server->active->desk->output;
	if (output != NULL && wl_resource_get_version(resource) >= TW_WINDOWS_V1_ACTIVE_SINCE_VERSION) {
		tw_windows_v1_send_active(resource, output->wlr_output->name);
	}
	tw_windows_v1_send_done(resource);
}

/* Only the client that has the keyboard may send the user somewhere, and the
 * agent, and not while the session is locked: the same proof of a user's hand that
 * handle_request_activate() asks for, without a token. */
static bool windows_may_go(struct tw_server *server, struct wl_client *client) {
	const struct wlr_surface *focus = server->seat->keyboard_state.focused_surface;
	return !server->locked && (agent_may_go(server, client) ||
		(focus != NULL && wl_resource_get_client(focus->resource) == client));
}

static void windows_focus(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
	struct tw_server *server = wl_resource_get_user_data(resource);
	if (!windows_may_go(server, client)) {
		return;
	}
	struct tw_window *window = window_by_id(server, id);
	if (window != NULL && window_output(window) != NULL) {
		window_focus(window);
	}
}

static void windows_show(struct wl_client *client, struct wl_resource *resource,
		const char *monitor, uint32_t workspace) {
	struct tw_server *server = wl_resource_get_user_data(resource);
	if (windows_may_go(server, client)) {
		strip_show_workspace(server, monitor, workspace);
	}
}

static void windows_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct tw_windows_v1_interface windows_impl = {
	.destroy = windows_destroy,
	.list = windows_list,
	.focus = windows_focus,
	.show = windows_show,
};

static void windows_gone(struct wl_resource *resource) {
	wl_list_remove(wl_resource_get_link(resource));
}

static void windows_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
	struct tw_server *server = data;
	struct wl_resource *resource =
		wl_resource_create(client, &tw_windows_v1_interface, (int)version, id);
	if (resource == NULL) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &windows_impl, data, windows_gone);
	wl_list_insert(&server->window_listers, wl_resource_get_link(resource));
	if (server->locked && version >= TW_WINDOWS_V1_LOCKED_SINCE_VERSION) {
		tw_windows_v1_send_locked(resource);
	}
}

void window_levels_changed(struct tw_server *server) {
	struct wl_resource *resource;
	wl_resource_for_each(resource, &server->window_listers) {
		if (wl_resource_get_version(resource) >= TW_WINDOWS_V1_LEVELS_CHANGED_SINCE_VERSION) {
			tw_windows_v1_send_levels_changed(resource);
		}
	}
}

void windows_locked(struct tw_server *server) {
	struct wl_resource *resource;
	wl_resource_for_each(resource, &server->window_listers) {
		if (wl_resource_get_version(resource) >= TW_WINDOWS_V1_LOCKED_SINCE_VERSION) {
			tw_windows_v1_send_locked(resource);
		}
	}
}

void windows_colors(struct tw_server *server, const char *monitor) {
	struct wl_resource *resource;
	wl_resource_for_each(resource, &server->window_listers) {
		if (wl_resource_get_version(resource) >= TW_WINDOWS_V1_COLORS_SINCE_VERSION) {
			tw_windows_v1_send_colors(resource, monitor);
		}
	}
}

/* --- Decorations ------------------------------------------------------------ */

static void handle_decoration_request_mode(struct wl_listener *listener, void *data) {
	struct tw_window *window = wl_container_of(listener, window, decoration_request_mode);
	decoration_apply(window);
}

static void handle_decoration_destroy(struct wl_listener *listener, void *data) {
	struct tw_window *window = wl_container_of(listener, window, decoration_destroy);
	decoration_detach(window);
}

static void handle_new_decoration(struct wl_listener *listener, void *data) {
	struct wlr_xdg_toplevel_decoration_v1 *decoration = data;
	struct tw_window *window = window_from_toplevel(decoration->toplevel);
	if (window == NULL || window->decoration != NULL) {
		return;
	}
	window->decoration = decoration;
	window->decoration_request_mode.notify = handle_decoration_request_mode;
	wl_signal_add(&decoration->events.request_mode, &window->decoration_request_mode);
	window->decoration_destroy.notify = handle_decoration_destroy;
	wl_signal_add(&decoration->events.destroy, &window->decoration_destroy);
	decoration_apply(window);
}

/* --- Popups ----------------------------------------------------------------- */

struct tw_window *popup_window(struct wlr_xdg_popup *popup) {
	struct wlr_surface *parent = popup->parent;
	while (parent != NULL) {
		struct wlr_xdg_surface *xdg_surface = wlr_xdg_surface_try_from_wlr_surface(parent);
		if (xdg_surface == NULL) {
			return NULL;
		}
		if (xdg_surface->role == WLR_XDG_SURFACE_ROLE_TOPLEVEL && xdg_surface->toplevel != NULL) {
			return window_from_toplevel(xdg_surface->toplevel);
		}
		if (xdg_surface->role != WLR_XDG_SURFACE_ROLE_POPUP || xdg_surface->popup == NULL) {
			return NULL;
		}
		parent = xdg_surface->popup->parent;
	}
	return NULL;
}

/*
 * Keeps the popup on its output: hands wlroots the output's box, in the
 * coordinates of the surface the popup chain hangs from. For a window,
 * popup_tree is at the window's geometry, which a client with a shadow drawn
 * around its window puts away from the surface's corner.
 */
static void popup_unconstrain(struct tw_popup *popup) {
	struct wlr_xdg_popup *xdg_popup = popup->xdg_popup;
	struct tw_window *window = popup_window(xdg_popup);
	struct wlr_box area, full;
	if (window != NULL && agent_popup_box(window, xdg_popup, &area)) {
		wlr_xdg_popup_unconstrain_from_box(xdg_popup, &area);
	} else if (window != NULL) {
		/* Every window of a shown workspace is placed, drawn or not: a menu
		 * opened while the window is off screen, or the screen is off, is
		 * kept on the output all the same. */
		if (window->workspace != NULL &&
				workspace_boxes(window->workspace, &area, &full)) {
			int lx, ly;
			wlr_scene_node_coords(&window->popup_tree->node, &lx, &ly);
			struct wlr_box geometry = window_geometry(window);
			area.x -= lx - geometry.x;
			area.y -= ly - geometry.y;
			wlr_xdg_popup_unconstrain_from_box(xdg_popup, &area);
		}
	} else if (layer_popup_box(popup->server, xdg_popup, &area)) {
		wlr_xdg_popup_unconstrain_from_box(xdg_popup, &area);
	}
}

static void handle_popup_commit(struct wl_listener *listener, void *data) {
	struct tw_popup *popup = wl_container_of(listener, popup, commit);
	if (popup->xdg_popup->base->initial_commit) {
		popup_unconstrain(popup);
		wlr_xdg_surface_schedule_configure(popup->xdg_popup->base);
	}
}

static void handle_popup_reposition(struct wl_listener *listener, void *data) {
	/* The client moved it (a menu that follows what it belongs to): wlroots
	 * has taken the new place as asked and is about to send it, so the
	 * place is checked against the output again first. */
	struct tw_popup *popup = wl_container_of(listener, popup, reposition);
	popup_unconstrain(popup);
}

/* What the popup hangs from has gone, and its tree with it. */
static void handle_popup_tree_destroy(struct wl_listener *listener, void *data) {
	struct tw_popup *popup = wl_container_of(listener, popup, tree_destroy);
	wl_list_remove(&popup->tree_destroy.link);
	popup->tree = NULL;
	popup->xdg_popup->base->data = NULL;
}

static void handle_popup_destroy(struct wl_listener *listener, void *data) {
	struct tw_popup *popup = wl_container_of(listener, popup, destroy);
	/* Its surface may live on and become another popup, which gets a tree
	 * of its own. */
	if (popup->tree != NULL) {
		wl_list_remove(&popup->tree_destroy.link);
		popup->xdg_popup->base->data = NULL;
		wlr_scene_node_destroy(&popup->tree->node);
	}
	wl_list_remove(&popup->commit.link);
	wl_list_remove(&popup->reposition.link);
	wl_list_remove(&popup->destroy.link);
	free(popup);
}

void popup_attach(struct wlr_xdg_popup *xdg_popup, struct wlr_scene_tree *parent) {
	struct wl_listener *listener = wl_signal_get(&xdg_popup->events.destroy, handle_popup_destroy);
	if (listener == NULL) {
		return;
	}
	struct tw_popup *popup = wl_container_of(listener, popup, destroy);
	if (popup->tree != NULL) {
		return;
	}
	/* Out of memory, the menu stays invisible. */
	popup->tree = wlr_scene_xdg_surface_create(parent, xdg_popup->base);
	if (popup->tree == NULL) {
		return;
	}
	xdg_popup->base->data = popup->tree;
	popup->tree_destroy.notify = handle_popup_tree_destroy;
	wl_signal_add(&popup->tree->node.events.destroy, &popup->tree_destroy);
}

static void handle_new_popup(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_popup);
	struct wlr_xdg_popup *xdg_popup = data;

	struct tw_popup *popup = calloc(1, sizeof(*popup));
	if (popup == NULL) {
		wl_resource_post_no_memory(xdg_popup->resource);
		return;
	}
	popup->server = server;
	popup->xdg_popup = xdg_popup;
	popup->commit.notify = handle_popup_commit;
	wl_signal_add(&xdg_popup->base->surface->events.commit, &popup->commit);
	popup->reposition.notify = handle_popup_reposition;
	wl_signal_add(&xdg_popup->events.reposition, &popup->reposition);
	popup->destroy.notify = handle_popup_destroy;
	wl_signal_add(&xdg_popup->events.destroy, &popup->destroy);

	/* A layer surface's popup has no parent yet; layer.c attaches it when
	 * the client does. Anything else stays invisible. */
	struct wlr_xdg_surface *parent = xdg_popup->parent != NULL ?
		wlr_xdg_surface_try_from_wlr_surface(xdg_popup->parent) : NULL;
	if (parent != NULL && parent->data != NULL) {
		popup_attach(xdg_popup, parent->data);
	}
}

void window_init(struct tw_server *server) {
	/* Version 6 is the first with the `suspended` state. */
	server->xdg_shell = wlr_xdg_shell_create(server->display, 6);
	server->new_toplevel.notify = handle_new_toplevel;
	wl_signal_add(&server->xdg_shell->events.new_toplevel, &server->new_toplevel);
	server->new_popup.notify = handle_new_popup;
	wl_signal_add(&server->xdg_shell->events.new_popup, &server->new_popup);

	server->decoration_manager = wlr_xdg_decoration_manager_v1_create(server->display);
	server->new_decoration.notify = handle_new_decoration;
	wl_signal_add(&server->decoration_manager->events.new_toplevel_decoration,
		&server->new_decoration);

	server->activation = wlr_xdg_activation_v1_create(server->display);
	server->request_activate.notify = handle_request_activate;
	wl_signal_add(&server->activation->events.request_activate, &server->request_activate);
	server->new_token.notify = handle_new_token;
	wl_signal_add(&server->activation->events.new_token, &server->new_token);

	wl_list_init(&server->window_listers);
	server->windows = wl_global_create(server->display, &tw_windows_v1_interface,
		tw_windows_v1_interface.version, server,
		windows_bind);
	wl_list_init(&server->captured);
	server->toplevel_list = wlr_ext_foreign_toplevel_list_v1_create(server->display, 1);
	server->toplevel_capture =
		wlr_ext_foreign_toplevel_image_capture_source_manager_v1_create(server->display, 1);
	server->new_capture_request.notify = handle_capture_request;
	wl_signal_add(&server->toplevel_capture->events.new_request, &server->new_capture_request);
	server->new_capture_session.notify = handle_capture_session;
	wl_signal_add(&server->image_copy_capture->events.new_session, &server->new_capture_session);
}

void window_finish(struct tw_server *server) {
	if (server->windows != NULL) {
		wl_global_destroy(server->windows);
	}
	wl_list_remove(&server->new_toplevel.link);
	wl_list_remove(&server->new_popup.link);
	wl_list_remove(&server->new_decoration.link);
	wl_list_remove(&server->request_activate.link);
	wl_list_remove(&server->new_token.link);
	wl_list_remove(&server->new_capture_request.link);
	wl_list_remove(&server->new_capture_session.link);
}

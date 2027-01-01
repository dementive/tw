/*
 * Where windows go: workspaces, the strip of columns each one is, the focus,
 * the view that scrolls along the strip, and the actions bound to keys.
 *
 * A workspace is a strip of columns, left to right. A column is a stack of
 * windows, top to bottom, that share the column's width and split its height.
 * A column is never empty: removing its last window frees it. Dialogs float
 * in front of the strip, outside any column.
 *
 * strip_arrange() is the only thing that positions windows, and
 * focus_update() the only thing that sends focus events. What a window is to
 * its client (its size, its scene nodes, what it is told) is window.c's.
 */
#define _GNU_SOURCE
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>

#include "tw.h"
#include "config.h"

struct tw_column {
	struct wl_list link; /* tw_workspace.columns */
	struct tw_workspace *workspace;
	struct wl_list windows; /* tw_window.link */
	struct tw_window *active; /* the window focused when the column is */
	size_t width_idx; /* index into column_widths */
	int permille;     /* a width of its own, in thousandths of the output; 0: width_idx */
	bool maximized;   /* full width, overriding both */
	bool centre;      /* to be centred when its workspace is next arranged on an output */
	/* Where it was last placed, to slide from (workspace_slide()): its place
	 * in the strip and its width, and what is still to go of the slide in
	 * progress, as of the workspace's slide_start_ms: a shift of its place and
	 * a part of its width not yet uncovered, both shrinking to nothing. */
	bool placed;
	int x, w, off_x, cut;
};

/* The output in use that shows this workspace, or NULL if it is hidden. It
 * may have no mode yet; output_boxes() then fails. */
static struct tw_output *workspace_output(const struct tw_workspace *workspace) {
	const struct tw_desk *desk = workspace->desk;
	return desk->output != NULL && desk->shown == workspace_index(workspace) ?
		desk->output : NULL;
}

bool workspace_boxes(const struct tw_workspace *workspace,
		struct wlr_box *area, struct wlr_box *full) {
	return output_boxes(workspace_output(workspace), area, full);
}

/* --- Columns ---------------------------------------------------------------- */

static struct tw_column *column_neighbour(struct tw_column *column, int direction) {
	struct wl_list *link = direction < 0 ? column->link.prev : column->link.next;
	if (link == &column->workspace->columns) {
		return NULL;
	}
	struct tw_column *neighbour = wl_container_of(link, neighbour, link);
	return neighbour;
}

/* The window above (-1) or below (+1) in the same column. */
static struct tw_window *window_sibling(struct tw_window *window, int direction) {
	struct wl_list *link = direction < 0 ? window->link.prev : window->link.next;
	if (link == &window->column->windows) {
		return NULL;
	}
	struct tw_window *sibling = wl_container_of(link, sibling, link);
	return sibling;
}

static struct tw_window *column_first(const struct tw_column *column) {
	struct tw_window *window = wl_container_of(column->windows.next, window, link);
	return window;
}

static bool column_single(const struct tw_column *column) {
	return column->windows.next == column->windows.prev;
}

/* A fullscreen window is always alone in its column. */
static bool column_fullscreen(const struct tw_column *column) {
	return column_first(column)->fullscreen;
}

/* A floating window that goes fullscreen joins the strip for that time.
 * Several columns can be fullscreen at once: what counts is one on screen,
 * which one scrolled away or out of sight is not. */
struct tw_window *workspace_fullscreen(const struct tw_workspace *workspace) {
	if (workspace->tiled != NULL && workspace->tiled->fullscreen &&
			workspace->tiled->seen) {
		return workspace->tiled;
	}
	struct tw_column *column;
	wl_list_for_each(column, &workspace->columns, link) {
		if (column_fullscreen(column) && column_first(column)->seen) {
			return column_first(column);
		}
	}
	return NULL;
}

/* A lookup stops at its first match. */
static struct tw_window *walk_list(struct wl_list *list, uint32_t id,
		void (*visit)(struct tw_window *, void *), void *data) {
	struct tw_window *window;
	wl_list_for_each(window, list, link) {
		if (visit != NULL) {
			visit(window, data);
		} else if (window->id == id) {
			return window;
		}
	}
	return NULL;
}

/* Tiled windows in strip order, then dialogs. */
static struct tw_window *workspace_walk(struct tw_workspace *workspace, uint32_t id,
		void (*visit)(struct tw_window *, void *), void *data) {
	struct tw_column *column;
	wl_list_for_each(column, &workspace->columns, link) {
		struct tw_window *found = walk_list(&column->windows, id, visit, data);
		if (found != NULL) {
			return found;
		}
	}
	return walk_list(&workspace->floating, id, visit, data);
}

static struct tw_window *walk(const struct tw_server *server, bool connected, uint32_t id,
		void (*visit)(struct tw_window *, void *), void *data) {
	struct tw_desk *desk;
	wl_list_for_each(desk, &server->desks, link) {
		if (connected && desk->output == NULL) {
			continue;
		}
		for (size_t i = 0; i < LENGTH(desk->workspaces); i++) {
			struct tw_window *found = workspace_walk(&desk->workspaces[i], id, visit, data);
			if (found != NULL) {
				return found;
			}
		}
	}
	return NULL;
}

void windows_each(const struct tw_server *server,
		void (*visit)(struct tw_window *, void *), void *data) {
	walk(server, false, 0, visit, data);
}

void strip_each_window(struct tw_server *server,
		void (*visit)(struct tw_window *, void *), void *data) {
	walk(server, true, 0, visit, data);
}

struct tw_window *window_by_id(const struct tw_server *server, uint32_t id) {
	return id == 0 ? NULL : walk(server, false, id, NULL, NULL);
}

bool workspace_holds_idle(const struct tw_workspace *workspace) {
	struct tw_column *column;
	struct tw_window *window;
	wl_list_for_each(column, &workspace->columns, link) {
		wl_list_for_each(window, &column->windows, link) {
			if (window->rule != NULL && window->rule->inhibit_idle &&
					window->scene_tree->node.enabled) {
				return true;
			}
		}
	}
	wl_list_for_each(window, &workspace->floating, link) {
		if (window->rule != NULL && window->rule->inhibit_idle &&
				window->scene_tree->node.enabled) {
			return true;
		}
	}
	return false;
}

/* The column whose window gets the focus when this one leaves the strip:
 * the one on its left, else the one on its right, else NULL. */
static struct tw_column *column_heir(struct tw_column *column) {
	struct tw_column *heir = column_neighbour(column, -1);
	return heir != NULL ? heir : column_neighbour(column, +1);
}

/* An empty column linked after `after`; the caller must put a window in it. */
static struct tw_column *column_new(struct tw_workspace *workspace, struct wl_list *after) {
	struct tw_column *column = calloc(1, sizeof(*column));
	if (column == NULL) {
		return NULL;
	}
	column->workspace = workspace;
	column->width_idx = default_column_width;
	wl_list_init(&column->windows);
	wl_list_insert(after, &column->link);
	return column;
}

/* A hidden workspace needs another suspension pass when a window arrives. */
static void workspace_join(struct tw_window *window, struct tw_workspace *workspace) {
	window->workspace = workspace;
	workspace->asleep = false;
	if (window->pin != TW_PIN_NONE) {
		workspace->desk->pins_at = NULL;
	}
}

static void column_insert(struct tw_column *column, struct tw_window *window,
		struct wl_list *after) {
	wl_list_insert(after, &window->link);
	window->column = column;
	workspace_join(window, column->workspace);
	window->slid = false; /* opens there */
}

/* Puts the window into the strip, in a column of its own to the right of the
 * focused one, or where the agent has it (opening_link()): a new column never
 * resizes the others. */
static bool strip_insert(struct tw_workspace *workspace, struct tw_window *window,
		struct wl_list *after) {
	if (after == NULL) {
		after = workspace->tiled != NULL ? &workspace->tiled->column->link :
			workspace->columns.prev;
	}
	struct tw_column *column = column_new(workspace, after);
	if (column == NULL) {
		return false;
	}
	column_insert(column, window, &column->windows);
	column->active = window;
	return true;
}

/*
 * Unlinks the window from its column, freeing the column if that empties it.
 * Returns the window that takes its place: the one below, else above, else
 * the active window of the column to the left, else right; NULL if the strip
 * is now empty. Focus pointers are the caller's business.
 */
static struct tw_window *column_take(struct tw_window *window) {
	struct tw_column *column = window->column;
	struct tw_window *next = window_sibling(window, +1);
	if (next == NULL) {
		next = window_sibling(window, -1);
	}
	wl_list_remove(&window->link);
	window->column = NULL;

	if (next != NULL) {
		if (column->active == window) {
			column->active = next;
		}
		return next;
	}
	struct tw_column *heir = column_heir(column);
	wl_list_remove(&column->link);
	free(column);
	return heir != NULL ? heir->active : NULL;
}

/* A new column as wide as the one its window comes from. */
static void column_copy_width(struct tw_column *column, const struct tw_column *from) {
	column->width_idx = from->width_idx;
	column->permille = from->permille;
	column->maximized = from->maximized;
}

/* Moves a window that shares its column into a new column on that side. */
static bool window_expel(struct tw_window *window, int direction) {
	struct tw_column *old = window->column;
	struct tw_column *column = column_new(old->workspace,
		direction < 0 ? old->link.prev : &old->link);
	if (column == NULL) {
		return false;
	}
	column_copy_width(column, old);
	column_take(window);
	column_insert(column, window, &column->windows);
	column->active = window;
	return true;
}

/* Moves a window to the bottom of another column. A column of several is
 * never fullscreen, and what the user put there stays there. */
static void window_join(struct tw_window *window, struct tw_column *column) {
	struct tw_window *first = column_first(column);
	first->fullscreen = window->fullscreen = false;
	first->float_after_fullscreen = window->float_after_fullscreen = false;
	column_take(window);
	column_insert(column, window, column->windows.prev);
}

/* The dialog in front, to pass the focus to. Not a pinned one: it is beside
 * what the user does, and gets the focus only when they point at it. */
static struct tw_window *first_floating(struct tw_workspace *workspace) {
	struct tw_window *window;
	wl_list_for_each(window, &workspace->floating, link) {
		if (window->pin == TW_PIN_NONE) {
			return window;
		}
	}
	return NULL;
}

/* Puts a dialog that is in no list in front of the workspace's others: first
 * in the list and on top in the scene, as the focused one is. A dialog that
 * maps again is still wherever it was in the scene. */
static void floating_push(struct tw_workspace *workspace, struct tw_window *window) {
	wl_list_insert(&workspace->floating, &window->link);
	wlr_scene_node_raise_to_top(&window->scene_tree->node);
}

/* Puts a dialog in no list behind the others, but for the one it came of. */
static void floating_push_behind(struct tw_workspace *workspace, struct tw_window *window,
		const struct tw_window *over) {
	if (over != NULL && over->floating && over->workspace == workspace) {
		wl_list_insert(over->link.prev, &window->link);
		wlr_scene_node_place_above(&window->scene_tree->node, &over->scene_tree->node);
	} else {
		wl_list_insert(workspace->floating.prev, &window->link);
		wlr_scene_node_lower_to_bottom(&window->scene_tree->node);
	}
}

/* Takes the window out of its workspace and passes its focus on: a closed
 * dialog to the next dialog or back to the strip, a closed tiled window to
 * whatever took its place. */
static void window_remove(struct tw_window *window) {
	struct tw_workspace *workspace = window->workspace;
	struct tw_window *next;
	if (window->floating) {
		wl_list_remove(&window->link);
		next = first_floating(workspace);
		if (next == NULL) {
			next = workspace->tiled;
		}
	} else {
		next = column_take(window);
		if (workspace->tiled == window) {
			workspace->tiled = next;
		}
		if (next == NULL) {
			next = first_floating(workspace);
		}
	}
	if (workspace->focused == window) {
		workspace->focused = next;
	}
	window->workspace = NULL;
}

/* --- Geometry --------------------------------------------------------------- */

/* How much of the strip a column takes on an output whose usable area is
 * `area`. A fullscreen column takes one screenful. */
static int column_width(const struct tw_column *column, const struct wlr_box *area) {
	static const struct tw_fraction full = {1, 1};
	if (column_fullscreen(column)) {
		return area->width;
	}
	return tw_column_width(area->width, gap, column->maximized ? full :
		column->permille > 0 ? (struct tw_fraction){column->permille, 1000} :
		column_widths[column->width_idx]);
}

/* A fraction of the output in thousandths. */
static int permille(struct tw_fraction fraction) {
	return fraction.den > 0 ? 1000 * fraction.num / fraction.den : 0;
}

/* How wide a column is now, in thousandths of the output. */
static int column_permille(const struct tw_column *column) {
	if (column->maximized) {
		return 1000;
	}
	return column->permille > 0 ? column->permille : permille(column_widths[column->width_idx]);
}

/* The space kept free on either side of a column that is scrolled into view.
 * A fullscreen column has none: it must cover the output exactly. */
static int column_margin(const struct tw_column *column) {
	return column_fullscreen(column) ? 0 : gap;
}

/* The workspace a window opens on: the focused monitor's, or the one a rule
 * names (`output`: that monitor's; `workspace`: that number of it, else the
 * one it shows). A monitor that is not here is not found, and the focused
 * one is used. */
static struct tw_workspace *rule_workspace(struct tw_server *server,
		const struct tw_rule *rule) {
	struct tw_workspace *active = server->active;
	if (rule == NULL) {
		return active;
	}
	struct tw_desk *desk = active->desk;
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		const struct wlr_output *wlr_output = output->wlr_output;
		if (rule->output != NULL && output->desk != NULL &&
				tw_output_named(rule->output, wlr_output->name, wlr_output->make,
					wlr_output->model, wlr_output->serial)) {
			desk = output->desk;
			break;
		}
	}
	if (rule->workspace >= 1 && rule->workspace <= TW_SLOTS) {
		return &desk->workspaces[rule->workspace - 1];
	}
	return desk == active->desk ? active : &desk->workspaces[desk->shown];
}

/* The window the agent had this one open beside, if it still counts. */
static struct tw_window *opening_beside(const struct tw_window *window) {
	return window->opening.agents ? window_by_id(window->server, window->opening.beside) : NULL;
}

static struct tw_workspace *opening_workspace(const struct tw_window *window) {
	const struct tw_opening *opening = &window->opening;
	const struct tw_window *beside = opening_beside(window);
	struct tw_workspace *active = window->server->active;
	if (beside != NULL) {
		return beside->workspace;
	}
	if (!opening->agents) {
		return rule_workspace(window->server, window->rule);
	}
	return opening->workspace >= 1 && opening->workspace <= TW_WORKSPACES ?
		&active->desk->workspaces[opening->workspace - 1] : active;
}

/*
 * After which column a window of the agent's opens: beside the one it came of,
 * on the side away from the user's, so that nothing between the user's window
 * and what they see around it moves; else at the end of the strip. `*before`:
 * it goes in to the left of the user's column.
 */
static struct wl_list *opening_link(const struct tw_window *window,
		struct tw_workspace *workspace, bool *before) {
	const struct tw_window *beside = opening_beside(window);
	*before = false;
	if (beside == NULL || beside->floating) {
		return workspace->columns.prev;
	}
	if (workspace->tiled == NULL || workspace->tiled->column == beside->column) {
		return &beside->column->link;
	}
	struct tw_column *column;
	wl_list_for_each(column, &workspace->columns, link) {
		if (column == beside->column) {
			break;
		}
		if (column == workspace->tiled->column) {
			return &beside->column->link;
		}
	}
	*before = true;
	return beside->column->link.prev;
}

/* The strip is longer on the left by this column: what is in view stays where
 * it is, and the view and all to the right of it are that much further on. */
static void strip_lengthen(struct tw_column *column) {
	struct tw_workspace *workspace = column->workspace;
	struct wlr_box area, full;
	if (!output_boxes(workspace->desk->output, &area, &full)) {
		return;
	}
	int by = column_width(column, &area) + gap;
	workspace->view_x += by;
	workspace->view_pos += by;
	for (struct tw_column *other = column_neighbour(column, 1); other != NULL;
			other = column_neighbour(other, 1)) {
		other->x += by;
	}
}

bool strip_initial_size(const struct tw_window *window, bool fullscreen, int *width,
		int *height) {
	const struct tw_rule *rule = window->rule;
	struct wlr_box area, full;
	if (!output_boxes(opening_workspace(window)->desk->output, &area, &full)) {
		return false;
	}
	if (fullscreen) {
		*width = full.width;
		*height = full.height;
	} else {
		*width = tw_column_width(area.width, gap, rule != NULL && rule->maximized ?
			(struct tw_fraction){1, 1} : rule != NULL && rule->width.den > 0 ?
			(struct tw_fraction){permille(rule->width), 1000} :
			column_widths[default_column_width]);
		*height = tw_stack_height(area.height - 2 * gap, gap, 1, 0);
	}
	return true;
}

/* How much of the slide in progress is still to go, 1 to 0. */
static double slide_left(const struct tw_workspace *workspace) {
	return workspace->sliding ?
		tw_slide_left(now_ms() - workspace->slide_start_ms, slide_ms) : 0;
}

/*
 * Notes where the columns go now. A column whose place or width differs from
 * where it was last placed slides from there: the shift of its place and, for
 * one that opened or grew, the width that is not uncovered yet, shrink to
 * nothing over slide_ms (the windows are not resized in between, only moved
 * and clipped). A slide already in progress is carried on from where it has
 * got to. A workspace that was not on screen, or a column that came from
 * another workspace, simply is where it is.
 */
static void workspace_slide(struct tw_workspace *workspace, const struct wlr_box *area,
		bool shown) {
	bool slide = shown && slide_ms > 0 && workspace->placed;
	bool changed = false;
	int x = gap;
	struct tw_column *column;
	struct tw_window *window;
	wl_list_for_each(column, &workspace->columns, link) {
		int width = column_width(column, area);
		bool fresh = !column->placed;
		if (!slide) {
			column->x = x;
			column->w = width;
			column->off_x = column->cut = 0;
		} else if (fresh) {
			column->x = x;
			column->w = 0; /* opens: uncovered from nothing */
			column->off_x = column->cut = 0;
			changed = true;
		} else if (column->x != x || column->w != width) {
			changed = true;
		}
		column->placed = true;
		/* Its windows, one above the other, the same way. One that joins
		 * the stack is uncovered from its top; a window of a column that
		 * is new itself is where it is. */
		int count = wl_list_length(&column->windows), index = 0;
		int avail = area->height - 2 * gap, y = area->y + gap;
		wl_list_for_each(window, &column->windows, link) {
			int height = tw_stack_height(avail, gap, count, index++);
			/* A fullscreen window is noted at the place it will come back
			 * to: it is in view as it leaves fullscreen, not new there. */
			if (!slide || fresh || window->fullscreen) {
				window->slid = true;
				window->slide_y = y;
				window->slide_h = height;
				window->slide_off_y = window->slide_cut_y = 0;
			} else if (!window->slid) {
				window->slid = true;
				window->slide_y = y;
				window->slide_h = 0;
				window->slide_off_y = window->slide_cut_y = 0;
				changed = true;
			} else if (window->slide_y != y || window->slide_h != height) {
				changed = true;
			}
			if (!window->fullscreen) {
				y += height + gap;
			}
		}
		x += width + gap;
	}
	if (!slide) {
		workspace->sliding = false;
	} else if (changed) {
		double left = slide_left(workspace);
		x = gap;
		wl_list_for_each(column, &workspace->columns, link) {
			int width = column_width(column, area);
			int shift = column->x + (int)lround(column->off_x * left) - x;
			int visible = column->w - (int)lround(column->cut * left);
			column->off_x = shift;
			column->cut = width > visible ? width - visible : 0;
			column->x = x;
			column->w = width;
			x += width + gap;

			int count = wl_list_length(&column->windows), index = 0;
			int avail = area->height - 2 * gap, y = area->y + gap;
			wl_list_for_each(window, &column->windows, link) {
				if (window->fullscreen) {
					index++;
					continue;
				}
				int height = tw_stack_height(avail, gap, count, index++);
				int drop = window->slide_y + (int)lround(window->slide_off_y * left) - y;
				int shown_h = window->slide_h - (int)lround(window->slide_cut_y * left);
				window->slide_off_y = drop;
				window->slide_cut_y = height > shown_h ? height - shown_h : 0;
				window->slide_y = y;
				window->slide_h = height;
				y += height + gap;
			}
		}
		workspace->sliding = true;
		workspace->slide_start_ms = now_ms();
	}
	workspace->placed = true;
}

/*
 * Puts every window of the workspace where the current view position says it
 * goes. Runs on every arrange and on every frame of a scroll animation, so
 * everything in it is a cached no-op when nothing changed.
 */
static void workspace_place(struct tw_server *server, struct tw_workspace *workspace,
		const struct wlr_box *area, const struct wlr_box *full, bool shown) {
	int view = (int)lround(workspace->view_pos);
	int x = gap;
	double left = slide_left(workspace);
	struct tw_column *column;
	struct tw_window *window;
	/* A column sticking out past the edge of this output would show up on
	 * the one next to it. With a single output in the layout (the laptop's
	 * own one may be out of it, behind the lid) there is nothing to trim. */
	bool trim = wl_list_length(&server->output_layout->outputs) > 1;

	wl_list_for_each(column, &workspace->columns, link) {
		int width = workspace->placed ? column->w : column_width(column, area);
		bool on_screen = shown && tw_column_visible(view, area->width, x, width);
		/* Also wake the windows the view is heading for. */
		bool wanted = on_screen ||
			(shown && tw_column_visible(workspace->view_x, area->width, x, width));

		/* Where it is drawn: its slide's shift, and what is not yet uncovered. */
		int at = x + (int)lround(column->off_x * left);
		int cut = (int)lround(column->cut * left);
		int count = wl_list_length(&column->windows), index = 0;
		int avail = area->height - 2 * gap;
		int y = area->y + gap;
		wl_list_for_each(window, &column->windows, link) {
			window_apply_fullscreen(window);
			struct wlr_box box;
			window->cut_bottom = 0;
			if (window->fullscreen) {
				box = (struct wlr_box){full->x + at - view, full->y, full->width, full->height};
			} else {
				int height = tw_stack_height(avail, gap, count, index);
				box = (struct wlr_box){area->x + at - view,
					y + (int)lround(window->slide_off_y * left), width, height};
				int cut_y = (int)lround(window->slide_cut_y * left);
				window->cut_bottom = cut_y < height ? cut_y : height - 1;
				y += height + gap;
			}
			/* Never all of it: a window cut off entirely is switched off
			 * (window_update_clip()), and one that comes back on is shown
			 * on every monitor it reaches, clip or not. */
			int hide = cut < box.width ? cut : box.width - 1;
			window_place(window, &box, true, hide, trim ? full : NULL);
			window_show(window, on_screen, wanted);
			index++;
		}
		x += width + gap;
	}

	const struct tw_window *covering = workspace_fullscreen(workspace);
	wl_list_for_each(window, &workspace->floating, link) {
		window_apply_fullscreen(window);
		window_place_floating(window, area);
		/* A pinned one is out of the way of a fullscreen window, which goes
		 * to the display uncomposited only with nothing over it. */
		bool seen = shown && (window->pin == TW_PIN_NONE || covering == NULL);
		/* One the agent opened is over the window it came of, and with that
		 * out of view until the user goes to it. */
		const struct tw_window *over = opening_beside(window);
		seen = seen && (over == NULL || over->workspace != workspace || over->seen);
		window_show(window, seen, seen);
	}
}

/* Moves every pinned window to the workspace its monitor shows now. Not in the
 * overview, where each has its card on the workspace it was on. */
static void pins_follow(struct tw_server *server) {
	struct tw_desk *desk;
	if (server->overview_open) {
		return;
	}
	wl_list_for_each(desk, &server->desks, link) {
		if (desk->output == NULL) {
			continue;
		}
		struct tw_workspace *to = &desk->workspaces[desk->shown];
		if (desk->pins_at == to) {
			continue;
		}
		for (size_t i = 0; i < TW_SLOTS; i++) {
			struct tw_workspace *from = &desk->workspaces[i];
			struct tw_window *window, *next;
			if (from == to) {
				continue;
			}
			wl_list_for_each_safe(window, next, &from->floating, link) {
				if (window->pin == TW_PIN_NONE) {
					continue;
				}
				wl_list_remove(&window->link);
				if (from->focused == window) {
					from->focused = from->tiled != NULL ? from->tiled : first_floating(from);
				}
				/* Behind the dialogs there, and without the focus. */
				workspace_join(window, to);
				wl_list_insert(to->floating.prev, &window->link);
			}
		}
		desk->pins_at = to;
	}
}

/* Takes every window of a workspace that no output shows off screen. Its
 * layout is left alone until it is shown again: sizes depend on the output. */
static void suspend_one(struct tw_window *window, void *data) {
	struct tw_workspace *workspace = data;
	window_show(window, false, false);
	if (window->held || window->captures || window->drifting) {
		workspace->asleep = false;
	}
}

static void workspace_suspend(struct tw_workspace *workspace) {
	if (workspace->asleep && !workspace->leaving) {
		return;
	}
	workspace->asleep = !workspace->leaving;
	workspace_walk(workspace, 0, suspend_one, workspace);
	workspace->on_output = false;
	workspace->placed = workspace->sliding = false;
}

/* --- Motion ----------------------------------------------------------------- */

/*
 * A workspace slides in as another slides out, and the overview's windows
 * shrink from their places to their cards and grow back.
 *
 * Only what is drawn moves. The switch is done, and every window has its new
 * place, before the first step: focus, clicks, the pointer, drops and new
 * windows know nothing of a motion (window_at()). What strip_arrange() finds
 * on the screen is compared with what was there when it last ran, and if a
 * monitor shows another workspace, or its overview has opened or closed, its
 * windows set off from where they are drawn, wherever a motion still under way
 * has got them to (window.c, "A window on its way"). A frame at a time they
 * come closer (motion_step()), and at the end strip_arrange() puts away what
 * went out of sight.
 */

static int motion_time(const struct tw_server *server, int ms) {
	return ms > 0 && server->motion_ms >= 0 ? server->motion_ms : ms;
}

static void motion_end(struct tw_desk *desk) {
	desk->motion.left = desk->motion.shade_away = 0;
	desk->motion.travel = 0;
	desk->motion.shade = desk->drawn_overview ? 1 : 0;
	for (size_t i = 0; i < TW_SLOTS; i++) {
		desk->workspaces[i].leaving = false;
		desk->workspaces[i].out = 0;
	}
}

/* What the windows of a workspace do as a motion begins. */
struct motion_start {
	const struct tw_desk *desk;
	const struct wlr_box *area, *full;
	bool leaves; /* it goes out of sight */
	int dy;      /* what is not drawn yet comes from this far below its place */
	int out;     /* what leaves goes this far below it */
	bool own;    /* and to where it is in its strip, from its card */
	/* workspace_walk visits each stack in order, including hidden windows. */
	const struct tw_column *column;
	int x, y, width, count, index;
};

static void motion_window(struct tw_window *window, void *data) {
	struct motion_start *start = data;
	struct wlr_box rest = {0};
	if (start->own && !window->floating) {
		if (start->column != window->column) {
			start->x = start->column ? start->x + start->width + gap : gap - window->workspace->view_x;
			start->column = window->column;
			start->width = column_width(window->column, start->area);
			start->y = start->area->y + gap;
			start->index = 0;
			start->count = wl_list_length(&window->column->windows);
		}
		rest.x = start->x + (window->fullscreen ? start->full->x : start->area->x);
		rest.y = window->fullscreen ? start->full->y : start->y;
		start->y += tw_stack_height(start->area->height - 2 * gap, gap, start->count, start->index++) + gap;
	}
	bool drawn = window->drawn_on == start->desk;
	window->away = (struct tw_spot){0};
	if (start->leaves) {
		if (drawn && start->own) {
			if (window->floating) {
				rest = window_floating_box(window, start->area);
			}
			window_leaves(window, rest.x, rest.y + start->out);
		} else if (drawn) {
			window_leaves(window, (int)window->to.x, (int)window->to.y + start->out);
		}
	} else if (drawn) {
		window_departs(window, NULL);
		if (!start->own && !window->floating) {
			/* Carried along: over what slides out from beside it. */
			wlr_scene_node_raise_to_top(&window->scene_tree->node);
		}
	} else if (start->own) {
		/* It has a card and had no place on the screen: it comes from where
		 * it is on its own workspace. */
		if (window->floating) {
			rest = window_floating_box(window, start->area);
		}
		window_departs(window, &(struct tw_spot){rest.x, rest.y + start->dy, 1.0});
	} else if (window->pin == TW_PIN_NONE) {
		window->away = (struct tw_spot){0, start->dy, 0};
	}
}

/* A motion begins, or takes over from the one under way. */
static void motion_begin(struct tw_desk *desk, int ms, double shade) {
	desk->motion.shade_away = desk->motion.shade - shade;
	desk->motion.left = 1;
	desk->motion.start_ms = now_ms();
	desk->motion.ms = ms;
	struct tw_output *output = desk->output;
	if (!output->animating) {
		output->animating = true;
		output->animation_last_ms = desk->motion.start_ms;
	}
	wlr_output_schedule_frame(output->wlr_output);
}

/*
 * The monitor shows another workspace. All those on the screen are one stack,
 * which slides until the new one is in place: from below for a higher number,
 * the scratchpad's being the highest. One that was still on its way out turns
 * round with the rest.
 */
static void motion_switch(struct tw_server *server, struct tw_desk *desk,
		const struct wlr_box *area, const struct wlr_box *full) {
	struct tw_workspace *from = &desk->workspaces[desk->drawn_shown];
	struct tw_workspace *to = &desk->workspaces[desk->shown];
	int at[TW_SLOTS], offsets[TW_SLOTS];
	size_t count = 0;
	for (size_t i = 0; i < TW_SLOTS; i++) {
		struct tw_workspace *workspace = &desk->workspaces[i];
		at[i] = workspace->out + (int)lround(desk->motion.left * desk->motion.travel);
		if (workspace->leaving || workspace == from) {
			offsets[count++] = at[i];
		}
	}
	int travel = to->leaving ? at[desk->shown] : tw_stack_join(offsets, count,
		at[desk->drawn_shown], to > from ? full->height : -full->height);
	double shade = desk->motion.shade;
	motion_begin(desk, motion_time(server, workspace_slide_ms), 0);
	desk->motion.shade = shade;
	desk->motion.travel = travel;
	for (size_t i = 0; i < TW_SLOTS; i++) {
		struct tw_workspace *workspace = &desk->workspaces[i];
		struct motion_start start = {.desk = desk, .area = area, .full = full, .dy = travel};
		if (workspace != to && (workspace->leaving || workspace == from)) {
			start.leaves = true;
			start.out = at[i] - travel - workspace->out;
			workspace->leaving = true;
			workspace->out = at[i] - travel;
		} else {
			workspace->leaving = false;
			workspace->out = 0;
		}
		workspace_walk(workspace, 0, motion_window, &start);
	}
}

/* How far below the monitor a workspace is while `shown` is on it: of those
 * with windows, the next one down begins where that one ends. */
static int workspace_below(const struct tw_desk *desk, size_t index, size_t shown,
		int height) {
	int rows = index == shown ? 0 : 1;
	size_t low = index < shown ? index : shown, high = index < shown ? shown : index;
	for (size_t i = low + 1; i < high; i++) {
		const struct tw_workspace *between = &desk->workspaces[i];
		rows += !wl_list_empty(&between->columns) || !wl_list_empty(&between->floating);
	}
	return (index < shown ? -rows : rows) * height;
}

/*
 * The overview opens, or closes: as seen from further and further away, or
 * back. The windows of the other workspaces come from above and below the
 * monitor, where a switch would find them, and go back there.
 */
static void motion_overview(struct tw_server *server, struct tw_desk *desk, bool opens,
		const struct wlr_box *area, const struct wlr_box *full) {
	size_t shown = opens ? desk->drawn_shown : desk->shown;
	motion_begin(desk, motion_time(server, overview_slide_ms), opens ? 1 : 0);
	desk->motion.travel = 0;
	for (size_t i = 0; i < TW_SLOTS; i++) {
		struct tw_workspace *workspace = &desk->workspaces[i];
		int below = workspace_below(desk, i, shown, full->height);
		struct motion_start start = {.desk = desk, .area = area, .full = full,
			.leaves = opens ? i == TW_SCRATCH : i != shown, .own = true,
			.dy = below, .out = below};
		if (!opens && i == shown) {
			/* The scratchpad has no card to come from. */
			start.own = false;
			start.dy = i == TW_SCRATCH ? full->height : 0;
		}
		workspace->leaving = start.leaves;
		workspace->out = start.leaves ? below : 0;
		workspace_walk(workspace, 0, motion_window, &start);
	}
}

/* Looks at what a monitor is to show now, before its windows are placed.
 * `area` is NULL if it shows nothing. */
static void motion_look(struct tw_server *server, struct tw_desk *desk, bool overview,
		const struct wlr_box *area, const struct wlr_box *full) {
	bool drawn = desk->drawn, was_overview = desk->drawn_overview;
	desk->drawn = area != NULL;
	desk->drawn_overview = overview;
	if (area == NULL || !drawn) {
		motion_end(desk);
	} else if (overview != was_overview) {
		if (motion_time(server, overview_slide_ms) > 0) {
			motion_overview(server, desk, overview, area, full);
		} else {
			motion_end(desk);
		}
	} else if (!overview && desk->shown != desk->drawn_shown) {
		if (motion_time(server, workspace_slide_ms) > 0) {
			motion_switch(server, desk, area, full);
		} else {
			motion_end(desk);
		}
	}
	desk->drawn_shown = desk->shown;
}

static void motion_visit(struct tw_window *window, void *data) {
	window_step(window);
}

/* --- The overview ----------------------------------------------------------- */

/* Whether the window is part of what a drag is carrying (its column, or a
 * dialog itself). Those are left where the pointer put them until it drops. */
static bool overview_drags(const struct tw_server *server, const struct tw_window *window) {
	if (server->overview_drag == NULL) {
		return false;
	}
	const struct tw_window *drag = server->overview_drag;
	if (window == drag) {
		return true;
	}
	return !drag->floating && drag->column != NULL && window->column == drag->column;
}

/* Lets go of the windows a drag raised, and of the drag itself. */
static void overview_drag_reset(struct tw_server *server) {
	if (server->overview_drag == NULL) {
		return;
	}
	/* A dialog was raised over the others to be carried: back among them,
	 * in the order of their list. */
	struct tw_window *drag = server->overview_drag, *window;
	if (drag->floating) {
		wl_list_for_each_reverse(window, &drag->workspace->floating, link) {
			wlr_scene_node_raise_to_top(&window->scene_tree->node);
		}
	}
	server->overview_drag = NULL;
	server->overview_press_window = NULL;
	wl_list_for_each(window, &server->scaled, overview_link) {
		if (window->overview_raised) {
			window_overview_raise(window, false);
		}
	}
	cursor_set_name(server, "default");
}

/* One window of an exploded workspace, at `box` in its card's own space
 * (natural pixels from the card's corner), drawn in the card at `zoom`. The
 * client keeps the size it has in the workspace: a tiled window is told it
 * again, a dialog picks its own. */
static void window_explode(struct tw_server *server, struct tw_window *window,
		const struct wlr_box *box, const struct tw_box *card, double zoom,
		bool live, bool configure) {
	if (overview_drags(server, window)) {
		/* Carried: where the pointer has it. Its place is kept free in
		 * the card until it is dropped. A window opening or closing may
		 * change the zoom meanwhile; it shrinks or grows about the
		 * pointer, so as not to lie over the others at the old size. */
		if (window->overview_zoom != zoom) {
			double by = zoom / window->overview_zoom;
			int px = server->overview_drag_last_x, py = server->overview_drag_last_y;
			struct wlr_box at = window->overview_box;
			at.x = px + (int)lround((at.x - px) * by);
			at.y = py + (int)lround((at.y - py) * by);
			at.width = (int)lround(at.width * by);
			at.height = (int)lround(at.height * by);
			window_scale(window, &at, zoom);
		}
		return;
	}
	window_apply_fullscreen(window);
	/* Not by way of `box`, which as a place would be at the top left of the
	 * whole layout: on another monitor, which the window would be told it
	 * entered, at every arrange. */
	window_fit(window, box->width, box->height, configure);
	struct tw_box mapped = tw_overview_map(
		(struct tw_box){box->x, box->y, box->width, box->height}, *card, zoom);
	window_scale(window, &(struct wlr_box){mapped.x, mapped.y, mapped.width,
		mapped.height}, zoom);
	window_show_overview(window, true, live);
}

/*
 * One workspace exploded. Its columns go left to right, then its dialogs,
 * `space` apart, each window the size it really has: a fullscreen one is as
 * big as its output and does not cover the rest. Returns the card's natural
 * size, the box around its windows (nothing is drawn behind them), 0 if the
 * workspace has none. With `card` (where the card is on the output) the
 * windows are also placed in it at `zoom`, `live` ones awake and the rest
 * showing their last frame.
 */
static struct tw_box workspace_explode(struct tw_server *server,
		struct tw_workspace *workspace, const struct wlr_box *area,
		const struct wlr_box *full, int space, const struct tw_box *card,
		double zoom, bool live) {
	int x = 0, bottom = 0;
	bool any = false;
	struct tw_column *column;
	struct tw_window *window;

	wl_list_for_each(column, &workspace->columns, link) {
		int count = wl_list_length(&column->windows), index = 0;
		int avail = area->height - 2 * gap;
		int normal = column_width(column, area), width = normal, y = 0;
		wl_list_for_each(window, &column->windows, link) {
			struct wlr_box box = {x, y, normal, 0};
			if (window->fullscreen) {
				box.width = full->width;
				box.height = full->height;
			} else {
				box.height = tw_stack_height(avail, gap, count, index);
			}
			index++;
			y += box.height + space;
			width = box.width > width ? box.width : width;
			any = true;
			if (card != NULL) {
				window_explode(server, window, &box, card, zoom, live, true);
			}
		}
		bottom = y - space > bottom ? y - space : bottom;
		x += width + space;
	}

	wl_list_for_each(window, &workspace->floating, link) {
		struct wlr_box geometry = window_geometry(window);
		struct wlr_box box = {x, 0, geometry.width > 0 ? geometry.width : 1,
			geometry.height > 0 ? geometry.height : 1};
		x += box.width + space;
		bottom = box.height > bottom ? box.height : bottom;
		any = true;
		if (card != NULL) {
			window_explode(server, window, &box, card, zoom, live, false);
		}
	}
	if (card != NULL) {
		workspace->asleep = false;
		workspace->on_output = true;
	}
	return any ? (struct tw_box){0, 0, x - space, bottom} : (struct tw_box){0};
}

/* What the overview makes of one monitor: where each workspace's card is (an
 * empty cell for one that has no row), at what zoom, and the natural space
 * between windows and between cards. */
struct overview_layout {
	struct tw_box cells[TW_WORKSPACES];
	double zoom;
	int space;
};

/* The monitor's boxes and its layout; false if it has no output to draw on. */
static bool overview_layout_make(struct tw_output *output, struct wlr_box *area,
		struct wlr_box *full, struct overview_layout *layout) {
	if (output == NULL || output->desk == NULL || !output_in_use(output) ||
			!output_boxes(output, area, full)) {
		return false;
	}
	layout->space = (int)lround(full->height *
		(double)overview_gap.num / overview_gap.den);
	struct tw_box sizes[TW_WORKSPACES];
	for (size_t i = 0; i < TW_WORKSPACES; i++) {
		sizes[i] = workspace_explode(output->server, &output->desk->workspaces[i],
			area, full, layout->space, NULL, 0, false);
	}
	/* The shown workspace has a row even with no windows, the size of one:
	 * nothing is drawn there, but the room says where one is. */
	size_t shown = output->desk->shown;
	if (shown < TW_WORKSPACES && sizes[shown].width == 0) {
		sizes[shown] = (struct tw_box){0, 0,
			tw_column_width(area->width, gap, column_widths[default_column_width]),
			tw_stack_height(area->height - 2 * gap, gap, 1, 0)};
	}
	int margin = 2 * layout->space;
	layout->zoom = tw_overview_pack((struct tw_box){full->x + margin, full->y + margin,
		full->width - 2 * margin, full->height - 2 * margin}, sizes, TW_WORKSPACES,
		overview_card_spacing * layout->space, tw_overview_zoom(overview_zoom),
		layout->cells);
	return true;
}

/* The column for an output's desk, and the output's box; false if it has no
 * output to show it on. */
static bool overview_cells_for(struct tw_output *output, struct tw_box cells[TW_WORKSPACES],
		struct wlr_box *full) {
	struct overview_layout layout;
	struct wlr_box area;
	if (!overview_layout_make(output, &area, full, &layout)) {
		return false;
	}
	memcpy(cells, layout.cells, sizeof(layout.cells));
	return true;
}

void overview_backdrop_clear(struct tw_output *output) {
	if (output->overview_backdrop != NULL) {
		wlr_scene_node_destroy(&output->overview_backdrop->node);
		output->overview_backdrop = NULL;
	}
}

/* The dim behind the cards, as dark as the overview is open. A closed one
 * keeps none. */
static void overview_backdrop(struct tw_output *output, const struct wlr_box *full,
		double shade) {
	if (shade <= 0) {
		overview_backdrop_clear(output);
		return;
	}
	if (output->overview_backdrop == NULL) {
		output->overview_backdrop = wlr_scene_rect_create(output->server->overview_tree,
			full->width, full->height, (float[4]){0});
		if (output->overview_backdrop == NULL) {
			return;
		}
	}
	float color[4] = {overview_backdrop_color[0], overview_backdrop_color[1],
		overview_backdrop_color[2], (float)(overview_backdrop_color[3] * shade)};
	wlr_scene_rect_set_color(output->overview_backdrop, color);
	wlr_scene_rect_set_size(output->overview_backdrop, full->width, full->height);
	wlr_scene_node_set_position(&output->overview_backdrop->node, full->x, full->y);
}

static void overview_outline_destroy(struct tw_server *server) {
	if (server->overview_outline == NULL) {
		return;
	}
	wlr_scene_node_destroy(&server->overview_outline->node);
	server->overview_outline = NULL;
	memset(server->overview_edges, 0, sizeof(server->overview_edges));
}

/* Frames `box`, on the outside, `width` wide, and as clearly as the overview
 * is open; nothing if `box` is NULL. Never past the edge of its monitor,
 * `full`, where the window may still be on its way from. */
static void overview_outline(struct tw_server *server, const struct wlr_box *box,
		int width, const struct wlr_box *full, double shade) {
	if (box == NULL || width <= 0 || overview_outline_color[3] <= 0) {
		if (server->overview_outline != NULL) {
			wlr_scene_node_set_enabled(&server->overview_outline->node, false);
		}
		return;
	}
	if (server->overview_outline == NULL) {
		/* Among the dialogs: above every card, under the bars. */
		server->overview_outline = wlr_scene_tree_create(server->float_tree);
		if (server->overview_outline == NULL) {
			return;
		}
		for (size_t i = 0; i < LENGTH(server->overview_edges); i++) {
			server->overview_edges[i] = wlr_scene_rect_create(
				server->overview_outline, 0, 0, overview_outline_color);
			if (server->overview_edges[i] == NULL) {
				overview_outline_destroy(server);
				return;
			}
		}
	}
	const struct wlr_box edges[] = {
		{box->x - width, box->y - width, box->width + 2 * width, width},
		{box->x - width, box->y + box->height, box->width + 2 * width, width},
		{box->x - width, box->y, width, box->height},
		{box->x + box->width, box->y, width, box->height},
	};
	for (size_t i = 0; i < LENGTH(edges); i++) {
		struct wlr_scene_rect *rect = server->overview_edges[i];
		struct wlr_box edge;
		wlr_box_intersection(&edge, &edges[i], full);
		float color[4];
		for (size_t j = 0; j < 4; j++) {
			color[j] = overview_outline_color[j] * (float)shade;
		}
		wlr_scene_rect_set_size(rect, edge.width, edge.height);
		wlr_scene_node_set_position(&rect->node, edge.x, edge.y);
		wlr_scene_rect_set_color(rect, color);
	}
	wlr_scene_node_set_enabled(&server->overview_outline->node, true);
	wlr_scene_node_raise_to_top(&server->overview_outline->node);
}

/*
 * Shows which window is selected in the overview: the focused one of the
 * active workspace, where Return goes, or the one being carried. It is framed
 * and every other window is shaded. A selected workspace with no windows has
 * its row framed instead.
 */
static void overview_mark(struct tw_server *server) {
	if (!server->overview_open) {
		return;
	}
	struct tw_workspace *active = server->active;
	struct tw_window *selected = server->overview_drag != NULL ?
		server->overview_drag : active->focused;
	struct tw_window *window;
	wl_list_for_each(window, &server->scaled, overview_link) {
		window_overview_dim(window, window->overviewed &&
			window != selected && !overview_drags(server, window));
	}

	struct overview_layout layout;
	struct wlr_box area, full = {0}, cell;
	const struct wlr_box *box = NULL;
	int width = 0;
	if (overview_layout_make(active->desk->output, &area, &full, &layout)) {
		/* Never over a neighbour: the gap shrinks with the zoom. */
		int room = (int)(layout.space * layout.zoom);
		room = room > 1 ? room : 1;
		width = overview_outline_width < room ? overview_outline_width : room;
		size_t index = workspace_index(active);
		if (selected != NULL) {
			box = selected->overviewed ? &selected->overview_box : NULL;
			if (box != NULL && selected->drifting) {
				cell = (struct wlr_box){(int)selected->drawn.x, (int)selected->drawn.y,
					(int)lround(selected->width * selected->drawn.zoom),
					(int)lround(selected->height * selected->drawn.zoom)};
				box = &cell;
			}
		} else if (index < TW_WORKSPACES && index == active->desk->shown) {
			cell = (struct wlr_box){layout.cells[index].x, layout.cells[index].y,
				layout.cells[index].width, layout.cells[index].height};
			box = &cell;
		}
	}
	overview_outline(server, box, width, &full, active->desk->motion.shade);
}

/* Scrolls a workspace's view just far enough to show the focused column
 * completely. A column that a rule asked to have centred (`centre`) is
 * centred instead, once, as Mod+C would: the first arrange that has an output
 * to measure by, which for a column opened in the scratchpad is the first time
 * it is shown. */
static void workspace_view_fit(struct tw_workspace *workspace,
		const struct wlr_box *area) {
	int x = gap, centre_x = 0, centre_w = 0;
	bool centre = false;
	struct tw_column *column;
	if (wl_list_empty(&workspace->columns)) {
		workspace->view_x = 0; /* nothing left to have centred */
		return;
	}
	wl_list_for_each(column, &workspace->columns, link) {
		int width = column_width(column, area);
		if (workspace->tiled != NULL && workspace->tiled->column == column) {
			workspace->view_x = tw_view_fit(workspace->view_x, area->width, x, width,
				column_margin(column));
		}
		if (column->centre) {
			column->centre = false;
			centre = true;
			centre_x = x;
			centre_w = width;
		}
		x += width + gap;
	}
	if (centre) {
		workspace->view_x = tw_view_center(area->width, centre_x, centre_w);
	}
	/* x is now the width of the whole strip. Closing or merging columns
	 * shortens it; scroll back rather than show blank space. */
	workspace->view_x = tw_view_clamp(workspace->view_x, area->width, x);
}

static void workspace_arrange(struct tw_server *server, struct tw_workspace *workspace,
		const struct wlr_box *area, const struct wlr_box *full, bool shown) {
	/* Scroll just far enough to show the focused column completely. During
	 * a swipe the fingers decide instead. */
	if (!workspace->swiping) {
		workspace_view_fit(workspace, area);
		/* Only a workspace that is and was on screen is worth animating:
		 * one that just appeared is simply there. */
		if (!shown || !workspace->on_output || scroll_stiffness <= 0) {
			workspace->view_pos = workspace->view_x;
			workspace->view_velocity = 0;
		}
	}
	workspace->asleep = false;
	workspace->on_output = true;
	workspace_slide(workspace, area, shown);
	workspace_place(server, workspace, area, full, shown);
}

/*
 * Windows were placed anew. What is on screen decides whether a video player
 * may keep the screen on, and what is under the pointer may have changed
 * without the pointer moving: a lock, another workspace, a window closing.
 */
static void windows_moved(struct tw_server *server) {
	idle_update_inhibited(server);
	pointer_refocus(server);
}

static void focus_arrange(struct tw_server *server) {
	focus_update(server);
	strip_arrange(server);
}

/* Only a change confined to one desk (a width, or finishing its motion)
 * can skip the others. A focus or visibility change always visits them all. */
static void arrange(struct tw_server *server, struct tw_desk *only) {
	/* With the screen off or locked every window is suspended. */
	bool shown = screen_on(server);
	bool overview = server->overview_open && shown;
	if (!only) {
		pins_follow(server);
	}
	struct tw_desk *desk;
	wl_list_for_each(desk, &server->desks, link) {
		if (only && only != desk) {
			continue;
		}
		struct tw_output *output = desk->output;
		bool over = overview && output != NULL;
		struct overview_layout layout;
		struct wlr_box area, full;
		bool draws = shown && output_boxes(output, &area, &full);
		motion_look(server, desk, over, draws ? &area : NULL, &full);
		bool have_output = over && overview_layout_make(output, &area, &full, &layout);
		if (output != NULL) {
			overview_backdrop(output, &full, draws ? desk->motion.shade : 0);
		}
		if (have_output) {
			/* The overview does not glide. */
			output->animating = desk->motion.left > 0;
		}

		for (size_t i = 0; i < TW_SLOTS; i++) {
			struct tw_workspace *workspace = &desk->workspaces[i];
			if (over) {
				/* The overview has no card for the scratchpad. */
				if (!have_output || i == TW_SCRATCH) {
					workspace_suspend(workspace);
					continue;
				}
				/* Moving, resizing or closing a column scrolls the
				 * shown workspace's view to it at once, so that closing
				 * the overview finds it settled; the card shows the
				 * whole strip and does not glide. */
				workspace->placed = workspace->sliding = false;
				if (i == desk->shown && !workspace->swiping) {
					workspace_view_fit(workspace, &area);
					workspace->view_pos = workspace->view_x;
					workspace->view_velocity = 0;
				}
				workspace_explode(server, workspace, &area, &full, layout.space,
					&layout.cells[i], layout.zoom, i == desk->shown);
				continue;
			}

			struct tw_output *wo = workspace_output(workspace);
			if (!output_boxes(wo, &area, &full)) {
				workspace_suspend(workspace);
				continue;
			}
			workspace_arrange(server, workspace, &area, &full, shown);

			/* If the view is not where it should be, glide there. The
			 * animation is stepped from the output's frame handler, so
			 * it costs nothing once it has arrived. */
			if (shown && ((!workspace->swiping && workspace->view_pos != workspace->view_x) ||
					workspace->sliding)) {
				if (!wo->animating) {
					wo->animating = true;
					wo->animation_last_ms = now_ms();
				}
				wlr_output_schedule_frame(wo->wlr_output);
			}
		}
	}
	/* A pinned window that had the focus has just gone out of the way of a
	 * fullscreen one: the keyboard goes to what is on screen. */
	struct tw_workspace *active = server->active;
	if (!server->overview_open && active->focused != NULL && active->focused->floating &&
			active->focused->pin != TW_PIN_NONE && workspace_fullscreen(active) != NULL) {
		active->focused = active->tiled;
		focus_update(server);
	}
	overview_mark(server);
	windows_moved(server);
}

void strip_arrange(struct tw_server *server) {
	arrange(server, NULL);
}

/* One step of the motion of an output's desk; false once it is over. */
static bool motion_step(struct tw_output *output, int64_t now) {
	struct tw_server *server = output->server;
	struct tw_desk *desk = output->desk;
	struct wlr_box area, full;
	if (desk == NULL || desk->motion.left <= 0) {
		return false;
	}
	double left = tw_slide_left(now - desk->motion.start_ms, desk->motion.ms);
	if (left <= 0 || !output_boxes(output, &area, &full)) {
		motion_end(desk);
		arrange(server, desk);
		return false;
	}
	desk->motion.left = left;
	desk->motion.shade = (desk->drawn_overview ? 1 : 0) + left * desk->motion.shade_away;
	overview_backdrop(output, &full, desk->motion.shade);
	for (size_t i = 0; i < TW_SLOTS; i++) {
		workspace_walk(&desk->workspaces[i], 0, motion_visit, NULL);
	}
	overview_mark(server);
	return true;
}

/* One step of the glide of the view and the slide of the columns of the
 * workspace an output shows; whether they go on. */
static bool workspace_animate(struct tw_output *output, double dt) {
	struct tw_server *server = output->server;
	struct tw_workspace *workspace = output_workspace(output);
	struct wlr_box area, full;
	/* The overview is drawn from the settled view; a glide must not put the
	 * windows back at their unscaled places. */
	if (server->overview_open || workspace == NULL || workspace->swiping ||
			!screen_on(server) || !output_boxes(output, &area, &full) ||
			(workspace->view_pos == workspace->view_x && !workspace->sliding)) {
		return false;
	}
	tw_spring_step(&workspace->view_pos, &workspace->view_velocity, workspace->view_x,
		sqrt(scroll_stiffness), scroll_damping / 1000.0, dt < 0.1 ? dt : 0.1);
	bool arrived = tw_spring_settled(workspace->view_pos, workspace->view_velocity,
		workspace->view_x);
	if (arrived) {
		workspace->view_pos = workspace->view_x;
		workspace->view_velocity = 0;
	}
	if (workspace->sliding && now_ms() - workspace->slide_start_ms >= slide_ms) {
		workspace->sliding = false; /* the last step puts every column in its place */
	}
	workspace_place(server, workspace, &area, &full, true);
	windows_moved(server);
	return !arrived || workspace->sliding;
}

bool strip_animate(struct tw_output *output) {
	if (!output->animating) {
		return false;
	}
	int64_t now = now_ms();
	double dt = (double)(now - output->animation_last_ms) / 1000.0;
	output->animation_last_ms = now;
	bool moves = motion_step(output, now);
	bool glides = workspace_animate(output, dt);
	output->animating = moves || glides;
	if (!output->animating) {
		wlr_log(WLR_DEBUG, "output %s: at rest", output->wlr_output->name);
	}
	return output->animating;
}

/* --- Touchpad swipe --------------------------------------------------------- */

/* The workspace a swipe began on, which may no longer be the active one. */
static struct tw_workspace *swiping_workspace(struct tw_server *server) {
	struct tw_desk *desk;
	wl_list_for_each(desk, &server->desks, link) {
		for (size_t i = 0; i < TW_SLOTS; i++) {
			if (desk->workspaces[i].swiping) {
				return &desk->workspaces[i];
			}
		}
	}
	return NULL;
}

/* Time between two swipe events, in seconds. */
static double swipe_seconds(const struct tw_workspace *workspace, uint32_t time_msec) {
	return (double)(time_msec - workspace->swipe_time_msec) / 1000.0;
}

void strip_swipe_begin(struct tw_server *server, uint32_t time_msec) {
	struct tw_workspace *workspace = server->active;
	struct tw_output *output = output_focused(server);
	struct tw_workspace *earlier = swiping_workspace(server);
	if (earlier != NULL) {
		earlier->swiping = false; /* its end never came */
	}
	workspace->swiping = true;
	workspace->view_velocity = 0;
	workspace->swipe_time_msec = time_msec;
	if (output != NULL) {
		output->animating = false;
	}
}

/* workspace_slide records the destination, even while the column is
 * moving. The last column gives the whole length until the next arrange. */
static int strip_width(struct tw_workspace *workspace, const struct wlr_box *area) {
	if (wl_list_empty(&workspace->columns)) {
		return gap;
	}
	struct tw_column *column;
	if (workspace->placed) {
		column = wl_container_of(workspace->columns.prev, column, link);
		return column->x + column->w + gap;
	}
	int total = gap;
	wl_list_for_each(column, &workspace->columns, link) {
		total += column_width(column, area) + gap;
	}
	return total;
}

void strip_swipe_update(struct tw_server *server, double dx, uint32_t time_msec) {
	struct tw_workspace *workspace = swiping_workspace(server);
	struct wlr_box area, full;
	if (server->overview_open || workspace == NULL ||
			!workspace_boxes(workspace, &area, &full)) {
		return;
	}
	/* The strip follows the fingers, so the view moves the other way. Keep a
	 * smoothed speed for the glide after they lift. */
	workspace->view_velocity = tw_swipe_speed(workspace->view_velocity, -dx,
		swipe_seconds(workspace, time_msec));
	workspace->swipe_time_msec = time_msec;
	/* Past either end of the strip the fingers meet resistance. */
	double move = -dx;
	if (swipe_rubber > 0) {
		int total = strip_width(workspace, &area);
		double low = tw_view_clamp(INT_MIN / 2, area.width, total);
		double high = tw_view_clamp(INT_MAX / 2, area.width, total);
		double over = workspace->view_pos < low ? workspace->view_pos - low :
			workspace->view_pos > high ? workspace->view_pos - high : 0;
		move = tw_rubber(over, move, swipe_rubber);
	}
	workspace->view_pos += move;

	workspace_place(server, workspace, &area, &full, screen_on(server));
	windows_moved(server);
}

/*
 * Picks where the strip comes to rest after a swipe: the column edge nearest
 * to where it would have coasted. Focus then follows the view, staying on the
 * focused column if it is still entirely visible.
 */
static void workspace_snap(struct tw_workspace *workspace, const struct wlr_box *area) {
	double projected = workspace->view_pos + workspace->view_velocity * 0.15;
	struct tw_column *column;

	int total = strip_width(workspace, area);

	/* Candidates: each column flush left, and the far end of the strip. */
	int best = tw_view_clamp(total, area->width, total);
	int x = gap;
	wl_list_for_each(column, &workspace->columns, link) {
		int candidate = tw_view_clamp(x - column_margin(column), area->width, total);
		if (fabs(candidate - projected) < fabs(best - projected)) {
			best = candidate;
		}
		x += (workspace->placed ? column->w : column_width(column, area)) + gap;
	}
	workspace->view_x = best;

	struct tw_column *focused = workspace->tiled != NULL ? workspace->tiled->column : NULL;
	struct tw_column *first_whole = NULL, *first_partial = NULL;
	x = gap;
	wl_list_for_each(column, &workspace->columns, link) {
		int width = (workspace->placed ? column->w : column_width(column, area));
		int margin = column_margin(column);
		if (x >= best + area->width) {
			break;
		}
		if (x - margin >= best && x + width + margin <= best + area->width) {
			if (column == focused) {
				return;
			}
			if (first_whole == NULL) {
				first_whole = column;
			}
		} else if (first_partial == NULL && tw_column_visible(best, area->width, x, width)) {
			first_partial = column;
		}
		x += width + gap;
	}
	struct tw_column *target = first_whole != NULL ? first_whole : first_partial;
	if (target != NULL) {
		/* A dialog in front keeps the keyboard; the strip's focus moves
		 * behind it. */
		if (workspace->focused == workspace->tiled) {
			workspace->focused = target->active;
		}
		workspace->tiled = target->active;
	}
}

void strip_swipe_end(struct tw_server *server, bool cancelled, uint32_t time_msec) {
	struct tw_workspace *workspace = swiping_workspace(server);
	struct wlr_box area, full;
	if (workspace == NULL) {
		return;
	}
	workspace->swiping = false;
	if (server->overview_open) {
		/* A sideways drag has nowhere to go in the overview; the vertical
		 * swipe's workspace change is handled before this is reached. */
		workspace->view_velocity = 0;
		focus_arrange(server);
		return;
	}
	/* Fingers that came to rest before lifting set the strip down there,
	 * whatever speed they had before. */
	workspace->view_velocity = tw_swipe_release(workspace->view_velocity,
		swipe_seconds(workspace, time_msec));
	/* A cancelled swipe glides back to where it started. */
	if (!cancelled && workspace_boxes(workspace, &area, &full)) {
		workspace_snap(workspace, &area);
	}
	focus_arrange(server);
}

/* --- Focus ------------------------------------------------------------------ */

void focus_update(struct tw_server *server) {
	/* The active window is the focused one of the active workspace. Outside
	 * the overview tw draws nothing to mark it: its client is told, and
	 * shows it in its own way (a text cursor, a brighter title). It stays
	 * the active window while a layer surface borrows the keyboard. */
	struct tw_window *window = server->active->focused;
	if (server->focused != window) {
		if (server->focused != NULL) {
			wlr_xdg_toplevel_set_activated(server->focused->xdg_toplevel, false);
			server->previous = server->focused;
		}
		if (server->previous == window) {
			server->previous = NULL;
		}
		server->focused = window;
		if (window != NULL) {
			window->urgent = 0;
			window->opening.agents = false; /* the user's, from now on */
			wlr_xdg_toplevel_set_activated(window->xdg_toplevel, true);
		}
	}

	/* The overview's mark follows, also where nothing is arranged: the
	 * pointer moved to another monitor. */
	overview_mark(server);

	/* Keyboard: the lock screen if locked, else a layer surface that asked
	 * for it (a launcher), else nothing while the overview is open (it owns
	 * the keyboard, as in niri), else the active window. */
	struct wlr_surface *surface;
	if (server->locked) {
		surface = lock_keyboard_surface(server);
	} else {
		surface = layer_keyboard_surface(server);
		if (surface == NULL && !server->overview_open && window != NULL) {
			surface = window->xdg_toplevel->base->surface;
		}
	}
	if (surface == server->seat->keyboard_state.focused_surface) {
		return;
	}
	/* An open menu holds the keyboard and the pointer (a grab), and would
	 * keep them through the change, through a lock too. It closes. So does
	 * a drag, but only for a lock: a window opening during one (a download
	 * finishing) should not make the user drop what they carry. */
	if (server->seat->drag == NULL || server->locked) {
		wlr_seat_keyboard_end_grab(server->seat);
		wlr_seat_pointer_end_grab(server->seat);
	}
	agent_keyboard_yield(server, surface);
	if (surface == NULL) {
		wlr_seat_keyboard_notify_clear_focus(server->seat);
	} else {
		/* No keys are said to be held. The one down is most often the
		 * binding's that moved the focus, whose release goes to nobody, and
		 * a client told of it would take it as stuck. */
		wlr_seat_keyboard_notify_enter(server->seat, surface, NULL, 0,
			&wlr_seat_get_keyboard(server->seat)->modifiers);
	}
	/* A pointer lock, and a hold on the shortcuts, belong to the window with
	 * the keyboard. */
	pointer_constraint_update(server);
	shortcuts_inhibit_update(server);
}

/* A monitor shows another of its workspaces, remembering the one it showed. */
static void desk_show(struct tw_desk *desk, size_t index) {
	if (desk->shown != index) {
		desk->previous = desk->shown;
		desk->shown = index;
	}
}

/* Makes a workspace the active one, shown on its monitor in place of the
 * one there. False for a workspace whose monitor is gone, and for the
 * scratchpad while the overview, which has no card for it, is open. */
static bool workspace_activate(struct tw_server *server, struct tw_workspace *workspace) {
	if (workspace->desk->output == NULL ||
			(server->overview_open && workspace_index(workspace) == TW_SCRATCH)) {
		return false;
	}
	desk_show(workspace->desk, workspace_index(workspace));
	server->active = workspace;
	return true;
}

static void focus_only(struct tw_window *window) {
	struct tw_server *server = window->server;
	struct tw_workspace *workspace = window->workspace;
	/* Out of sight with its monitor (asked for by a program): it stays
	 * there until its windows come over to a monitor that is here. */
	if (!workspace_activate(server, workspace)) {
		return;
	}
	workspace->focused = window;
	if (window->floating) {
		wl_list_remove(&window->link);
		floating_push(workspace, window);
	} else {
		workspace->tiled = window;
		window->column->active = window;
	}
	focus_update(server);
}

void window_focus(struct tw_window *window) {
	focus_only(window);
	strip_arrange(window->server);
}

/* --- Windows coming and going ----------------------------------------------- */

/* Takes a window out of the strip to float in front of it, at a size of its
 * own choosing. */
static void window_float(struct tw_window *window) {
	struct tw_workspace *workspace = window->workspace;
	struct tw_window *next = column_take(window);
	if (window->pin != TW_PIN_NONE) {
		workspace->desk->pins_at = NULL;
	}
	if (workspace->tiled == window) {
		workspace->tiled = next;
	}
	window_set_floating(window, true);
	floating_push(workspace, window);
}

/* Puts a floating window into the strip. The strip's focus moves to it if
 * it had the focus, and is never left NULL while the strip has a column. */
static bool window_tile(struct tw_window *window) {
	struct tw_workspace *workspace = window->workspace;
	struct wl_list *prev = window->link.prev;
	wl_list_remove(&window->link);
	if (!strip_insert(workspace, window, NULL)) {
		wl_list_insert(prev, &window->link);
		return false;
	}
	window_set_floating(window, false);
	if (workspace->focused == window || workspace->tiled == NULL) {
		workspace->tiled = window;
	}
	return true;
}

void window_set_fullscreen(struct tw_window *window, bool fullscreen) {
	if (window->fullscreen == fullscreen) {
		return;
	}
	if (fullscreen && window->floating) {
		if (window->xdg_toplevel->parent != NULL || !window_tile(window)) {
			return;
		}
		window->float_after_fullscreen = true;
	} else if (fullscreen && !column_single(window->column) && !window_expel(window, +1)) {
		return;
	}
	window->fullscreen = fullscreen;
	if (!fullscreen && window->float_after_fullscreen) {
		window->float_after_fullscreen = false;
		window_float(window);
	}
	graphics_update(window->server);
}

bool strip_add(struct tw_window *window) {
	struct tw_server *server = window->server;
	const struct tw_rule *rule = window->rule;
	/* A rule can send it to another workspace or monitor, where it opens
	 * without taking the focus from the one in view (`server->active` stays
	 * where it is). */
	struct tw_workspace *workspace = opening_workspace(window);
	/* What the agent has opened leaves the focus, too. */
	bool agents = window->opening.agents, before = false;
	/* Its state is settled here as if it had been asked for now: the
	 * initial commit only told the client what to expect. A client may have
	 * changed its mind about fullscreen since. */
	bool fullscreen = window->xdg_toplevel->requested.fullscreen;
	window->pin = rule != NULL ? rule->pin : TW_PIN_NONE;
	/* `unfocused` leaves the focus where it is, unless nothing has it. */
	bool focus = (!agents && (rule == NULL || !rule->unfocused)) ||
		(workspace->focused == NULL && window->pin == TW_PIN_NONE);
	window->fullscreen = window->float_after_fullscreen = false;
	window->home = NULL;
	if (window->floating) {
		workspace_join(window, workspace);
		if (agents) {
			floating_push_behind(workspace, window, opening_beside(window));
		} else {
			floating_push(workspace, window);
		}
	} else if (strip_insert(workspace, window,
			agents ? opening_link(window, workspace, &before) : NULL)) {
		if (focus || workspace->tiled == NULL) {
			workspace->tiled = window;
		}
		if (rule != NULL && rule->maximized) {
			window->column->maximized = true;
		} else if (rule != NULL && rule->width.den > 0) {
			window->column->permille = permille(rule->width);
		}
		window->column->centre = rule != NULL && rule->centered;
	} else {
		return false;
	}
	if (focus) {
		workspace->focused = window;
	}
	window_set_fullscreen(window, fullscreen);
	if (before && window->column != NULL) {
		strip_lengthen(window->column);
	}
	if (window->floating && window->fullscreen_applied) {
		/* Told it was fullscreen at its first commit, which it no longer
		 * wants or, having a parent now, may not have: it is a dialog
		 * after all, sized by itself. */
		window_set_floating(window, true);
	}
	focus_arrange(server);
	return true;
}

void strip_remove(struct tw_window *window) {
	struct tw_server *server = window->server;
	if (server->overview_press_window == window) {
		server->overview_press_window = NULL;
	}
	if (server->overview_return_window == window) {
		server->overview_return_window = NULL;
	}
	if (overview_drags(server, window)) {
		/* What was being carried is gone: let go of it, and of what was
		 * raised with it, before its column goes too. */
		overview_drag_reset(server);
	}
	window_remove(window);
	if (server->moved == window) {
		server->moved = NULL; /* the mouse lets go of nothing */
	}
	if (server->hovered == window) {
		server->hovered = NULL;
	}
	if (server->previous == window) {
		server->previous = NULL;
	}
	if (server->focused == window) {
		/* Cleared without telling the client: unmapped, it is sent nothing
		 * (wlroots would drop it), and initial_commit() tells it it is not
		 * activated if it maps again. */
		server->focused = NULL;
	}
	focus_arrange(server);
}

/*
 * Takes the window's column, or the dialog itself, to workspace `to` and
 * gives it the focus there. The column goes next to `beside` (before or after
 * it), or with `beside` NULL after the column focused there. What it leaves
 * behind keeps its own focus unless the focus went with it. Whether or not
 * the window had the focus, its client is told only if that changes.
 */
/* Unlinks a column from its workspace, which keeps its focus on what is left. */
static void column_unlink(struct tw_column *column) {
	struct tw_workspace *from = column->workspace;
	struct tw_column *heir = column_heir(column);
	if (from->tiled != NULL && from->tiled->column == column) {
		from->tiled = heir != NULL ? heir->active : NULL;
	}
	if (from->focused != NULL && from->focused->column == column) {
		from->focused = from->tiled != NULL ? from->tiled : first_floating(from);
	}
	wl_list_remove(&column->link);
}

/* Links an unlinked column into a workspace after `after`. Its windows are
 * where the user put them, or back where they belong: no longer away from
 * home either way. */
static void column_link(struct tw_column *column, struct tw_workspace *to,
		struct wl_list *after) {
	wl_list_insert(after, &column->link);
	column->workspace = to;
	column->placed = false; /* opens there */
	struct tw_window *member;
	wl_list_for_each(member, &column->windows, link) {
		workspace_join(member, to);
		member->home = NULL;
	}
}

void strip_send(struct tw_window *window, unsigned number) {
	struct tw_workspace *from = window->workspace, *to = &from->desk->workspaces[number - 1];
	if (to == from) {
		return;
	}
	if (window->floating) {
		window_remove(window);
		workspace_join(window, to);
		window->home = NULL;
		floating_push_behind(to, window, NULL);
	} else {
		if (!column_single(window->column) && !window_expel(window, +1)) {
			return;
		}
		struct tw_column *column = window->column;
		column_unlink(column);
		column_link(column, to, to->tiled != NULL ? &to->tiled->column->link : to->columns.prev);
		to->tiled = to->tiled != NULL ? to->tiled : window;
	}
	to->focused = to->focused != NULL ? to->focused : window;
	focus_arrange(window->server);
}

void strip_set_width(struct tw_window *window, int thousandths) {
	if (window->column == NULL || window->fullscreen) {
		return;
	}
	window->column->permille = thousandths < 100 ? 100 : thousandths > 1000 ? 1000 : thousandths;
	window->column->maximized = false;
	arrange(window->server, window->workspace->desk);
}

void strip_shift(struct tw_window *window, int places) {
	struct tw_column *column = window->column;
	if (column == NULL) {
		return;
	}
	for (; places != 0; places += places < 0 ? 1 : -1) {
		struct tw_column *neighbour = column_neighbour(column, places);
		if (neighbour == NULL) {
			break;
		}
		wl_list_remove(&column->link);
		wl_list_insert(places < 0 ? neighbour->link.prev : &neighbour->link, &column->link);
	}
	strip_arrange(window->server);
}

static void window_carry(struct tw_server *server, struct tw_window *window,
		struct tw_workspace *to, struct tw_column *beside, bool before, bool follow) {
	if (window->floating) {
		window_remove(window);
		workspace_join(window, to);
		window->home = NULL;
		floating_push(to, window);
	} else {
		struct tw_column *column = window->column;
		if (column->workspace != to) {
			column_unlink(column);
		} else {
			wl_list_remove(&column->link);
		}
		struct wl_list *after;
		if (beside != NULL) {
			after = before ? beside->link.prev : &beside->link;
		} else {
			after = to->tiled != NULL ? &to->tiled->column->link : to->columns.prev;
		}
		column_link(column, to, after);
		column->active = window;
		to->tiled = window;
	}
	to->focused = window;
	if (follow) {
		workspace_activate(server, to);
	}
	focus_arrange(server);
}

/*
 * A window dropped with the mouse at lx,ly (input.c). Over a column, its own
 * column goes beside that one, on the side of its middle the pointer is on,
 * and onto that column's workspace. Anywhere else on a monitor (an empty
 * part, a dialog), it goes to the workspace that monitor shows, after the
 * column focused there; a dialog always goes that way. Dropped on itself or
 * on its own workspace's empty part, nothing moves. A pinned window goes to the
 * corner nearest to the pointer.
 */
void strip_drop(struct tw_server *server, struct tw_window *window, double lx, double ly) {
	struct tw_output *output = output_at(server, lx, ly);
	struct tw_workspace *to = output != NULL ? output_workspace(output) : NULL;
	if (to == NULL) {
		return;
	}
	double sx, sy;
	struct wlr_surface *surface = NULL;
	struct tw_window *under = window_at(server, lx, ly, &surface, &sx, &sy);
	struct tw_column *beside = NULL;
	bool before = false;
	struct wlr_box area, full;
	if (window->floating && window->pin != TW_PIN_NONE && output_boxes(output, &area, &full)) {
		bool left = lx < area.x + area.width / 2.0;
		window->pin = ly < area.y + area.height / 2.0 ?
			(left ? TW_PIN_TOP_LEFT : TW_PIN_TOP_RIGHT) :
			(left ? TW_PIN_BOTTOM_LEFT : TW_PIN_BOTTOM_RIGHT);
		if (to == window->workspace) {
			strip_arrange(server);
			return;
		}
	}
	if (!window->floating && under != NULL && !under->floating && under->workspace == to) {
		if (under->column == window->column) {
			return;
		}
		beside = under->column;
		before = lx < under->to.x + under->width / 2.0;
	} else if (to == window->workspace) {
		return;
	}
	window_carry(server, window, to, beside, before, true);
}

/* --- Actions ---------------------------------------------------------------- */

static void workspace_show(struct tw_server *server, struct tw_workspace *workspace);

/* The output on the focused one's left (direction < 0) or right. */
static struct tw_output *output_beside(struct tw_server *server, int direction) {
	return output_adjacent(output_focused(server),
		direction < 0 ? WLR_DIRECTION_LEFT : WLR_DIRECTION_RIGHT);
}

/* The strip's focused window, whether or not a dialog has the keyboard.
 * Moving focus along the strip starts from here and leaves the dialog. */
static struct tw_window *strip_window(struct tw_server *server) {
	return server->active->tiled;
}

/* The same, but only if it really is the focused window: actions that change
 * a window do nothing while a dialog is in front. */
static struct tw_window *focused_tiled(struct tw_server *server) {
	struct tw_workspace *workspace = server->active;
	return workspace->focused == workspace->tiled ? workspace->tiled : NULL;
}

void action_close(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = server->active->focused;
	if (window != NULL) {
		wlr_xdg_toplevel_send_close(window->xdg_toplevel);
	}
}

/* Past either end of the strip, or on an empty one, the focus goes on to the
 * monitor on that side, if there is one. */
void action_focus(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = strip_window(server);
	struct tw_column *column = window != NULL ? column_neighbour(window->column, arg->i) : NULL;
	if (column == NULL) {
		struct tw_output *output = output_beside(server, arg->i);
		if (output != NULL) {
			workspace_show(server, output_workspace(output));
			return;
		}
		if (window == NULL) {
			return;
		}
	}
	window_focus(column != NULL ? column->active : window);
}

void action_focus_column(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = strip_window(server);
	struct tw_column *column = window != NULL ? column_neighbour(window->column, arg->i) : NULL;
	if (column != NULL) {
		window_focus(column->active);
	}
}

void action_focus_edge(struct tw_server *server, const union tw_arg *arg) {
	struct tw_workspace *workspace = server->active;
	if (wl_list_empty(&workspace->columns)) {
		return;
	}
	struct wl_list *link = arg->i < 0 ? workspace->columns.next : workspace->columns.prev;
	struct tw_column *column = wl_container_of(link, column, link);
	window_focus(column->active);
}

void action_focus_window(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = strip_window(server);
	if (window == NULL) {
		return;
	}
	struct tw_window *sibling = window_sibling(window, arg->i);
	window_focus(sibling != NULL ? sibling : window);
}

/* Looking for the window raise-or-spawn goes to. Pressing the key again goes
 * on to the next of a program's windows. */
struct raise_scan {
	const char *app_id;
	const struct tw_window *focused;
	struct tw_window *first; /* the first window of the program */
	struct tw_window *next;  /* the first after the focused one */
	bool passed;             /* the focused window has been visited */
};

static void raise_visit(struct tw_window *window, void *data) {
	struct raise_scan *scan = data;
	const char *own = window->xdg_toplevel->app_id;
	/* A pinned one is on every workspace: there is nothing to go to. */
	bool pinned = window->floating && window->pin != TW_PIN_NONE;
	if (!pinned && own != NULL && strcmp(own, scan->app_id) == 0) {
		if (scan->first == NULL) {
			scan->first = window;
		}
		if (scan->passed && scan->next == NULL) {
			scan->next = window;
		}
	}
	if (window == scan->focused) {
		scan->passed = true;
	}
}

void action_raise_or_spawn(struct tw_server *server, const union tw_arg *arg) {
	struct raise_scan scan = {.app_id = arg->raise->app_id, .focused = server->focused};
	strip_each_window(server, raise_visit, &scan);
	struct tw_window *target = scan.next != NULL ? scan.next : scan.first;
	if (target == NULL) {
		agent_user_called(server);
		spawn_installed(arg->raise->command);
		return;
	}
	window_focus(target);
}

/* Past either end of the strip the column goes on to the monitor on that
 * side, if there is one, and comes in at the near end of the strip there:
 * moving it back the other way returns it. */
void action_move(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	if (window == NULL) {
		return;
	}
	struct tw_column *neighbour = column_neighbour(window->column, arg->i);
	if (neighbour == NULL) {
		struct tw_output *output = output_beside(server, arg->i);
		struct tw_workspace *to = output != NULL ? output_workspace(output) : NULL;
		if (to == NULL) {
			return;
		}
		struct tw_column *end = NULL;
		if (!wl_list_empty(&to->columns)) {
			end = wl_container_of(arg->i > 0 ? to->columns.next : to->columns.prev, end, link);
		}
		window_carry(server, window, to, end, arg->i > 0, true);
		return;
	}
	wl_list_remove(&window->column->link);
	wl_list_insert(arg->i < 0 ? neighbour->link.prev : &neighbour->link, &window->column->link);
	strip_arrange(server);
}

void action_move_edge(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	if (window == NULL) {
		return;
	}
	struct wl_list *columns = &window->workspace->columns;
	wl_list_remove(&window->column->link);
	wl_list_insert(arg->i < 0 ? columns : columns->prev, &window->column->link);
	strip_arrange(server);
}

void action_move_window(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	struct tw_window *sibling = window != NULL ? window_sibling(window, arg->i) : NULL;
	if (sibling == NULL) {
		return;
	}
	wl_list_remove(&window->link);
	wl_list_insert(arg->i < 0 ? sibling->link.prev : &sibling->link, &window->link);
	strip_arrange(server);
}

void action_consume_or_expel(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	if (window == NULL) {
		return;
	}
	if (!column_single(window->column)) {
		if (!window_expel(window, arg->i)) {
			return;
		}
	} else {
		struct tw_column *neighbour = column_neighbour(window->column, arg->i);
		if (neighbour == NULL) {
			return;
		}
		window_join(window, neighbour);
		neighbour->active = window;
	}
	strip_arrange(server);
}

void action_consume(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	struct tw_column *right = window != NULL ? column_neighbour(window->column, +1) : NULL;
	if (right == NULL) {
		return;
	}
	window_join(column_first(right), window->column);
	strip_arrange(server);
}

void action_expel(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	if (window == NULL || column_single(window->column) || !window_expel(window, +1)) {
		return;
	}
	strip_arrange(server);
}

void action_cycle_width(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	if (window == NULL) {
		return;
	}
	struct tw_column *column = window->column;
	/* Leaving the maximized state lands on the first preset; from a width of
	 * its own, on the first preset wider than it, else the first. */
	if (column->maximized) {
		column->width_idx = 0;
	} else if (column->permille > 0) {
		size_t next = 0;
		while (next < LENGTH(column_widths) && permille(column_widths[next]) <= column->permille) {
			next++;
		}
		column->width_idx = next % LENGTH(column_widths);
	} else {
		column->width_idx = (column->width_idx + 1) % LENGTH(column_widths);
	}
	column->permille = 0;
	column->maximized = false;
	strip_arrange(server);
}

void action_maximize(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	if (window == NULL) {
		return;
	}
	window->column->maximized = !window->column->maximized;
	strip_arrange(server);
}

/* One step wider (arg.i > 0) or narrower, from wherever the width is now:
 * a preset, the whole output or an earlier step. */
void action_resize_width(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	if (window == NULL || window->fullscreen) {
		return;
	}
	struct tw_column *column = window->column;
	column->permille = tw_width_step(column_permille(column), permille(resize_step), arg->i);
	column->maximized = false;
	strip_arrange(server);
}

/* The focused column takes the room the other columns fully in view leave:
 * beside one half-width column, the other half. Nothing else changes, so a
 * column that is further off stays where it is, out of view. */
void action_expand_width(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	struct wlr_box area, full;
	if (window == NULL || window->fullscreen ||
			!workspace_boxes(window->workspace, &area, &full)) {
		return;
	}
	struct tw_workspace *workspace = window->workspace;
	size_t count = (size_t)wl_list_length(&workspace->columns), index = 0, i = 0;
	int *widths = malloc(count * sizeof(*widths));
	if (widths == NULL) {
		return;
	}
	struct tw_column *column;
	wl_list_for_each(column, &workspace->columns, link) {
		widths[i] = column_width(column, &area);
		if (column == window->column) {
			index = i;
		}
		i++;
	}
	window->column->permille = tw_width_fill(area.width, gap, workspace->view_x, widths,
		count, index);
	window->column->maximized = false;
	free(widths);
	strip_arrange(server);
}

/* Scrolls the strip to put the focused column in the middle of the output, as
 * far as the strip allows: the first and the last column of a strip longer
 * than the output stay against its edge. Again, and the strip goes back to
 * showing the column by the smallest scroll. */
void action_center_column(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	struct wlr_box area, full;
	if (window == NULL || window->fullscreen ||
			!workspace_boxes(window->workspace, &area, &full)) {
		return;
	}
	struct tw_workspace *workspace = window->workspace;
	int x = gap, column_x = 0, column_w = 0;
	struct tw_column *column;
	wl_list_for_each(column, &workspace->columns, link) {
		int width = column_width(column, &area);
		if (column == window->column) {
			column_x = x;
			column_w = width;
		}
		x += width + gap;
	}
	int centred = tw_view_clamp(tw_view_center(area.width, column_x, column_w), area.width, x);
	workspace->view_x = workspace->view_x == centred ? 0 : centred;
	strip_arrange(server);
}

void action_fullscreen(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = focused_tiled(server);
	if (window == NULL) {
		return;
	}
	window_set_fullscreen(window, !window->fullscreen);
	strip_arrange(server);
}

/* Goes to a workspace, on its own monitor; NULL goes nowhere. */
static void workspace_show(struct tw_server *server, struct tw_workspace *workspace) {
	if (workspace == NULL || workspace == server->active ||
			!workspace_activate(server, workspace)) {
		return;
	}
	focus_arrange(server);
}

void strip_show_workspace(struct tw_server *server, const char *monitor, unsigned number) {
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (output->desk != NULL && number >= 1 && number <= TW_SLOTS &&
				strcmp(output->wlr_output->name, monitor) == 0) {
			workspace_show(server, &output->desk->workspaces[number - 1]);
			return;
		}
	}
}

void strip_focus_output(struct tw_server *server, struct tw_output *output) {
	workspace_show(server, output_workspace(output));
}

bool strip_focus_box(struct tw_server *server, struct tw_window **window, struct wlr_box *box) {
	struct tw_workspace *workspace = server->active;
	struct wlr_box area, full;
	if (server->overview_open) {
		/* Follow the overview's own geometry: the cursor follows the
		 * focus onto the card, not onto where the window sits unscaled. */
		struct tw_box cells[TW_WORKSPACES];
		struct tw_output *output = workspace->desk->output;
		if (output == NULL || !overview_cells_for(output, cells, &full)) {
			return false;
		}
		*window = workspace->focused;
		if (*window != NULL && (*window)->overviewed) {
			*box = (*window)->overview_box;
		} else {
			/* A workspace with no windows: its row. */
			const struct tw_box *card = &cells[workspace->desk->shown];
			*box = card->width > 0 ?
				(struct wlr_box){card->x, card->y, card->width, card->height} : full;
		}
		return true;
	}
	if (!workspace_boxes(workspace, &area, &full)) {
		return false;
	}
	*window = workspace->focused;
	if (*window == NULL) {
		*box = area;
		return true;
	}
	/* Where a window comes to rest: its node may be on the way there, the
	 * view gliding or its column sliding. */
	const struct tw_window *at = *window;
	if (at->floating) {
		*box = (struct wlr_box){(int)at->to.x, (int)at->to.y, at->width, at->height};
	} else if (at->fullscreen) {
		*box = (struct wlr_box){full.x + at->column->x - workspace->view_x, full.y,
			full.width, full.height};
	} else {
		*box = (struct wlr_box){area.x + at->column->x - workspace->view_x,
			at->slide_y, at->column->w, at->slide_h};
	}
	return true;
}

/* Sends the focused column (or the focused dialog) to another workspace and
 * follows it there. */
static void workspace_take_column(struct tw_server *server, struct tw_workspace *to) {
	struct tw_window *window = server->active->focused;
	if (window == NULL || to == NULL || to == server->active) {
		return;
	}
	window_carry(server, window, to, NULL, false, true);
}

/* Workspace number `index` (0 for Mod+1) of the focused monitor, or NULL. */
static struct tw_workspace *workspace_numbered(struct tw_server *server, int index) {
	return index >= 0 && index < TW_WORKSPACES ?
		&server->active->desk->workspaces[index] : NULL;
}

/* The workspace before (direction < 0) or after the one at `index` on a desk,
 * or NULL past the first or the last. */
static struct tw_workspace *desk_step(struct tw_desk *desk, int index, int direction) {
	int to = index + (direction < 0 ? -1 : +1);
	return to >= 0 && to < TW_WORKSPACES ? &desk->workspaces[to] : NULL;
}

/* The previous (direction < 0) or next workspace of the focused monitor, or
 * NULL past the first or the last. */
static struct tw_workspace *workspace_relative(struct tw_server *server, int direction) {
	if (workspace_index(server->active) == TW_SCRATCH) {
		return NULL;
	}
	return desk_step(server->active->desk, (int)workspace_index(server->active),
		direction);
}

/* The workspace in a direction (enum wlr_direction): the one on the monitor
 * on that side if there is such a monitor, otherwise the previous (up, left)
 * or next (down, right) workspace of this one. NULL if there is none. */
static struct tw_workspace *workspace_toward(struct tw_server *server, int direction) {
	struct tw_output *output = output_adjacent(output_focused(server), direction);
	if (output != NULL) {
		return output_workspace(output);
	}
	bool back = direction == WLR_DIRECTION_UP || direction == WLR_DIRECTION_LEFT;
	return workspace_relative(server, back ? -1 : +1);
}

void action_workspace_toward(struct tw_server *server, const union tw_arg *arg) {
	workspace_show(server, workspace_toward(server, arg->i));
}

void action_move_to_workspace_toward(struct tw_server *server, const union tw_arg *arg) {
	workspace_take_column(server, workspace_toward(server, arg->i));
}

void action_workspace(struct tw_server *server, const union tw_arg *arg) {
	workspace_show(server, workspace_numbered(server, arg->i));
}

void action_workspace_relative(struct tw_server *server, const union tw_arg *arg) {
	workspace_show(server, workspace_relative(server, arg->i));
}

void action_move_to_workspace(struct tw_server *server, const union tw_arg *arg) {
	workspace_take_column(server, workspace_numbered(server, arg->i));
}

void action_move_to_workspace_relative(struct tw_server *server, const union tw_arg *arg) {
	workspace_take_column(server, workspace_relative(server, arg->i));
}

/* Back to the workspace this monitor showed before this one. */
void action_workspace_previous(struct tw_server *server, const union tw_arg *arg) {
	struct tw_desk *desk = server->active->desk;
	workspace_show(server, &desk->workspaces[desk->previous]);
}

/* Back to the window that had the focus before this one, on whatever
 * workspace or monitor it is. */
void action_focus_previous(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = server->previous;
	if (window != NULL && window->workspace != NULL) {
		window_focus(window);
	}
}

static void urgent_visit(struct tw_window *window, void *data) {
	struct tw_window **latest = data;
	if (window->urgent > (*latest != NULL ? (*latest)->urgent : 0)) {
		*latest = window;
	}
}

void action_focus_urgent(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = NULL;
	strip_each_window(server, urgent_visit, &window);
	if (window != NULL) {
		window_focus(window);
	}
}

/* The scratchpad: a tenth workspace of each monitor that is not in the
 * numbering or the overview. The key shows it in place of the workspace there
 * and, pressed again, goes back. It is an ordinary strip, so a window opened
 * in it, or a program a rule sends there, is a column of it. */
void action_scratchpad(struct tw_server *server, const union tw_arg *arg) {
	struct tw_desk *desk = server->active->desk;
	workspace_show(server, &desk->workspaces[desk->shown == TW_SCRATCH ?
		desk->previous : TW_SCRATCH]);
}

/* Puts the focused column (or dialog) away in the scratchpad and leaves the
 * focus where it was; from the scratchpad it goes back to the workspace the
 * scratchpad was opened from, and the focus goes with it. */
void action_scratchpad_move(struct tw_server *server, const union tw_arg *arg) {
	struct tw_workspace *from = server->active;
	struct tw_window *window = from->focused;
	if (window == NULL) {
		return;
	}
	struct tw_desk *desk = from->desk;
	bool leaving = workspace_index(from) == TW_SCRATCH;
	window_carry(server, window, &desk->workspaces[leaving ? desk->previous : TW_SCRATCH],
		NULL, false, leaving);
}

/* --- Overview actions ------------------------------------------------------- */

static void overview_drag_shift(struct tw_window *window, int dx, int dy) {
	struct wlr_box box = window->overview_box;
	box.x += dx;
	box.y += dy;
	window_scale(window, &box, window->overview_zoom);
}

void overview_press_cancel(struct tw_server *server) {
	server->overview_pressed = false;
	server->overview_press_window = NULL;
}

static void overview_drag_update(struct tw_server *server);

static void overview_drag_begin(struct tw_server *server) {
	struct tw_window *window = server->overview_press_window;
	if (window == NULL || !window->overviewed || window->workspace == NULL) {
		return;
	}
	server->overview_drag = window;
	/* The press is the drag's now: its release must not also click. */
	server->overview_pressed = false;
	server->overview_drag_last_x = (int)lround(server->overview_press_x);
	server->overview_drag_last_y = (int)lround(server->overview_press_y);

	/* A frozen card is woken to be carried, and what is carried is drawn
	 * above the other cards. A column goes together, as Mod and the mouse
	 * carry it outside the overview. */
	if (window->floating) {
		window_show_overview(window, true, true);
		window_overview_raise(window, true);
	} else {
		struct tw_window *member;
		wl_list_for_each(member, &window->column->windows, link) {
			window_show_overview(member, true, true);
			window_overview_raise(member, true);
		}
	}
	overview_drag_update(server);
	cursor_set_name(server, "grabbing");
}

static void overview_drag_update(struct tw_server *server) {
	if (server->overview_drag == NULL) {
		return;
	}
	int x = (int)lround(server->cursor->x);
	int y = (int)lround(server->cursor->y);
	int dx = x - server->overview_drag_last_x;
	int dy = y - server->overview_drag_last_y;
	if (dx == 0 && dy == 0) {
		return;
	}
	server->overview_drag_last_x = x;
	server->overview_drag_last_y = y;
	struct tw_window *window = server->overview_drag;
	if (window->floating) {
		overview_drag_shift(window, dx, dy);
	} else {
		struct tw_window *member;
		wl_list_for_each(member, &window->column->windows, link) {
			overview_drag_shift(member, dx, dy);
		}
	}
	overview_mark(server);
}

static bool box_contains_window(const struct tw_window *window, double lx, double ly) {
	const struct wlr_box *box = &window->overview_box;
	return window->overviewed && lx >= box->x && lx < box->x + box->width &&
		ly >= box->y && ly < box->y + box->height;
}

static int overview_workspace_at(struct tw_output *output, double lx, double ly) {
	struct tw_box cells[TW_WORKSPACES];
	struct wlr_box full;
	if (!overview_cells_for(output, cells, &full)) {
		return -1;
	}
	if (lx < full.x || lx >= full.x + full.width ||
			ly < full.y || ly >= full.y + full.height) {
		return -1;
	}
	return tw_overview_card_at(cells, TW_WORKSPACES, (int)floor(lx), (int)floor(ly));
}

static struct tw_window *overview_window_at(struct tw_workspace *workspace,
		double lx, double ly) {
	struct tw_window *window;
	/* Dialogs first: they are above the strip. A window being carried is
	 * drawn at the pointer and is not what is under it. */
	wl_list_for_each(window, &workspace->floating, link) {
		if (box_contains_window(window, lx, ly) && !overview_drags(window->server, window)) {
			return window;
		}
	}
	struct tw_column *column;
	wl_list_for_each(column, &workspace->columns, link) {
		wl_list_for_each(window, &column->windows, link) {
			if (box_contains_window(window, lx, ly) && !overview_drags(window->server, window)) {
				return window;
			}
		}
	}
	return NULL;
}

struct overview_hit {
	struct tw_output *output;
	struct tw_workspace *workspace;
	struct tw_window *window;
};

static struct overview_hit overview_hit(struct tw_server *server, double x, double y) {
	struct tw_output *output = output_at(server, x, y);
	struct overview_hit hit = {.output = output};
	if (output != NULL && output->desk != NULL) {
		int index = overview_workspace_at(output, x, y);
		if (index >= 0) {
			hit.workspace = &output->desk->workspaces[index];
			hit.window = overview_window_at(hit.workspace, x, y);
		}
	}
	return hit;
}

void overview_press(struct tw_server *server, double x, double y) {
	server->overview_pressed = true;
	server->overview_press_x = x;
	server->overview_press_y = y;
	server->overview_press_window = overview_hit(server, x, y).window;
}

void overview_motion(struct tw_server *server) {
	if (server->overview_drag != NULL) {
		overview_drag_update(server);
	} else if (server->overview_pressed && server->overview_press_window != NULL) {
		double dx = server->cursor->x - server->overview_press_x;
		double dy = server->cursor->y - server->overview_press_y;
		if (dx * dx + dy * dy >= overview_drag_threshold * overview_drag_threshold) {
			overview_drag_begin(server);
		}
	}
}

void overview_drag_end(struct tw_server *server, double lx, double ly) {
	if (server->overview_drag == NULL) {
		return;
	}
	struct tw_window *window = server->overview_drag;
	struct overview_hit hit = overview_hit(server, lx, ly);
	struct tw_workspace *to = hit.workspace;
	/* Beside the column under the pointer, on the side its middle is on; in
	 * a gap between columns or past the last, beside the nearest one. The
	 * carried column is drawn at the pointer, so it is never the one under
	 * it, and its own place, between its neighbours, drops where it was. */
	struct tw_window *under = hit.window;
	struct tw_column *beside = NULL;
	bool before = false;
	if (to != NULL && !window->floating) {
		if (under != NULL && !under->floating && under->workspace == to) {
			beside = under->column;
			before = lx < under->overview_box.x + under->overview_box.width / 2.0;
		} else if (under == NULL) {
			double best = 0;
			struct tw_column *column;
			wl_list_for_each(column, &to->columns, link) {
				struct tw_window *first = wl_container_of(column->windows.next, first, link);
				if (!first->overviewed || overview_drags(server, first)) {
					continue;
				}
				double middle = first->overview_box.x + first->overview_box.width / 2.0;
				if (beside == NULL || fabs(lx - middle) < best) {
					beside = column;
					best = fabs(lx - middle);
					before = lx < middle;
				}
			}
		}
	}
	bool move = to != NULL;
	if (move && window->workspace == to && beside == NULL) {
		move = false;
	}
	if (move && window->column != NULL && beside == window->column) {
		move = false;
	}

	overview_drag_reset(server);
	if (move) {
		/* The same carry as outside the overview: it focuses what was
		 * dropped, shows its workspace, and arranges. The overview stays
		 * open. */
		window_carry(server, window, to, beside, before, true);
	} else {
			strip_arrange(server);
	}
}

void overview_drag_cancel(struct tw_server *server) {
	if (server->overview_drag == NULL) {
		return;
	}
	overview_drag_reset(server);
	strip_arrange(server);
}

/* Notes what each monitor shows as the overview opens, for Escape. */
static void overview_remember(struct tw_desk *desk) {
	desk->overview_shown = desk->shown;
	desk->overview_previous = desk->previous;
	desk->overview_view_x = desk->workspaces[desk->shown].view_x;
}

/* Back to what was there when the overview opened. */
static void overview_go_back(struct tw_server *server) {
	struct tw_desk *desk;
	wl_list_for_each(desk, &server->desks, link) {
		if (desk->output == NULL) {
			continue;
		}
		desk->shown = desk->overview_shown;
		desk->previous = desk->overview_previous;
		struct tw_workspace *workspace = &desk->workspaces[desk->shown];
		workspace->view_x = desk->overview_view_x;
		workspace->view_pos = workspace->view_x;
		workspace->view_velocity = 0;
	}
	struct tw_desk *to = server->overview_return_desk;
	/* With its monitor gone, the one the focus fell to, at what that shows
	 * again now. */
	struct tw_desk *at = to->output != NULL ? to : server->active->desk;
	server->active = &at->workspaces[at->shown];
	/* The window itself, wherever it has been moved to; one put away in the
	 * scratchpad meanwhile stays there. */
	struct tw_window *window = server->overview_return_window;
	if (window != NULL && (workspace_index(window->workspace) != TW_SCRATCH ||
			to->overview_shown == TW_SCRATCH)) {
		focus_only(window);
	}
}

static void overview_close(struct tw_server *server, bool back) {
	if (!server->overview_open) {
		return;
	}
	server->overview_open = false;
	overview_drag_reset(server);
	overview_press_cancel(server);
	server->overview_scroll_sum[0] = server->overview_scroll_sum[1] = 0;
	struct tw_window *window;
	wl_list_for_each(window, &server->scaled, overview_link) {
		window_uncard(window);
	}
	overview_outline_destroy(server);
	if (back) {
		overview_go_back(server);
	}
	server->overview_return_window = NULL;
	focus_arrange(server);
	wlr_log(WLR_DEBUG, "overview closed");
}

void strip_overview_close(struct tw_server *server) {
	overview_close(server, false);
}

void action_overview_cancel(struct tw_server *server, const union tw_arg *arg) {
	if (!server->locked) {
		overview_close(server, true);
	}
}

void action_overview(struct tw_server *server, const union tw_arg *arg) {
	if (server->locked) {
		return;
	}
	if (server->overview_open) {
		strip_overview_close(server);
		return;
	}
	if (server->blanked || server->moving ||
			server->seat->pointer_state.button_count > 0 ||
			server->seat->drag != NULL) {
		return;
	}

	server->overview_return_desk = server->active->desk;
	server->overview_return_window = server->active->focused;
	/* The cards show the settled view, and the windows set off for them from
	 * wherever a glide has got them to. */
	struct tw_desk *desk;
	wl_list_for_each(desk, &server->desks, link) {
		if (desk->output == NULL) {
			continue;
		}
		overview_remember(desk);
		if (desk->shown == TW_SCRATCH) {
			/* The overview has no card for the scratchpad: leave it. */
			desk_show(desk, desk->previous);
			if (server->active->desk == desk) {
				server->active = &desk->workspaces[desk->shown];
			}
		}
		struct tw_workspace *workspace = &desk->workspaces[desk->shown];
		workspace->view_pos = workspace->view_x;
		workspace->view_velocity = 0;
	}
	server->overview_open = true;
	overview_press_cancel(server);
	server->overview_scroll_sum[0] = server->overview_scroll_sum[1] = 0;
	focus_arrange(server);
	wlr_log(WLR_DEBUG, "overview open");
}

/* In the row of `workspace`, the column nearest across to `from`: its top
 * window going down (direction > 0), its bottom one going up. NULL if it has
 * no columns. */
static struct tw_window *row_nearest(struct tw_workspace *workspace,
		const struct tw_window *from, int direction) {
	int middle = from->overview_box.x + from->overview_box.width / 2;
	struct tw_window *nearest = NULL;
	int best = 0;
	struct tw_column *column;
	wl_list_for_each(column, &workspace->columns, link) {
		struct wl_list *end = direction > 0 ? column->windows.next : column->windows.prev;
		struct tw_window *window = wl_container_of(end, window, link);
		int away = abs(window->overview_box.x + window->overview_box.width / 2 - middle);
		if (nearest == NULL || away < best) {
			nearest = window;
			best = away;
		}
	}
	return nearest;
}

void action_focus_window_or_workspace(struct tw_server *server, const union tw_arg *arg) {
	struct tw_window *window = strip_window(server);
	struct tw_window *to = window != NULL ? window_sibling(window, arg->i) : NULL;
	if (to == NULL) {
		/* The next row there is to see: a workspace with windows. */
		struct tw_desk *desk = server->active->desk;
		struct tw_workspace *row = server->active;
		do {
			row = desk_step(desk, (int)workspace_index(row), arg->i);
		} while (row != NULL && wl_list_empty(&row->columns) &&
			wl_list_empty(&row->floating));
		if (row == NULL) {
			return;
		}
		to = window != NULL ? row_nearest(row, window, arg->i) : NULL;
		if (to == NULL) {
			workspace_show(server, row);
			return;
		}
	}
	window_focus(to);
}

static void overview_select(struct overview_hit hit) {
	if (hit.window != NULL) {
		focus_only(hit.window);
	} else {
		workspace_show(hit.output->server, hit.workspace);
	}
}

bool overview_focus_under(struct tw_server *server, double lx, double ly) {
	struct overview_hit hit = overview_hit(server, lx, ly);
	if (hit.workspace == NULL) {
		return false;
	}
	overview_select(hit);
	strip_arrange(server);
	return true;
}

void overview_click(struct tw_server *server, double lx, double ly) {
	struct overview_hit hit = overview_hit(server, lx, ly);
	if (hit.workspace != NULL) {
		overview_select(hit);
	} else if (hit.output != NULL) {
		/* The backdrop: focus that monitor, stay open. */
		strip_focus_output(server, hit.output);
		return;
	}
	strip_overview_close(server);
}

void overview_scroll_workspace(struct tw_server *server, struct tw_output *output,
		int direction) {
	if (output == NULL || output->desk == NULL) {
		return;
	}
	if (output == output_focused(server)) {
		union tw_arg arg = {.i = direction};
		action_workspace_relative(server, &arg);
		return;
	}
	struct tw_workspace *to = desk_step(output->desk, (int)output->desk->shown,
		direction);
	if (to == NULL) {
		return;
	}
	/* Another monitor's cards move without taking the keyboard focus,
	 * as niri's focus-workspace-under-mouse does. */
	desk_show(output->desk, workspace_index(to));
	strip_arrange(server);
}

void overview_scroll_column(struct tw_server *server, struct tw_output *output,
		int direction) {
	if (output == NULL) {
		return;
	}
	if (output != output_focused(server)) {
		strip_focus_output(server, output);
	}
	union tw_arg arg = {.i = direction};
	action_focus_column(server, &arg);
}

/* --- Monitors ----------------------------------------------------------------- */

static void desk_init(struct tw_desk *desk, char *name) {
	desk->name = name;
	for (size_t i = 0; i < TW_SLOTS; i++) {
		desk->workspaces[i].desk = desk;
		wl_list_init(&desk->workspaces[i].columns);
		wl_list_init(&desk->workspaces[i].floating);
	}
}

static struct tw_desk *desk_find(struct tw_server *server, const char *name) {
	struct tw_desk *desk;
	wl_list_for_each(desk, &server->desks, link) {
		if (desk->name != NULL && strcmp(desk->name, name) == 0) {
			return desk;
		}
	}
	return NULL;
}

/* The name a monitor's desk goes by: "<make> <model> <serial>", which is the
 * same at any connector and on any machine, else the connector. A second
 * monitor alike to one in use, with no serial to tell them apart, goes by
 * its connector. NULL if out of memory. */
static char *desk_name(struct tw_server *server, const struct wlr_output *output) {
	char *name = NULL;
	if (output->make != NULL && output->model != NULL &&
			output->make[0] != '\0' && output->model[0] != '\0') {
		bool serial = output->serial != NULL && output->serial[0] != '\0';
		if (asprintf(&name, "%s %s%s%s", output->make, output->model,
				serial ? " " : "", serial ? output->serial : "") < 0) {
			name = NULL;
		}
	}
	struct tw_desk *twin = name != NULL ? desk_find(server, name) : NULL;
	if (name == NULL || (twin != NULL && twin->output != NULL)) {
		free(name);
		name = strdup(output->name);
	}
	return name;
}

static bool desk_has_windows(const struct tw_desk *desk) {
	for (size_t i = 0; i < TW_SLOTS; i++) {
		if (!wl_list_empty(&desk->workspaces[i].columns) ||
				!wl_list_empty(&desk->workspaces[i].floating)) {
			return true;
		}
	}
	return false;
}

/*
 * Puts everything on `from` at the end of `to`: the strip after its columns,
 * the dialogs in front of its own. Each window remembers the monitor it came
 * from, unless it already remembers an earlier one; the spare is not one to
 * go back to.
 */
static void workspace_merge(struct tw_workspace *from, struct tw_workspace *to) {
	struct tw_desk *home = from->desk->name != NULL ? from->desk : NULL;
	struct tw_column *column;
	struct tw_window *window;
	wl_list_for_each(column, &from->columns, link) {
		column->workspace = to;
		column->placed = false; /* opens there */
		wl_list_for_each(window, &column->windows, link) {
			workspace_join(window, to);
			window->home = window->home != NULL ? window->home : home;
		}
	}
	wl_list_for_each(window, &from->floating, link) {
		workspace_join(window, to);
		window->home = window->home != NULL ? window->home : home;
	}
	wl_list_insert_list(to->columns.prev, &from->columns);
	wl_list_init(&from->columns);
	wl_list_insert_list(&to->floating, &from->floating);
	wl_list_init(&from->floating);
	if (to->tiled == NULL) {
		to->tiled = from->tiled;
	}
	if (to->focused == NULL) {
		to->focused = from->focused;
	}
	from->tiled = from->focused = NULL;
	/* The dialogs that came are listed first: the focused one stays first,
	 * and on top of them. */
	if (to->focused != NULL && to->focused->floating) {
		wl_list_remove(&to->focused->link);
		floating_push(to, to->focused);
	}
	from->view_x = 0;
	from->view_pos = from->view_velocity = 0;
	from->swiping = false;
}

/*
 * The monitors that went away have been waited for long enough: their
 * windows go to the same-numbered workspaces of the focused monitor. If the
 * focus fell from one of them and has stayed where it fell, what was in view
 * there comes into view here, with its focused window.
 */
static void desks_merge(struct tw_server *server) {
	struct tw_desk *to = server->active->desk;
	if (to->output == NULL) {
		return;
	}
	struct tw_workspace *bring = NULL;
	struct tw_window *bring_window = NULL;
	struct tw_desk *desk;
	wl_list_for_each(desk, &server->desks, link) {
		if (desk->output != NULL || !desk_has_windows(desk)) {
			continue;
		}
		if (desk->focus_fell != NULL && desk->focus_fell == server->active) {
			bring = &to->workspaces[desk->shown];
			bring_window = desk->workspaces[desk->shown].focused;
		}
		desk->focus_fell = NULL;
		wlr_log(WLR_DEBUG, "desk %s: its monitor is still gone, its windows go to %s",
			desk->name != NULL ? desk->name : "(spare)", to->name);
		for (size_t i = 0; i < TW_SLOTS; i++) {
			workspace_merge(&desk->workspaces[i], &to->workspaces[i]);
		}
	}
	if (bring_window != NULL) {
		focus_only(bring_window);
	} else if (bring != NULL) {
		workspace_activate(server, bring);
	}
	focus_arrange(server);
}

/* Arms the wait for monitors that went away, or disarms it: it runs only
 * while the screens are on, a monitor is here and one that is not left
 * windows behind. */
static void desks_wait(struct tw_server *server) {
	bool due = !server->blanked && server->active->desk->output != NULL;
	if (due) {
		due = false;
		struct tw_desk *desk;
		wl_list_for_each(desk, &server->desks, link) {
			if (desk->output == NULL && desk_has_windows(desk)) {
				due = true;
				break;
			}
		}
	}
	if (!due || server->desk_timer == NULL || server->monitor_wait_ms <= 0) {
		if (server->desk_timer_armed) {
			wl_event_source_timer_update(server->desk_timer, 0);
			server->desk_timer_armed = false;
		}
		if (due) {
			desks_merge(server);
		}
		return;
	}
	if (!server->desk_timer_armed) {
		wl_event_source_timer_update(server->desk_timer, server->monitor_wait_ms);
		server->desk_timer_armed = true;
	}
}

static int handle_desk_timer(void *data) {
	struct tw_server *server = data;
	server->desk_timer_armed = false;
	desks_merge(server);
	return 0;
}

/* A window that went to another monitor with the rest of its own goes back,
 * into a column of its own at the end of the strip. */
static void window_return(struct tw_window *window, struct tw_workspace *to) {
	if (window->floating) {
		window_remove(window);
		workspace_join(window, to);
		floating_push(to, window);
	} else {
		struct tw_column *column = column_new(to, to->columns.prev);
		if (column == NULL) {
			return;
		}
		column_copy_width(column, window->column);
		window_remove(window);
		column_insert(column, window, &column->windows);
		column->active = window;
		if (to->tiled == NULL) {
			to->tiled = window;
		}
	}
	window->home = NULL;
	/* Never one that is pinned: only the pointer gives it the focus. */
	if (to->focused == NULL && !(window->floating && window->pin != TW_PIN_NONE)) {
		to->focused = window;
	}
}

/* Brings back to `to` the windows of `from` that belong to to's monitor: a
 * column of them whole, one shared with other windows one by one. */
static void workspace_return(struct tw_workspace *from, struct tw_workspace *to) {
	struct tw_desk *home = to->desk;
	/* Before taking windows away passes the attention on to others. */
	struct tw_window *tiled = from->tiled, *focused = from->focused;
	struct tw_column *column, *next_column;
	struct tw_window *window, *next;
	wl_list_for_each_safe(column, next_column, &from->columns, link) {
		size_t count = 0, homed = 0;
		wl_list_for_each(window, &column->windows, link) {
			count++;
			homed += window->home == home;
		}
		if (homed == 0) {
			continue;
		}
		if (homed < count) {
			/* The column stays: some of it is not going. */
			wl_list_for_each_safe(window, next, &column->windows, link) {
				if (window->home == home) {
					window_return(window, to);
				}
			}
			continue;
		}
		column_unlink(column);
		column_link(column, to, to->columns.prev);
		if (to->tiled == NULL) {
			to->tiled = column->active;
		}
		if (to->focused == NULL) {
			to->focused = column->active;
		}
	}
	/* From the bottom up, to be stacked as they were. */
	wl_list_for_each_reverse_safe(window, next, &from->floating, link) {
		if (window->home == home) {
			window_return(window, to);
		}
	}
	/* What had the attention among them keeps it: the column the keys act on
	 * and the window to be focused. */
	if (tiled != NULL && tiled->workspace == to && !tiled->floating) {
		to->tiled = tiled;
		tiled->column->active = tiled;
	}
	if (focused != NULL && focused->workspace == to) {
		to->focused = focused;
	}
}

void strip_output_enter(struct tw_output *output) {
	struct tw_server *server = output->server;
	char *name = desk_name(server, output->wlr_output);
	struct tw_desk *desk = name != NULL ? desk_find(server, name) : NULL;
	if (desk != NULL) {
		free(name);
	} else if (name != NULL && (desk = calloc(1, sizeof(*desk))) != NULL) {
		desk_init(desk, name);
		wl_list_insert(server->desks.prev, &desk->link);
	} else {
		free(name);
		wlr_log(WLR_ERROR, "out of memory, output %s shows nothing", output->wlr_output->name);
		return;
	}
	desk->output = output;
	output->desk = desk;
	/* The overview has no card for the scratchpad: a monitor that left
	 * showing it comes back to the workspace under it. */
	if (server->overview_open && desk->shown == TW_SCRATCH) {
		desk_show(desk, desk->previous);
		if (server->active == &desk->workspaces[TW_SCRATCH]) {
			server->active = &desk->workspaces[desk->shown];
		}
	}
	if (server->overview_open) {
		overview_remember(desk); /* what Escape leaves it showing */
	}

	/* The focused window goes along if it is one coming back. */
	struct tw_window *focused = server->active->focused;
	struct tw_desk *desk_other;
	wl_list_for_each(desk_other, &server->desks, link) {
		if (desk_other != desk) {
			for (size_t i = 0; i < TW_SLOTS; i++) {
				workspace_return(&desk_other->workspaces[i], &desk->workspaces[i]);
			}
		}
	}
	if (focused != NULL && focused->workspace->desk == desk) {
		focus_only(focused);
	} else if (server->active->desk->output == NULL) {
		/* The first monitor here: the focus falls to it, as from a monitor
		 * that leaves while another stays (one swapped for another in one
		 * go). */
		server->active->desk->focus_fell = output_workspace(output);
		server->active = output_workspace(output);
	} else if (desk->focus_fell != NULL && desk->focus_fell == server->active) {
		/* The one the focus fell from, back before it moved on. */
		server->active = output_workspace(output);
	}
	desk->focus_fell = NULL;
	wlr_log(WLR_DEBUG, "output %s: desk %s, workspace %zu", output->wlr_output->name,
		desk->name, desk->shown + 1);
	focus_update(server);
	desks_wait(server);
}

void strip_output_leave(struct tw_output *output) {
	struct tw_server *server = output->server;
	struct tw_desk *desk = output->desk;
	if (desk == NULL) {
		return;
	}
	desk->output = NULL;
	output->desk = NULL;
	output->animating = false;
	motion_end(desk);
	desk->drawn = false;
	/* The overview's dim, which is placed where this monitor was: another
	 * may move there. Nor would a fade that was under way ever end. */
	overview_backdrop_clear(output);
	if (server->active->desk == desk) {
		struct tw_output *heir = output_oldest(server, output);
		struct tw_workspace *to = heir != NULL ? output_workspace(heir) : NULL;
		if (to != NULL) {
			server->active = to;
			desk->focus_fell = to;
		}
	}
	wlr_log(WLR_DEBUG, "output %s: desk %s out of sight", output->wlr_output->name, desk->name);
	focus_update(server);
	desks_wait(server);
}

void strip_screens_changed(struct tw_server *server) {
	desks_wait(server);
}

void strip_init(struct tw_server *server) {
	wl_list_init(&server->desks);
	wl_list_init(&server->scaled);
	desk_init(&server->spare, NULL);
	wl_list_insert(&server->desks, &server->spare.link);
	server->active = &server->spare.workspaces[0];
	/* Never armed until a monitor goes away with windows on it. */
	server->desk_timer = wl_event_loop_add_timer(server->loop, handle_desk_timer, server);
}

void strip_finish(struct tw_server *server) {
	if (server->desk_timer != NULL) {
		wl_event_source_remove(server->desk_timer);
		server->desk_timer = NULL;
	}
	struct tw_desk *desk, *tmp;
	wl_list_for_each_safe(desk, tmp, &server->desks, link) {
		wl_list_remove(&desk->link);
		if (desk != &server->spare) {
			free(desk->name);
			free(desk);
		}
	}
}

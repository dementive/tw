#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#include "color-management-v1-client-protocol.h"
#include "config.h"
#include "say.h"
#include "single-pixel-buffer-v1-client-protocol.h"
#include "veil.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

enum {
	piece_shade = 0, /* four, around what is taken */
	piece_line = 4,  /* four, around that */
	piece_rim = 8,   /* the handles: eight squares, and a smaller one on each */
	piece_core = 16,
	pieces = 24,
	handle_size = 9,
	margin = 10, /* of the word and the bar, from what they are beside */
};

const struct veil_words *veil_words;
bool veil_closed;

/* A single colour, stretched over a rectangle. */
struct piece {
	struct wl_surface *wl;
	struct wl_subsurface *sub;
	struct wp_viewport *viewport;
	struct pick_box box; /* where it is; 0 wide: not shown */
};

/* A word or the bar: a small picture. */
struct words {
	struct wl_surface *wl;
	struct wl_subsurface *sub;
	struct wp_viewport *viewport;
	struct wl_buffer *buffer;
	struct pick_box box; /* 0 wide: not shown */
};

struct veil {
	struct screen *screen;
	bool live;
	void (*look)(struct veil *veil, struct veil_look *look);
	struct wl_surface *wl;
	struct zwlr_layer_surface_v1 *layer;
	struct wp_viewport *viewport;
	struct wp_color_management_surface_v1 *colors; /* of a picture that is not ordinary; else NULL */
	int width, height; /* logical; 0: not configured yet */
	int px_width, px_height;
	struct piece pieces[pieces];
	struct words word, bar;
	struct veil_look now; /* as last shown */
	struct wl_callback *frame; /* the last change is not on the screen yet */
	bool dirty, shown;
};

static struct wl_buffer *color_buffer(uint32_t color) {
	uint32_t alpha = color >> 24;
	uint32_t parts[3];
	for (int i = 0; i < 3; i++) {
		parts[i] = (uint32_t)((uint64_t)(color >> (16 - 8 * i) & 0xff) * alpha * UINT32_MAX /
			(255 * 255));
	}
	return wp_single_pixel_buffer_manager_v1_create_u32_rgba_buffer(pixels, parts[0], parts[1],
		parts[2], (uint32_t)((uint64_t)alpha * UINT32_MAX / 255));
}

/* True if it is not where it was. */
static bool piece_put(struct piece *piece, struct wl_buffer *color, struct pick_box box) {
	if (box.width <= 0 || box.height <= 0) {
		box = (struct pick_box){0};
	}
	if (piece->wl == NULL || memcmp(&box, &piece->box, sizeof(box)) == 0) {
		return false;
	}
	if (box.width == 0) {
		wl_surface_attach(piece->wl, NULL, 0, 0);
	} else {
		if (piece->box.width == 0) {
			wl_surface_attach(piece->wl, color, 0, 0);
			wl_surface_damage_buffer(piece->wl, 0, 0, INT32_MAX, INT32_MAX);
		}
		wp_viewport_set_destination(piece->viewport, box.width, box.height);
		wl_subsurface_set_position(piece->sub, box.x, box.y);
	}
	piece->box = box;
	wl_surface_commit(piece->wl);
	return true;
}

/* Shows the picture, if it is a new one, at a place. It is let go of when the
 * next takes its place. */
static bool words_put(struct words *words, struct wl_buffer *buffer, struct pick_box box) {
	if (words->wl == NULL || (buffer == NULL && memcmp(&box, &words->box, sizeof(box)) == 0)) {
		return false;
	}
	if (box.width == 0) {
		wl_surface_attach(words->wl, NULL, 0, 0);
	} else {
		if (buffer != NULL) {
			wl_surface_attach(words->wl, buffer, 0, 0);
			wl_surface_damage_buffer(words->wl, 0, 0, INT32_MAX, INT32_MAX);
			wp_viewport_set_destination(words->viewport, box.width, box.height);
		}
		wl_subsurface_set_position(words->sub, box.x, box.y);
	}
	wl_surface_commit(words->wl);
	if ((buffer != NULL || box.width == 0) && words->buffer != NULL) {
		wl_buffer_destroy(words->buffer);
		words->buffer = NULL;
	}
	words->buffer = buffer != NULL ? buffer : words->buffer;
	words->box = box;
	return true;
}

static int between(int value, int least, int most) {
	return value > most ? most > least ? most : least : value < least ? least : value;
}

/* The word: above what is taken, else inside it, at its left. */
static struct pick_box word_place(const struct veil *veil, struct pick_box box, int width,
		int height) {
	if (box.width == 0) {
		return (struct pick_box){(veil->width - width) / 2, margin, width, height};
	}
	int y = box.y - height - margin / 2;
	bool inside = y < 0;
	if (inside && veil->live) {
		/* Never over what is being taken as it is: below it, or beside. */
		int below = box.y + box.height + margin / 2;
		int right = box.x + box.width + margin, left = box.x - width - margin;
		if (below + height <= veil->height) {
			return (struct pick_box){between(box.x, 0, veil->width - width), below, width, height};
		}
		if (right + width <= veil->width || left >= 0) {
			return (struct pick_box){right + width <= veil->width ? right : left,
				(veil->height - height) / 2, width, height};
		}
		return (struct pick_box){0};
	}
	return (struct pick_box){between(inside ? box.x + margin : box.x, 0, veil->width - width),
		inside ? box.y + margin : y, width, height};
}

/* The bar: with nothing taken at the bottom of the screen, else below what is,
 * or above it, or inside it, at its right. */
static struct pick_box bar_place(const struct veil *veil, struct pick_box box, int width,
		int height) {
	if (box.width == 0 || veil->now.bar == 1) {
		return (struct pick_box){between((veil->width - width) / 2, 0, veil->width),
			veil->height - height - margin * 4, width, height};
	}
	int x = between(box.x + box.width - width, margin, veil->width - width - margin);
	int below = box.y + box.height + margin, above = box.y - height - margin;
	int y = below + height + margin <= veil->height ? below :
		above >= margin ? above : box.y + box.height - height - margin * 2;
	return (struct pick_box){x, y, width, height};
}

static void frame_done(void *data, struct wl_callback *callback, uint32_t time) {
	struct veil *veil = data;
	wl_callback_destroy(callback);
	veil->frame = NULL;
	veil->shown = true;
	if (veil->dirty) {
		veil_update(veil);
	}
}

static const struct wl_callback_listener frame_listener = {
	.done = frame_done,
};

/* Moves the shade, the line and the rest to around what would be taken, at most
 * once a frame however fast the mouse reports. */
void veil_update(struct veil *veil) {
	static struct wl_buffer *shade, *line, *core;
	if (veil->frame != NULL || veil->width == 0) {
		veil->dirty = true;
		return;
	}
	veil->dirty = false;
	if (shade == NULL) {
		shade = color_buffer(shade_color);
		line = color_buffer(line_color);
		core = color_buffer(0xffffffff);
	}
	struct veil_look look = {0};
	veil->look(veil, &look);
	int width = veil->width, height = veil->height;
	struct pick_box box = look.box;
	int right = box.x + box.width, bottom = box.y + box.height;
	/* Above, below, left and right; with nothing to take, all is "below". */
	const struct pick_box shades[4] = {
		{0, 0, width, box.y},
		{0, bottom, width, height - bottom},
		{0, box.y, box.x, box.height},
		{right, box.y, width - right, box.height},
	};
	/* The line is outside what is taken, over the shade. */
	int thick = box.width > 0 && look.line ? line_width : 0;
	const struct pick_box lines[4] = {
		{box.x - thick, box.y - thick, box.width + 2 * thick, thick},
		{box.x - thick, bottom, box.width + 2 * thick, thick},
		{box.x - thick, box.y, thick, box.height},
		{right, box.y, thick, box.height},
	};
	bool changed = false;
	for (int i = 0; i < 4; i++) {
		changed |= piece_put(&veil->pieces[piece_shade + i], shade, shades[i]);
		changed |= piece_put(&veil->pieces[piece_line + i], line,
			pick_clip(lines[i], width, height));
	}
	for (int i = 0; i < 8; i++) {
		/* Round the box from the top left; those in the middle of a side
		 * only where there is room for them. */
		int place = i < 4 ? i : i + 1, column = place % 3, row = place / 3;
		bool middle = column == 1 || row == 1;
		bool room = (column != 1 || box.width > handle_size * 5) &&
			(row != 1 || box.height > handle_size * 5);
		struct pick_box rim = {0}, inner = {0};
		if (look.handles && (!middle || room)) {
			int x = column == 0 ? box.x : column == 1 ? box.x + box.width / 2 : right;
			int y = row == 0 ? box.y : row == 1 ? box.y + box.height / 2 : bottom;
			/* All of it on the screen, also at the screen's edge. */
			x = between(x - handle_size / 2, 0, width - handle_size);
			y = between(y - handle_size / 2, 0, height - handle_size);
			rim = (struct pick_box){x, y, handle_size, handle_size};
			inner = (struct pick_box){x + 1, y + 1, handle_size - 2, handle_size - 2};
		}
		changed |= piece_put(&veil->pieces[piece_rim + i], line, rim);
		changed |= piece_put(&veil->pieces[piece_core + i], core, inner);
	}
	if (veil_words != NULL) {
		int scale = veil->px_width * 120 / width;
		struct wl_buffer *fresh = NULL;
		struct pick_box at = veil->word.box;
		if (look.word[0] == '\0') {
			at = (struct pick_box){0};
		} else if (strcmp(look.word, veil->now.word) != 0 || at.width == 0) {
			fresh = veil_words->word(look.word, scale, &at.width, &at.height);
		}
		if (at.width > 0) {
			at = word_place(veil, box, at.width, at.height);
			if (at.width == 0 && fresh != NULL) {
				wl_buffer_destroy(fresh);
				fresh = NULL;
			}
		}
		changed |= words_put(&veil->word, fresh, at);
		fresh = NULL;
		at = veil->bar.box;
		if (look.bar == 0) {
			at = (struct pick_box){0};
		} else if (look.bar != veil->now.bar || look.hover != veil->now.hover || at.width == 0) {
			fresh = veil_words->bar(look.bar, look.hover, scale, &at.width, &at.height);
		}
		veil->now = look;
		if (at.width > 0) {
			at = bar_place(veil, box, at.width, at.height);
		}
		changed |= words_put(&veil->bar, fresh, at);
	}
	veil->now = look;
	if (!changed) {
		return;
	}
	veil->frame = wl_surface_frame(veil->wl);
	wl_callback_add_listener(veil->frame, &frame_listener, veil);
	wl_surface_commit(veil->wl);
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *layer, uint32_t serial,
		uint32_t width, uint32_t height) {
	struct veil *veil = data;
	zwlr_layer_surface_v1_ack_configure(layer, serial);
	bool first = veil->width == 0;
	if (width == 0 || height == 0) {
		return;
	}
	veil->width = (int)width;
	veil->height = (int)height;
	wp_viewport_set_destination(veil->viewport, veil->width, veil->height);
	if (first) {
		wl_surface_attach(veil->wl, veil->live ? color_buffer(0) : veil->screen->grab.buffer, 0, 0);
		wl_surface_damage_buffer(veil->wl, 0, 0, INT32_MAX, INT32_MAX);
		say("%s %s at %dx%d", veil->live ? "over" : "showing", veil->screen->monitor.name, veil->width,
			veil->height);
	}
	veil_update(veil);
	wl_surface_commit(veil->wl); /* the answer, if nothing around it changed */
}

/* Its monitor went, with what was to be chosen from. */
static void layer_closed(void *data, struct zwlr_layer_surface_v1 *layer) {
	veil_closed = true;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
	.configure = layer_configure,
	.closed = layer_closed,
};

static void part_open(struct veil *veil, struct wl_region *none, struct wl_surface **wl,
		struct wl_subsurface **sub, struct wp_viewport **viewport) {
	*wl = wl_compositor_create_surface(compositor);
	*sub = wl_subcompositor_get_subsurface(subcompositor, *wl, veil->wl);
	*viewport = wp_viewporter_get_viewport(viewporter, *wl);
	/* The mouse is over the screen, whatever covers it. */
	wl_surface_set_input_region(*wl, none);
}

struct veil *veil_open(struct screen *screen, bool live,
		void (*look)(struct veil *veil, struct veil_look *look)) {
	struct veil *veil = calloc(1, sizeof(*veil));
	if (veil == NULL || subcompositor == NULL || viewporter == NULL || pixels == NULL ||
			layer_shell == NULL) {
		free(veil);
		return NULL;
	}
	veil->screen = screen;
	veil->live = live;
	veil->look = look;
	veil->px_width = screen->grab.width;
	veil->px_height = screen->grab.height;
	veil->wl = wl_compositor_create_surface(compositor);
	veil->viewport = wp_viewporter_get_viewport(viewporter, veil->wl);
	struct wl_region *none = wl_compositor_create_region(compositor);
	if (!live && screen->colors != NULL) {
		/* The picture is as the screen had it, and goes back to it unchanged. */
		veil->colors = wp_color_manager_v1_get_surface(color_manager, veil->wl);
		wp_color_management_surface_v1_set_image_description(veil->colors, screen->colors,
			WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
	}
	if (!live) {
		struct wl_region *all = wl_compositor_create_region(compositor);
		wl_region_add(all, 0, 0, INT32_MAX, INT32_MAX);
		wl_surface_set_opaque_region(veil->wl, all);
		wl_region_destroy(all);
	}
	for (size_t i = 0; i < (veil_words != NULL && !live ? pieces : piece_rim); i++) {
		struct piece *piece = &veil->pieces[i];
		part_open(veil, none, &piece->wl, &piece->sub, &piece->viewport);
	}
	if (veil_words != NULL) {
		part_open(veil, none, &veil->word.wl, &veil->word.sub, &veil->word.viewport);
		part_open(veil, none, &veil->bar.wl, &veil->bar.sub, &veil->bar.viewport);
	}
	wl_region_destroy(none);
	veil->layer = zwlr_layer_shell_v1_get_layer_surface(layer_shell, veil->wl,
		screen->monitor.output, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "tw-shot");
	zwlr_layer_surface_v1_set_anchor(veil->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_exclusive_zone(veil->layer, -1);
	zwlr_layer_surface_v1_set_keyboard_interactivity(veil->layer,
		ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
	zwlr_layer_surface_v1_add_listener(veil->layer, &layer_listener, veil);
	wl_surface_commit(veil->wl);
	return veil;
}

void veil_through(struct veil *veil) {
	struct wl_region *corner = wl_compositor_create_region(compositor);
	wl_region_add(corner, veil->width - 1, veil->height - 1, 1, 1);
	wl_surface_set_input_region(veil->wl, corner);
	wl_region_destroy(corner);
	wl_surface_commit(veil->wl);
}

static void words_close(struct words *words) {
	if (words->wl != NULL) {
		wp_viewport_destroy(words->viewport);
		wl_subsurface_destroy(words->sub);
		wl_surface_destroy(words->wl);
	}
	if (words->buffer != NULL) {
		wl_buffer_destroy(words->buffer);
	}
}

void veil_close(struct veil *veil) {
	if (veil == NULL) {
		return;
	}
	if (veil->frame != NULL) {
		wl_callback_destroy(veil->frame);
	}
	zwlr_layer_surface_v1_destroy(veil->layer);
	for (size_t i = 0; i < pieces; i++) {
		if (veil->pieces[i].wl != NULL) {
			wp_viewport_destroy(veil->pieces[i].viewport);
			wl_subsurface_destroy(veil->pieces[i].sub);
			wl_surface_destroy(veil->pieces[i].wl);
		}
	}
	words_close(&veil->word);
	words_close(&veil->bar);
	if (veil->colors != NULL) {
		wp_color_management_surface_v1_destroy(veil->colors);
	}
	wp_viewport_destroy(veil->viewport);
	wl_surface_destroy(veil->wl);
	free(veil);
}

struct screen *veil_screen(const struct veil *veil) {
	return veil->screen;
}

struct wl_surface *veil_surface(const struct veil *veil) {
	return veil->wl;
}

int veil_width(const struct veil *veil) {
	return veil->width;
}

int veil_height(const struct veil *veil) {
	return veil->height;
}

bool veil_shown(const struct veil *veil) {
	return veil->shown;
}

struct pick_box veil_bar(const struct veil *veil) {
	return veil->bar.box;
}

struct pick_box veil_to_logical(const struct veil *veil, struct pick_box box) {
	box = pick_clip(box, veil->px_width, veil->px_height);
	int x0 = pick_scale(box.x, veil->px_width, veil->width);
	int y0 = pick_scale(box.y, veil->px_height, veil->height);
	return (struct pick_box){x0, y0,
		pick_scale(box.x + box.width, veil->px_width, veil->width) - x0,
		pick_scale(box.y + box.height, veil->px_height, veil->height) - y0};
}

struct pick_box veil_to_pixels(const struct veil *veil, struct pick_box box) {
	int x0 = pick_scale(box.x, veil->width, veil->px_width);
	int y0 = pick_scale(box.y, veil->height, veil->px_height);
	return (struct pick_box){x0, y0,
		pick_scale(box.x + box.width, veil->width, veil->px_width) - x0,
		pick_scale(box.y + box.height, veil->height, veil->px_height) - y0};
}

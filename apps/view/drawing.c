/*
 * 2D drawings (DXF). The file is read in a child (dxf.c) that hands the line
 * segments over in shared memory; the viewer draws them with antialiased
 * lines at the zoom and place asked for. Nothing runs while it is still.
 */
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../common/path.h"
#include "../common/ui.h"
#include "config.h"
#include "core.h"
#include "dxf.h"
#include "reader.h"
#include "say.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

struct reply {
	int32_t ok;
	uint64_t count, layers, blocks, skipped;
	float lower[2], upper[2];
	int32_t units, truncated;
	char error[160];
};

enum state {
	DRAWING_LOADING,
	DRAWING_READY,
	DRAWING_FAILED,
};

struct view {
	char *path;
	enum state state;
	pid_t pid;
	int socket;
	char error[160];
	struct drawing drawing;      /* its segments are in `map` */
	void *map;
	size_t map_size;
	bool fit;
	double scale, centre_x, centre_y;
	bool dragging;
	int drag_x, drag_y;
	int area_width, area_height;
};

static struct view *shown;

static int score(const char *path, const char *mime, const unsigned char *head, size_t head_length) {
	(void)mime;
	(void)head;
	(void)head_length;
	return dxf_supported(path) ? 100 : 0;
}

static void child_work(const char *path, int socket) {
	struct drawing drawing;
	struct reply reply = {0};
	char error[160];
	int fd = -1;
	if (!dxf_load(path, &drawing, error, sizeof(error))) {
		snprintf(reply.error, sizeof(reply.error), "%s", error);
	} else {
		size_t bytes = drawing.count * sizeof(struct segment);
		fd = memfd_create("tw-view-drawing", MFD_CLOEXEC | MFD_ALLOW_SEALING);
		size_t done = 0;
		bool ok = fd >= 0;
		while (ok && done < bytes) {
			ssize_t wrote = write(fd, (const char *)drawing.segments + done, bytes - done);
			if (wrote <= 0) {
				ok = false;
			} else {
				done += (size_t)wrote;
			}
		}
		if (!ok) {
			snprintf(reply.error, sizeof(reply.error), "Could not hand the drawing over");
		} else {
			reply.ok = 1;
			reply.count = drawing.count;
			reply.layers = drawing.layers;
			reply.blocks = drawing.blocks;
			reply.skipped = drawing.skipped;
			memcpy(reply.lower, drawing.lower, sizeof(reply.lower));
			memcpy(reply.upper, drawing.upper, sizeof(reply.upper));
			reply.units = drawing.units;
			reply.truncated = drawing.truncated;
		}
	}
	reader_reply(socket, &reply, sizeof(reply), reply.ok ? fd : -1);
}

static void ready(void) {
	struct view *v = shown;
	if (v == NULL || v->state != DRAWING_LOADING) {
		return;
	}
	struct reply reply;
	int fd = -1;
	int got = reader_receive(v->socket, v->pid, &reply, sizeof(reply), &fd);
	if (got == 0) {
		return;
	}
	core_watch(v->socket, NULL);
	v->socket = -1;
	v->pid = 0;
	v->state = DRAWING_FAILED;
	if (got < 0) {
		snprintf(v->error, sizeof(v->error), "The reader ended without a drawing (it may have crashed on this file)");
	} else if (!reply.ok) {
		reply.error[sizeof(reply.error) - 1] = '\0';
		snprintf(v->error, sizeof(v->error), "%s", reply.error);
	} else if (fd >= 0) {
		size_t bytes = 0;
		void *map = reply.count > 0 && reply.count <= dxf_segments_max ?
			reader_map(fd, &bytes, (size_t)dxf_segments_max * sizeof(struct segment), (size_t)reply.count, sizeof(struct segment), 1) : MAP_FAILED;
		if (map != MAP_FAILED) {
			v->map = map;
			v->map_size = bytes;
			v->drawing = (struct drawing){.segments = map, .count = (size_t)reply.count, .layers = (size_t)reply.layers,
				.blocks = (size_t)reply.blocks, .skipped = (size_t)reply.skipped, .units = reply.units, .truncated = reply.truncated != 0};
			memcpy(v->drawing.lower, reply.lower, sizeof(reply.lower));
			memcpy(v->drawing.upper, reply.upper, sizeof(reply.upper));
			v->fit = true;
			v->state = DRAWING_READY;
			say("drawing %s %zu lines", path_base(v->path), v->drawing.count);
		} else {
			snprintf(v->error, sizeof(v->error), "Could not map the drawing");
		}
	}
	if (fd >= 0) {
		close(fd);
	}
	if (v->state == DRAWING_FAILED) {
		say("drawing %s failed", path_base(v->path));
	}
	core_redraw();
}

static void *drawing_open(const char *path, char *error, size_t error_length) {
	struct view *v = calloc(1, sizeof(*v));
	if (v == NULL) {
		return NULL;
	}
	v->path = strdup(path);
	if (!reader_start(path, child_work, &v->pid, &v->socket)) {
		snprintf(error, error_length, "Cannot start reading it");
		free(v->path);
		free(v);
		return NULL;
	}
	v->state = DRAWING_LOADING;
	shown = v;
	core_watch(v->socket, ready);
	return v;
}

static void drawing_close(void *state) {
	struct view *v = state;
	if (v->state == DRAWING_LOADING) {
		core_watch(v->socket, NULL);
		reader_cancel(v->socket, v->pid);
	}
	if (v->map != NULL) {
		munmap(v->map, v->map_size);
	}
	if (shown == v) {
		shown = NULL;
	}
	free(v->path);
	free(v);
}

/* --- Drawing ------------------------------------------------------------------------------------------- */

static void blend(struct picture *canvas, int x, int y, uint32_t colour, float coverage) {
	if (x < 0 || y < 0 || x >= canvas->width || y >= canvas->height || coverage <= 0) {
		return;
	}
	uint32_t alpha = (uint32_t)(MIN(coverage, 1.0f) * 255 + 0.5f);
	uint32_t *pixel = &canvas->pixels[(size_t)y * (size_t)canvas->width + (size_t)x];
	uint32_t result = 0;
	for (int shift = 0; shift < 24; shift += 8) {
		uint32_t under = *pixel >> shift & 0xff, over = colour >> shift & 0xff;
		result |= ((under * (255 - alpha) + over * alpha + 127) / 255) << shift;
	}
	*pixel = result;
}

/* Wu's line: each pixel along it takes the share of the line that is on it. */
static void line_aa(struct picture *canvas, float x0, float y0, float x1, float y1, uint32_t colour) {
	if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1)) {
		return;
	}
	float dx = x1 - x0, dy = y1 - y0;
	if (fabsf(dx) < 0.5f && fabsf(dy) < 0.5f) {
		blend(canvas, (int)x0, (int)y0, colour, MAX(fabsf(dx), fabsf(dy)) + 0.35f);
		return;
	}
	bool steep = fabsf(dy) > fabsf(dx);
	if (steep) {
		float t = x0; x0 = y0; y0 = t;
		t = x1; x1 = y1; y1 = t;
		t = dx; dx = dy; dy = t;
	}
	if (x0 > x1) {
		float t = x0; x0 = x1; x1 = t;
		t = y0; y0 = y1; y1 = t;
	}
	/* Only the part of the line over the canvas is walked, however long it is. */
	double gradient = (x1 - x0) == 0 ? 1 : ((double)y1 - y0) / ((double)x1 - x0);
	double first = floor((double)x0);
	double from = MAX(first, -1.0), to = MIN(floor((double)x1), (double)(steep ? canvas->height : canvas->width) + 2);
	double cross = (double)(steep ? canvas->width : canvas->height) + 2;
	double y = (double)y0 + gradient * (first + 0.5 - (double)x0) + gradient * (from - first);
	for (double xd = from; xd <= to; xd++, y += gradient) {
		if (!(y > -2 && y < cross)) {
			continue;
		}
		int x = (int)xd, yi = (int)floor(y);
		float frac = (float)(y - yi);
		if (steep) {
			blend(canvas, yi, x, colour, 1 - frac);
			blend(canvas, yi + 1, x, colour, frac);
		} else {
			blend(canvas, x, yi, colour, 1 - frac);
			blend(canvas, x, yi + 1, colour, frac);
		}
	}
}

static double fit_scale(const struct view *v) {
	double w = (double)(v->drawing.upper[0] - v->drawing.lower[0]), h = (double)(v->drawing.upper[1] - v->drawing.lower[1]);
	double sx = w > 0 ? v->area_width * 0.92 / w : 1e9, sy = h > 0 ? v->area_height * 0.92 / h : 1e9;
	double scale = MIN(sx, sy);
	return scale >= 1e9 ? 1 : scale;
}

static void drawing_draw(void *state, int width, int height) {
	struct view *v = state;
	struct picture *canvas = ui_canvas();
	v->area_width = ui_px(width);
	v->area_height = ui_px(height - status_height);
	ui_font(font_size);
	if (v->state != DRAWING_READY) {
		ui_font(font_size + 2);
		ui_text(padding * 2, padding * 2, path_base(v->path), width - 4 * padding, colour_text);
		ui_font(font_size);
		ui_text(padding * 2, padding * 2 + ui_line_height() * 2, v->state == DRAWING_LOADING ? "Reading the drawing\xe2\x80\xa6" : v->error,
			width - 4 * padding, colour_dim);
		core_draw_status(v->state == DRAWING_LOADING ? "Reading" : "Cannot show it");
		return;
	}
	if (v->fit) {
		v->scale = fit_scale(v);
		v->centre_x = ((double)v->drawing.lower[0] + (double)v->drawing.upper[0]) / 2;
		v->centre_y = ((double)v->drawing.lower[1] + (double)v->drawing.upper[1]) / 2;
	}
	double half_w = v->area_width / 2.0, half_h = v->area_height / 2.0;
	double s = v->scale;
	/* Only the lines that touch the window are drawn. */
	for (size_t i = 0; i < v->drawing.count; i++) {
		const struct segment *seg = &v->drawing.segments[i];
		float x0 = (float)((seg->x0 - v->centre_x) * s + half_w), y0 = (float)(half_h - (seg->y0 - v->centre_y) * s);
		float x1 = (float)((seg->x1 - v->centre_x) * s + half_w), y1 = (float)(half_h - (seg->y1 - v->centre_y) * s);
		if ((x0 < 0 && x1 < 0) || (y0 < 0 && y1 < 0) || (x0 >= v->area_width && x1 >= v->area_width) ||
				(y0 >= v->area_height && y1 >= v->area_height)) {
			continue;
		}
		line_aa(canvas, x0, y0, x1, y1, seg->colour);
	}
	/* The status strip is drawn over what ran into it. */
	char status[300], units[48] = "";
	if (v->drawing.units > 0) {
		snprintf(units, sizeof(units), " %s", dxf_units(v->drawing.units));
	}
	snprintf(status, sizeof(status), "%s   %zu lines   %g \xc3\x97 %g%s   %.0f%%", path_base(v->path), v->drawing.count,
		(double)(v->drawing.upper[0] - v->drawing.lower[0]), (double)(v->drawing.upper[1] - v->drawing.lower[1]), units,
		v->fit ? 0.0 : v->scale * 100);
	if (v->fit) {
		snprintf(status + strlen(status) - 2, sizeof(status) - strlen(status) + 2, "fit");
	}
	core_draw_status(status);
}

/* --- Input ---------------------------------------------------------------------------------------------------- */

static void unfit(struct view *v) {
	if (v->fit) {
		v->scale = fit_scale(v);
		v->centre_x = ((double)v->drawing.lower[0] + (double)v->drawing.upper[0]) / 2;
		v->centre_y = ((double)v->drawing.lower[1] + (double)v->drawing.upper[1]) / 2;
		v->fit = false;
	}
}

/* Zooms by a factor keeping the point (x, y) of the window where it is. */
static void zoom_by(struct view *v, double factor, double x, double y) {
	unfit(v);
	double wx = v->centre_x + (x - v->area_width / 2.0) / v->scale, wy = v->centre_y - (y - v->area_height / 2.0) / v->scale;
	v->scale = MIN(MAX(v->scale * factor, 1e-9), 1e9);
	v->centre_x = wx - (x - v->area_width / 2.0) / v->scale;
	v->centre_y = wy + (y - v->area_height / 2.0) / v->scale;
}

static bool drawing_key(void *state, xkb_keysym_t sym, const char *text, unsigned mods) {
	struct view *v = state;
	(void)text;
	if (v->state != DRAWING_READY) {
		return false;
	}
	if ((mods & WIN_SHIFT) != 0 && (sym == XKB_KEY_Left || sym == XKB_KEY_Right || sym == XKB_KEY_Up || sym == XKB_KEY_Down)) {
		unfit(v);
		double step = 0.12 * (sym == XKB_KEY_Left || sym == XKB_KEY_Right ? v->area_width : v->area_height) / v->scale;
		v->centre_x += sym == XKB_KEY_Left ? -step : sym == XKB_KEY_Right ? step : 0;
		v->centre_y += sym == XKB_KEY_Down ? -step : sym == XKB_KEY_Up ? step : 0;
		core_redraw();
		return true;
	}
	if ((mods & ~(unsigned)WIN_SHIFT) != 0) {
		return false;
	}
	switch (sym) {
	case XKB_KEY_f:
	case XKB_KEY_0:
		v->fit = true;
		break;
	case XKB_KEY_equal:
	case XKB_KEY_plus:
	case XKB_KEY_KP_Add:
		zoom_by(v, 1.25, v->area_width / 2.0, v->area_height / 2.0);
		break;
	case XKB_KEY_minus:
	case XKB_KEY_KP_Subtract:
		zoom_by(v, 0.8, v->area_width / 2.0, v->area_height / 2.0);
		break;
	default:
		return false;
	}
	core_redraw();
	return true;
}

static bool drawing_button(void *state, int x, int y, unsigned button, bool pressed, unsigned mods) {
	struct view *v = state;
	(void)mods;
	if (v->state != DRAWING_READY || button != 0x110) {
		return false;
	}
	v->dragging = pressed;
	v->drag_x = ui_px(x);
	v->drag_y = ui_px(y);
	return true;
}

static void drawing_motion(void *state, int x, int y, unsigned mods) {
	struct view *v = state;
	(void)mods;
	if (!v->dragging || v->state != DRAWING_READY) {
		return;
	}
	int px = ui_px(x), py = ui_px(y);
	unfit(v);
	v->centre_x -= (px - v->drag_x) / v->scale;
	v->centre_y += (py - v->drag_y) / v->scale;
	v->drag_x = px;
	v->drag_y = py;
	core_redraw();
}

static bool drawing_scroll(void *state, int x, int y, int delta, bool wheel, unsigned mods) {
	struct view *v = state;
	(void)mods;
	if (v->state != DRAWING_READY) {
		return false;
	}
	if (wheel) {
		zoom_by(v, pow(1.2, -delta), ui_px(x), ui_px(y));
	} else {
		unfit(v);
		v->centre_y += delta / v->scale;
	}
	core_redraw();
	return true;
}

static void drawing_info(void *state, struct infobuf *out) {
	struct view *v = state;
	if (v->state != DRAWING_READY) {
		return;
	}
	info_add(out, "Format", "DXF");
	info_add(out, "Lines", "%zu%s", v->drawing.count, v->drawing.truncated ? " (the file has more)" : "");
	info_add(out, "Size", "%g \xc3\x97 %g%s%s", (double)(v->drawing.upper[0] - v->drawing.lower[0]),
		(double)(v->drawing.upper[1] - v->drawing.lower[1]), v->drawing.units > 0 ? " " : "",
		v->drawing.units > 0 ? dxf_units(v->drawing.units) : "");
	info_add(out, "Layers", "%zu", v->drawing.layers);
	info_add(out, "Blocks", "%zu", v->drawing.blocks);
	if (v->drawing.skipped > 0) {
		info_add(out, "Not shown", "%zu texts, hatches and the like", v->drawing.skipped);
	}
}

const struct renderer renderer_drawing = {
	.name = "drawing",
	.score = score,
	.open = drawing_open,
	.close = drawing_close,
	.draw = drawing_draw,
	.key = drawing_key,
	.button = drawing_button,
	.motion = drawing_motion,
	.scroll = drawing_scroll,
	.info = drawing_info,
};

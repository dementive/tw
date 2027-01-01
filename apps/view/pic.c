/*
 * Pictures. A file is decoded in a child of the viewer (decode.c), which
 * hands the pixels over in shared memory, so a decoder that crashes or takes
 * a long time costs the viewer nothing, and the one after the one shown and
 * the one before it are decoded while you look, so the arrow key finds the
 * next picture ready. What is shown is drawn at the zoom asked for from a
 * pyramid of smaller copies, so zooming and panning cost one pass over the
 * screen's pixels, not over the picture's.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "monotonic.h"
#include "../common/path.h"
#include "../common/trash.h"
#include "../common/ui.h"
#include "config.h"
#include "zoom.h"
#include "core.h"
#include "decode.h"
#include "reader.h"
#include "say.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

enum {
	slots_max = 6,
	decoding_max = 2,
	levels_max = 12,
};

/* What a decoding child sends back. */
struct result {
	int32_t ok;
	int32_t width, height, frames;
	int32_t alpha;
	char format[24], depth[16];
	char error[256];
	char details[640];
	int32_t delays[decode_frames_max];
};

struct level {
	int width, height;
	uint32_t *pixels;
};

enum slot_state {
	SLOT_EMPTY,
	SLOT_LOADING,
	SLOT_READY,
	SLOT_FAILED,
};

struct slot {
	char *path;
	time_t mtime;
	off_t size;
	enum slot_state state;
	struct reader reader;
	char error[256];
	int width, height, frames;
	bool alpha;
	uint32_t *pixels;
	size_t map_size;
	int delays[decode_frames_max];
	char format[24], depth[16], details[640];
	struct level levels[levels_max]; /* [0] is the picture itself */
	int recent_level;
	unsigned long used;
};

static struct slot slots[slots_max];
static unsigned long clock_tick;
/* What was read ahead did not all fit, and no more is until another picture is
 * asked for: reading one again would only push another out, for ever. */
static bool crowded;

/* --- The child ------------------------------------------------------------------------------------- */

static void child_work(const char *path, int socket) {
	struct decoded decoded;
	struct result result = {0};
	int fd = -1;
	if (decode_file(path, &decoded, result.error, sizeof(result.error))) {
		size_t bytes = (size_t)decoded.width * (size_t)decoded.height * (size_t)decoded.frames * 4;
		fd = reader_memory("tw-view-pixels", decoded.pixels, bytes);
		if (fd < 0) {
			snprintf(result.error, sizeof(result.error), "Could not hand the picture over");
		} else {
			result.ok = 1;
			result.width = decoded.width;
			result.height = decoded.height;
			result.frames = decoded.frames;
			result.alpha = decoded.alpha;
			snprintf(result.format, sizeof(result.format), "%s", decoded.format);
			snprintf(result.depth, sizeof(result.depth), "%s", decoded.depth);
			memcpy(result.delays, decoded.delays_ms, sizeof(result.delays));
			if (decoded.exif.any) {
				exif_describe(&decoded.exif, result.details, sizeof(result.details));
			}
		}
	}
	reader_reply(socket, &result, sizeof(result), result.ok ? fd : -1);
}

/* --- The cache ----------------------------------------------------------------------------------------- */

static void levels_free(struct slot *slot) {
	for (int i = 1; i < levels_max; i++) {
		free(slot->levels[i].pixels);
		slot->levels[i].pixels = NULL;
	}
}

static void slot_free(struct slot *slot) {
	reader_cancel(&slot->reader);
	if (slot->pixels != NULL) {
		munmap(slot->pixels, slot->map_size);
	}
	levels_free(slot);
	free(slot->path);
	*slot = (struct slot){0};
}

static size_t held_bytes(void) {
	size_t total = 0;
	for (int i = 0; i < slots_max; i++) {
		if (slots[i].state == SLOT_READY) {
			total += slots[i].map_size;
		}
	}
	return total;
}

static struct slot *slot_find(const char *path) {
	for (int i = 0; i < slots_max; i++) {
		if (slots[i].state != SLOT_EMPTY && strcmp(slots[i].path, path) == 0) {
			struct stat info;
			if (stat(path, &info) == 0 && (info.st_mtime != slots[i].mtime || info.st_size != slots[i].size)) {
				slot_free(&slots[i]); /* the file changed since */
				return NULL;
			}
			return &slots[i];
		}
	}
	return NULL;
}

static int decoding_count(void) {
	int count = 0;
	for (int i = 0; i < slots_max; i++) {
		count += slots[i].state == SLOT_LOADING;
	}
	return count;
}

/* A place for a new picture: an empty one, else the least recently used that
 * is not being drawn. */
static struct slot *slot_take(const struct slot *keep) {
	struct slot *victim = NULL;
	for (int i = 0; i < slots_max; i++) {
		if (slots[i].state == SLOT_EMPTY) {
			return &slots[i];
		}
		if (slots[i].state != SLOT_LOADING && &slots[i] != keep && (victim == NULL || slots[i].used < victim->used)) {
			victim = &slots[i];
		}
	}
	if (victim != NULL) {
		slot_free(victim);
	}
	return victim;
}

static void ready(void);

/* Starts decoding a file. */
static struct slot *slot_start(const char *path, const struct slot *keep) {
	struct stat info;
	if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
		return NULL;
	}
	struct slot *slot = slot_take(keep);
	if (slot == NULL) {
		return NULL;
	}
	struct reader reader;
	if (!reader_start(&reader, path, child_work, ready)) {
		return NULL;
	}
	*slot = (struct slot){.path = strdup(path), .mtime = info.st_mtime, .size = info.st_size, .state = SLOT_LOADING,
		.reader = reader, .used = ++clock_tick};
	say("decoding %s", path_base(path));
	return slot;
}

static struct slot *current_slot(void);
static int wanted(const char *path);
static void picture_ready(struct slot *slot);

/* A child has said something, or gone. */
static void ready(void) {
	for (int i = 0; i < slots_max; i++) {
		struct slot *slot = &slots[i];
		if (slot->state != SLOT_LOADING) {
			continue;
		}
		struct result result;
		int fd = -1;
		int got = reader_receive(&slot->reader, &result, sizeof(result), &fd);
		if (got == 0) {
			continue;
		}
		slot->state = SLOT_FAILED;
		if (got < 0) {
			snprintf(slot->error, sizeof(slot->error), "The decoder ended without a picture (it may have crashed on this file)");
		} else if (!result.ok) {
			result.error[sizeof(result.error) - 1] = '\0';
			snprintf(slot->error, sizeof(slot->error), "%s", result.error);
		} else if (fd >= 0) {
			size_t bytes = 0;
			void *map = result.width > 0 && result.height > 0 && result.frames > 0 && result.frames <= decode_frames_max ?
				reader_map(fd, &bytes, decode_bytes_max, (size_t)result.width, (size_t)result.height, (size_t)result.frames * 4) : MAP_FAILED;
			if (map != MAP_FAILED) {
				slot->pixels = map;
				slot->map_size = bytes;
				slot->width = result.width;
				slot->height = result.height;
				slot->frames = result.frames;
				slot->alpha = result.alpha != 0;
				memcpy(slot->delays, result.delays, sizeof(slot->delays));
				result.format[sizeof(result.format) - 1] = '\0';
				result.depth[sizeof(result.depth) - 1] = '\0';
				result.details[sizeof(result.details) - 1] = '\0';
				snprintf(slot->format, sizeof(slot->format), "%s", result.format);
				snprintf(slot->depth, sizeof(slot->depth), "%s", result.depth);
				snprintf(slot->details, sizeof(slot->details), "%s", result.details);
				slot->levels[0] = (struct level){result.width, result.height, map};
				slot->state = SLOT_READY;
			} else {
				snprintf(slot->error, sizeof(slot->error), "Could not map the picture");
			}
		}
		if (fd >= 0) {
			close(fd);
		}
		/* Room for what is held, never the one shown: what has been gone past
		 * goes first, the oldest first, then what was read ahead, the furthest
		 * first, which may be the one just read. */
		while (held_bytes() > image_cache_bytes) {
			struct slot *victim = NULL;
			int least = 0;
			for (int k = 0; k < slots_max; k++) {
				if (slots[k].state != SLOT_READY || slots + k == current_slot()) {
					continue;
				}
				int want = wanted(slots[k].path);
				if (victim == NULL || want < least || (want == least && slots[k].used < victim->used)) {
					victim = &slots[k];
					least = want;
				}
			}
			if (victim == NULL) {
				break;
			}
			crowded = crowded || least > 0;
			slot_free(victim);
		}
		picture_ready(slot);
	}
}

/* --- Levels ------------------------------------------------------------------------------------------------ */

/* The picture at half, quarter, ... of its size, made from the picture itself
 * (one pass, no steps in between to hold) when first wanted; the last one
 * made is kept beside it, so that zooming in and out does not make them again. */
static const struct level *level_get(struct slot *slot, int index) {
	if (index <= 0 || slot->frames > 1) {
		return &slot->levels[0];
	}
	if (index >= levels_max) {
		index = levels_max - 1;
	}
	if (slot->levels[index].pixels != NULL) {
		return &slot->levels[index];
	}
	for (int i = 1; i < levels_max; i++) {
		if (i != slot->recent_level) {
			free(slot->levels[i].pixels);
			slot->levels[i].pixels = NULL;
		}
	}
	const struct level *from = &slot->levels[0];
	int f = 1 << index;
	int w = MAX(1, (from->width + f - 1) / f), h = MAX(1, (from->height + f - 1) / f);
	uint32_t *to = malloc((size_t)w * (size_t)h * 4);
	if (to == NULL) {
		return &slot->levels[0];
	}
	for (int y = 0; y < h; y++) {
		int y0 = y * f, y1 = MIN(y0 + f, from->height);
		for (int x = 0; x < w; x++) {
			int x0 = x * f, x1 = MIN(x0 + f, from->width);
			/* Straight alpha: the colours count in proportion to how much of them there is. */
			uint64_t a = 0, r = 0, g = 0, b = 0, weight = 0, count = 0;
			if (!slot->alpha && x1 - x0 == f && y1 - y0 == f) {
				for (int sy = y0; sy < y1; sy++) {
					const uint32_t *row = from->pixels + (size_t)sy * (size_t)from->width;
					for (int sx = x0; sx < x1; sx++) {
						r += row[sx] >> 16 & 255;
						g += row[sx] >> 8 & 255;
						b += row[sx] & 255;
					}
				}
				int bits = index * 2;
				to[(size_t)y * (size_t)w + (size_t)x] = 0xff000000 |
					(uint32_t)(r >> bits) << 16 | (uint32_t)(g >> bits) << 8 | (uint32_t)(b >> bits);
				continue;
			}
			for (int sy = y0; sy < y1; sy++) {
				const uint32_t *row = from->pixels + (size_t)sy * (size_t)from->width;
				for (int sx = x0; sx < x1; sx++) {
					uint32_t p = row[sx], alpha = p >> 24, k = slot->alpha ? alpha : 1;
					a += alpha;
					r += (p >> 16 & 0xff) * k;
					g += (p >> 8 & 0xff) * k;
					b += (p & 0xff) * k;
					weight += k;
					count++;
				}
			}
			to[(size_t)y * (size_t)w + (size_t)x] = weight == 0 ? 0 :
				(uint32_t)(a / count) << 24 | (uint32_t)(r / weight) << 16 | (uint32_t)(g / weight) << 8 | (uint32_t)(b / weight);
		}
	}
	slot->levels[index] = (struct level){w, h, to};
	slot->recent_level = index;
	return &slot->levels[index];
}

/* --- What is shown ---------------------------------------------------------------------------------------------- */

struct pic {
	struct slot *slot;
	char *path;
	bool fit;                /* fitted to the window, else at `zoom` */
	double zoom;             /* picture pixels to screen pixels, when not fitted */
	double centre_x, centre_y; /* the picture point in the middle of the window */
	int rotation;            /* quarter turns clockwise, by hand */
	int frame;
	bool paused;
	bool held; /* an animation stopped while nobody could see it */
	bool dragging;
	int drag_x, drag_y;
	long long click_time;
	int area_width, area_height; /* in pixels, as last drawn */
	char notice[200];        /* in place of the status until the next key */
};

static struct pic *shown;

static struct slot *current_slot(void) {
	return shown != NULL ? shown->slot : NULL;
}

/* Read ahead of being looked at: those the arrow keys come to next, the soonest first. */
static const long ahead[] = {1, -1, 2};

/* How much a picture read ahead is wanted: the sooner come to, the more; 0 if it is not one. */
static int wanted(const char *path) {
	int count = (int)(sizeof(ahead) / sizeof(ahead[0]));
	for (int k = 0; k < count; k++) {
		const char *next = core_path_at(ahead[k]);
		if (next != NULL && strcmp(path, next) == 0) {
			return count - k;
		}
	}
	return 0;
}

/* Gives up decoding what has been gone past: only the one now shown and those
 * read ahead of it are worth finishing, and there is room for no more. */
static void abandon_passed(const char *now) {
	for (int i = 0; i < slots_max; i++) {
		if (slots[i].state == SLOT_LOADING && strcmp(slots[i].path, now) != 0 && wanted(slots[i].path) == 0) {
			slot_free(&slots[i]);
		}
	}
}

static void preload_neighbours(void) {
	for (size_t i = 0; !crowded && i < sizeof(ahead) / sizeof(ahead[0]) && decoding_count() < decoding_max; i++) {
		const char *path = core_path_at(ahead[i]), *now = core_path_at(0);
		struct stat info;
		/* (In a folder of two, one of them is the one shown, which is not
		 * looked at again from here.) */
		if (path == NULL || (now != NULL && strcmp(path, now) == 0) || !decode_supported(path) || slot_find(path) != NULL || stat(path, &info) != 0 ||
				!S_ISREG(info.st_mode) || info.st_size > image_preload_file_max) {
			continue;
		}
		slot_start(path, current_slot());
	}
}

static void animate(struct pic *p) {
	struct slot *slot = p->slot;
	if (slot != NULL && slot->state == SLOT_READY && slot->frames > 1 && !p->paused) {
		core_timer(slot->delays[p->frame] > 0 ? slot->delays[p->frame] : 100);
	}
}

static void report(const struct slot *slot) {
	if (slot->state == SLOT_READY) {
		say("picture %s %dx%d %s", path_base(slot->path), slot->width, slot->height, slot->format);
	} else if (slot->state == SLOT_FAILED) {
		say("picture %s failed", path_base(slot->path));
		say("because %s", slot->error);
	}
}

static void picture_ready(struct slot *slot) {
	if (shown != NULL && shown->slot == slot) {
		report(slot);
		shown->frame = 0;
		animate(shown);
		core_redraw();
	}
	preload_neighbours();
}

static void *pic_open(const char *path, char *error, size_t error_length) {
	(void)error;
	(void)error_length;
	struct pic *p = calloc(1, sizeof(*p));
	if (p == NULL) {
		return NULL;
	}
	p->path = strdup(path);
	p->fit = true;
	p->zoom = 1;
	crowded = false;
	abandon_passed(path);
	struct slot *slot = slot_find(path);
	if (slot == NULL) {
		slot = slot_start(path, NULL);
	}
	if (slot == NULL) {
		snprintf(error, error_length, "Cannot start reading it");
		free(p->path);
		free(p);
		return NULL;
	}
	slot->used = ++clock_tick;
	p->slot = slot;
	shown = p;
	report(slot); /* if it is ready already: it was decoded ahead */
	if (slot->state == SLOT_READY) {
		animate(p);
	}
	preload_neighbours();
	return p;
}

static void pic_close(void *state) {
	struct pic *p = state;
	if (shown == p) {
		shown = NULL;
	}
	core_timer(0);
	free(p->path);
	free(p);
}

void renderer_image_shutdown(void) {
	for (int i = 0; i < slots_max; i++) {
		if (slots[i].state != SLOT_EMPTY) {
			slot_free(&slots[i]);
		}
	}
}

/* --- Geometry ----------------------------------------------------------------------------------------------------- */

/* The size of the picture as it is turned. */
static void turned_size(const struct pic *p, int *w, int *h) {
	bool odd = (p->rotation & 1) != 0;
	*w = odd ? p->slot->height : p->slot->width;
	*h = odd ? p->slot->width : p->slot->height;
}

static double fit_zoom(const struct pic *p) {
	int w, h;
	turned_size(p, &w, &h);
	double fit = MIN((double)p->area_width / w, (double)p->area_height / h);
	/* A small picture is not blown up to fill the window. A window with no room yet, or too low
	 * for any, gives no size to fit to: and a zoom of nothing must not be kept. */
	return fit > 0 ? MIN(fit, 1.0) : 1.0;
}

static double zoom_now(const struct pic *p) {
	return p->fit ? fit_zoom(p) : p->zoom;
}

/* A screen offset from the middle of the window, as a picture offset. */
static void to_picture(const struct pic *p, double sx, double sy, double zoom, double *ix, double *iy) {
	sx /= zoom;
	sy /= zoom;
	switch (p->rotation & 3) {
	case 0: *ix = sx; *iy = sy; break;
	case 1: *ix = sy; *iy = -sx; break;
	case 2: *ix = -sx; *iy = -sy; break;
	default: *ix = -sy; *iy = sx; break;
	}
}

static void clamp_centre(struct pic *p, double zoom) {
	bool odd = (p->rotation & 1) != 0;
	double ex = (odd ? p->area_height : p->area_width) / 2.0 / zoom;
	double ey = (odd ? p->area_width : p->area_height) / 2.0 / zoom;
	double w = p->slot->width, h = p->slot->height;
	p->centre_x = w <= 2 * ex ? w / 2 : MIN(MAX(p->centre_x, ex), w - ex);
	p->centre_y = h <= 2 * ey ? h / 2 : MIN(MAX(p->centre_y, ey), h - ey);
}

/* Leaves fit mode, keeping what is on screen. */
static void unfit(struct pic *p) {
	if (p->fit) {
		p->zoom = fit_zoom(p);
		p->fit = false;
		p->centre_x = p->slot->width / 2.0;
		p->centre_y = p->slot->height / 2.0;
	}
}

/* Zooms by a factor, keeping the picture under screen point (x, y) where it is. */
static void zoom_by(struct pic *p, double factor, double x, double y) {
	unfit(p);
	double before = p->zoom;
	double dx = x - p->area_width / 2.0, dy = y - p->area_height / 2.0;
	double ix, iy;
	to_picture(p, dx, dy, 1, &ix, &iy);
	p->zoom = MIN(MAX(before * factor, 1.0 / 64), 64.0);
	p->centre_x = zoom_centre(p->centre_x, ix, before, p->zoom);
	p->centre_y = zoom_centre(p->centre_y, iy, before, p->zoom);
	clamp_centre(p, p->zoom);
}

/* --- Drawing -------------------------------------------------------------------------------------------------------- */

static uint32_t checker(int x, int y) {
	return (((x >> 3) + (y >> 3)) & 1) != 0 ? 0x3a3a3a : 0x2c2c2c;
}

/* Two channels at a time: a mix of four pixels by weights that add up to 256. */
static uint32_t mix4(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t wa, uint32_t wb, uint32_t wc, uint32_t wd) {
	uint32_t rb = ((a & 0x00ff00ff) * wa + (b & 0x00ff00ff) * wb + (c & 0x00ff00ff) * wc + (d & 0x00ff00ff) * wd) >> 8;
	uint32_t ag = (((a >> 8) & 0x00ff00ff) * wa + ((b >> 8) & 0x00ff00ff) * wb + ((c >> 8) & 0x00ff00ff) * wc +
		((d >> 8) & 0x00ff00ff) * wd) >> 8;
	return (rb & 0x00ff00ff) | ((ag & 0x00ff00ff) << 8);
}

static void render(struct pic *p, int area_w, int area_h) {
	struct picture *canvas = ui_canvas();
	struct slot *slot = p->slot;
	double zoom = zoom_now(p);
	if (p->fit) {
		p->centre_x = slot->width / 2.0;
		p->centre_y = slot->height / 2.0;
	} else {
		clamp_centre(p, zoom);
	}
	/* A level of the pyramid at least as big as the screen wants. */
	int level_index = 0;
	if (zoom < 1 && slot->frames == 1) {
		level_index = MIN(levels_max - 1, (int)floor(log2(1 / zoom)));
	}
	const struct level *level = level_get(slot, level_index);
	int actual_index = level == &slot->levels[0] ? 0 : level_index;
	double scale = zoom * (double)(1 << actual_index); /* level pixels to screen pixels */
	const uint32_t *source = slot->frames > 1 ? slot->pixels + (size_t)p->frame * (size_t)slot->width * (size_t)slot->height :
		level->pixels;
	bool nearest = scale >= 4.0;
	double centre_u = p->centre_x / (1 << actual_index), centre_v = p->centre_y / (1 << actual_index);
	/* Screen step to level step, for one pixel right and one down. */
	double right_u, right_v, down_u, down_v;
	to_picture(p, 1, 0, scale, &right_u, &right_v);
	to_picture(p, 0, 1, scale, &down_u, &down_v);
	double half_w = area_w / 2.0, half_h = area_h / 2.0;
	/* Rotation is always a quarter turn. For the common upright case each
	 * column samples the same pair of source columns on every row. */
	int width = MIN(area_w, canvas->width), height = MIN(area_h, canvas->height);
	bool upright = right_u > 0;
	if (upright && scale == 1 && centre_u - half_w == floor(centre_u - half_w) &&
			centre_v - half_h == floor(centre_v - half_h)) {
		nearest = true;
	}
	struct sample { int x0, x1; uint32_t weight; };
	struct sample *columns = upright && !nearest && height >= 16 && width > 0 ?
		malloc((size_t)width * sizeof(*columns)) : NULL;
	int first = 0;
	if (upright) {
		while (first < width && centre_u + (first + 0.5 - half_w) * right_u < 0) {
			first++;
		}
		while (width > first && centre_u + (width - 0.5 - half_w) * right_u >= level->width) {
			width--;
		}
		for (int x = first; columns && x < width; x++) {
			double u = centre_u + (x + 0.5 - half_w) * right_u - 0.5;
			int ix = (int)floor(u);
			columns[x] = (struct sample){MAX(0, ix), MIN(ix + 1, level->width - 1),
				(uint32_t)((u - ix) * 256)};
		}
	}
	for (int y = 0; y < height; y++) {
		double dy = y + 0.5 - half_h;
		uint32_t *out = &canvas->pixels[(size_t)y * (size_t)canvas->width];
		double row_v = centre_v + dy * down_v;
		if (upright && (row_v < 0 || row_v >= level->height)) {
			continue;
		}
		int iy = (int)floor(row_v - 0.5);
		uint32_t weight = (uint32_t)((row_v - 0.5 - iy) * 256);
		for (int x = first; x < width; x++) {
			double dx = x + 0.5 - half_w;
			double u = centre_u + dx * right_u + dy * down_u, v = centre_v + dx * right_v + dy * down_v;
			if (!upright && (u < 0 || v < 0 || u >= level->width || v >= level->height)) {
				continue;
			}
			uint32_t pixel;
			if (nearest) {
				pixel = source[(size_t)v * (size_t)level->width + (size_t)u];
			} else {
				int x0, x1, y0 = iy;
				uint32_t wx, wy = weight;
				if (columns) {
					x0 = columns[x].x0;
					x1 = columns[x].x1;
					wx = columns[x].weight;
				} else {
					x0 = (int)floor(u - 0.5);
					wx = (uint32_t)((u - 0.5 - x0) * 256);
					x1 = MIN(x0 + 1, level->width - 1);
					x0 = MAX(x0, 0);
					y0 = (int)floor(v - 0.5);
					wy = (uint32_t)((v - 0.5 - y0) * 256);
				}
				int y1 = MIN(y0 + 1, level->height - 1);
				y0 = MAX(y0, 0);
				const uint32_t *row0 = source + (size_t)y0 * (size_t)level->width, *row1 = source + (size_t)y1 * (size_t)level->width;
				/* The last weight is what is left, so the four add up to 256 and opaque stays opaque. */
				uint32_t wa = (256 - wx) * (256 - wy) >> 8, wb = wx * (256 - wy) >> 8, wc = (256 - wx) * wy >> 8;
				pixel = mix4(row0[x0], row0[x1], row1[x0], row1[x1], wa, wb, wc, 256 - wa - wb - wc);
			}
			uint32_t alpha = pixel >> 24;
			if (alpha == 255) {
				out[x] = pixel & 0xffffff;
			} else if (!alpha && slot->alpha) {
				out[x] = checker(x, y);
			} else if (alpha != 0) {
				uint32_t under = checker(x, y);
				uint32_t result = 0;
				for (int shift = 0; shift < 24; shift += 8) {
					uint32_t c = pixel >> shift & 0xff, b = under >> shift & 0xff;
					result |= ((c * alpha + b * (255 - alpha) + 127) / 255) << shift;
				}
				out[x] = result;
			}
		}
	}
	free(columns);
}

static void pic_draw(void *state, int width, int height) {
	struct pic *p = state;
	struct slot *slot = p->slot;
	char status[400];
	int area_w = ui_px(width), area_h = ui_px(height - status_height);
	p->area_width = area_w;
	p->area_height = area_h;
	ui_font(font_size);
	if (p->held) {
		p->held = false;
		animate(p);
	}
	if (slot->state == SLOT_READY) {
		render(p, area_w, area_h);
		double zoom = zoom_now(p);
		char frames[48] = "";
		if (slot->frames > 1) {
			snprintf(frames, sizeof(frames), "   frame %d of %d%s", p->frame + 1, slot->frames, p->paused ? " (paused)" : "");
		}
		snprintf(status, sizeof(status), "%s   %d \xc3\x97 %d   %s   %s%.0f%%%s", path_base(p->path), slot->width, slot->height,
			slot->format, p->fit ? "fit " : "", zoom * 100, frames);
		core_draw_status(p->notice[0] != '\0' ? p->notice : status);
		return;
	}
	const char *name = path_base(p->path);
	int line = ui_line_height();
	ui_font(font_size + 2);
	ui_text(padding * 2, padding * 2, name, width - 4 * padding, colour_text);
	ui_font(font_size);
	if (slot->state == SLOT_LOADING) {
		ui_text(padding * 2, padding * 2 + line * 2, "Reading the picture\xe2\x80\xa6", width - 4 * padding, colour_dim);
	} else {
		ui_text(padding * 2, padding * 2 + line * 2, slot->error, width - 4 * padding, colour_dim);
	}
	core_draw_status(slot->state == SLOT_LOADING ? "Reading" : "Cannot show it");
}

/* --- Input -------------------------------------------------------------------------------------------------------------- */

static bool pic_key(void *state, xkb_keysym_t sym, const char *text, unsigned mods) {
	struct pic *p = state;
	(void)text;
	if (p->slot->state != SLOT_READY) {
		return false;
	}
	if (p->notice[0] != '\0') {
		p->notice[0] = '\0';
		core_redraw();
	}
	double cx = p->area_width / 2.0, cy = p->area_height / 2.0;
	if ((mods & KEYS_SHIFT) != 0 && (sym == XKB_KEY_Left || sym == XKB_KEY_Right || sym == XKB_KEY_Up || sym == XKB_KEY_Down)) {
		unfit(p);
		double step = (sym == XKB_KEY_Left || sym == XKB_KEY_Right ? p->area_width : p->area_height) / 8.0;
		double dx = sym == XKB_KEY_Left ? -step : sym == XKB_KEY_Right ? step : 0;
		double dy = sym == XKB_KEY_Up ? -step : sym == XKB_KEY_Down ? step : 0;
		double ix, iy;
		to_picture(p, dx, dy, p->zoom, &ix, &iy);
		p->centre_x += ix;
		p->centre_y += iy;
		core_redraw();
		return true;
	}
	if ((mods & ~(unsigned)KEYS_SHIFT) != 0) {
		return false;
	}
	switch (sym) {
	case XKB_KEY_plus:
	case XKB_KEY_equal:
	case XKB_KEY_KP_Add:
		zoom_by(p, zoom_step, cx, cy);
		break;
	case XKB_KEY_minus:
	case XKB_KEY_KP_Subtract:
		zoom_by(p, 1.0 / zoom_step, cx, cy);
		break;
	case XKB_KEY_0:
		p->fit = true;
		break;
	case XKB_KEY_1:
		p->fit = true;
		unfit(p);
		p->zoom = 1;
		break;
	case XKB_KEY_z:
		if (p->fit) {
			unfit(p);
			p->zoom = 1;
		} else {
			p->fit = true;
		}
		break;
	case XKB_KEY_f: {
		int w, h;
		turned_size(p, &w, &h);
		if (p->area_width <= 0 || p->area_height <= 0) {
			break; /* nothing to fill */
		}
		p->fit = true;
		unfit(p);
		p->zoom = MAX((double)p->area_width / w, (double)p->area_height / h);
		break;
	}
	case XKB_KEY_r:
		p->rotation = (p->rotation + 1) & 3;
		break;
	case XKB_KEY_R:
		p->rotation = (p->rotation + 3) & 3;
		break;
	case XKB_KEY_p:
		p->paused = !p->paused;
		if (p->paused) {
			core_timer(0);
		} else {
			animate(p);
		}
		break;
	case XKB_KEY_Delete: {
		char *stored = NULL;
		char *path = strdup(p->path);
		if (path != NULL && trash_put(path, &stored, NULL, time(NULL))) {
			free(stored);
			free(path);
			core_remove_current();
			return true; /* this picture is gone from under us */
		}
		snprintf(p->notice, sizeof(p->notice), "Not moved to the trash: %s",
			errno == EXDEV ? "there is none on its drive" : strerror(errno));
		say("delete failed: %s", p->notice);
		free(path);
		break;
	}
	default:
		return false;
	}
	core_redraw();
	return true;
}

static void pic_timer(void *state) {
	struct pic *p = state;
	if (p->slot->state == SLOT_READY && p->slot->frames > 1 && !p->paused) {
		core_redraw();
		/* Nobody can see it: no more timers until it is drawn again. */
		p->held = core_suspended();
		if (p->held) {
			say("animation held"); /* for the tests */
		} else {
			p->frame = (p->frame + 1) % p->slot->frames;
			animate(p);
		}
	}
}

static bool pic_button(void *state, int x, int y, unsigned button, bool pressed, unsigned mods) {
	struct pic *p = state;
	(void)mods;
	if (p->slot->state != SLOT_READY || button != 0x110 /* BTN_LEFT */) {
		return false;
	}
	if (!pressed) {
		p->dragging = false;
		core_cursor(SEAT_CURSOR_DEFAULT);
		return true;
	}
	long long now = now_ms();
	if (now - p->click_time < 350) {
		/* A double click is fit and 100% by turns, at the point clicked. */
		if (p->fit) {
			double px = ui_px(x), py = ui_px(y);
			zoom_by(p, 1.0 / MAX(fit_zoom(p), 1e-6), px, py);
			p->zoom = 1;
			clamp_centre(p, 1);
		} else {
			p->fit = true;
		}
		p->click_time = 0;
		core_redraw();
		return true;
	}
	p->click_time = now;
	p->dragging = true;
	p->drag_x = ui_px(x);
	p->drag_y = ui_px(y);
	return true;
}

static void pic_motion(void *state, int x, int y, unsigned mods) {
	struct pic *p = state;
	(void)mods;
	if (!p->dragging || p->slot->state != SLOT_READY) {
		return;
	}
	int px = ui_px(x), py = ui_px(y);
	unfit(p);
	double ix, iy;
	to_picture(p, p->drag_x - px, p->drag_y - py, p->zoom, &ix, &iy);
	p->centre_x += ix;
	p->centre_y += iy;
	clamp_centre(p, p->zoom);
	p->drag_x = px;
	p->drag_y = py;
	core_redraw();
}

static bool pic_scroll(void *state, int x, int y, int delta, bool wheel, unsigned mods) {
	struct pic *p = state;
	if (p->slot->state != SLOT_READY) {
		return false;
	}
	if (wheel) {
		/* The wheel zooms, about the pointer. */
		zoom_by(p, pow(zoom_wheel, -delta), ui_px(x), ui_px(y));
	} else if ((mods & KEYS_CTRL) != 0) {
		zoom_by(p, pow(1.01, -delta), ui_px(x), ui_px(y));
	} else {
		/* A finger moves the picture. */
		unfit(p);
		double ix, iy;
		to_picture(p, 0, delta, p->zoom, &ix, &iy);
		p->centre_x += ix;
		p->centre_y += iy;
		clamp_centre(p, p->zoom);
	}
	core_redraw();
	return true;
}

static void pic_info(void *state, struct infobuf *out) {
	struct pic *p = state;
	struct slot *slot = p->slot;
	if (slot->state != SLOT_READY) {
		return;
	}
	info_add(out, "Format", "%s", slot->format);
	info_add(out, "Size", "%d \xc3\x97 %d pixels (%.1f megapixels)", slot->width, slot->height,
		(double)slot->width * slot->height / 1e6);
	if (slot->depth[0] != '\0') {
		info_add(out, "Depth", "%s", slot->depth);
	}
	info_add(out, "Transparency", "%s", slot->alpha ? "yes" : "no");
	if (slot->frames > 1) {
		int total = 0;
		for (int i = 0; i < slot->frames; i++) {
			total += slot->delays[i];
		}
		info_add(out, "Animation", "%d frames, %.1f s", slot->frames, total / 1000.0);
	}
	/* Exif, as the child made it: "Label\tvalue" lines. */
	char details[sizeof(slot->details)];
	snprintf(details, sizeof(details), "%s", slot->details);
	for (char *line = details, *next; line != NULL && *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next++ = '\0';
		}
		char *tab = strchr(line, '\t');
		if (tab != NULL) {
			*tab = '\0';
			info_add(out, line, "%s", tab + 1);
		}
	}
}

const struct renderer renderer_image = {
	.name = "image",
	.open = pic_open,
	.close = pic_close,
	.draw = pic_draw,
	.key = pic_key,
	.button = pic_button,
	.motion = pic_motion,
	.scroll = pic_scroll,
	.timer = pic_timer,
	.info = pic_info,
};

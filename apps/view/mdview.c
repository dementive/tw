#define _GNU_SOURCE
#include <ctype.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/draw.h"
#include "../common/path.h"
#include "../common/ui.h"
#include "../common/win.h"
#include "config.h"
#include "core.h"
#include "decode.h"
#include "markdown.h"
#include "mdview.h"
#include "reader.h"
#include "say.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

struct mdview {
	char *path;
	struct md_doc doc;
	struct md_page page;
	bool laid_out;
	int built_width, built_text, built_code;   /* what the page is laid out for, in pixels */
	int scroll;                                /* of the top of the window in the page, in pixels */
	int area_x, area_y, area_w, area_h;        /* the window's rectangle as last drawn, in pixels */
	int column_x;                              /* the page's left in the window, in pixels */
	int pending;                               /* a touchpad's scroll not yet a line, in pixels */
	int hover;                                 /* the item the pointer is over that is a link, or -1 */
	int shape;                                 /* the pointer's: 0 the arrow, 1 a hand over a link, 2 a bar over text */
	size_t sel_anchor, sel_caret;              /* the words selected, in the page's plain text */
	bool selecting;                            /* the button is down and dragging */
	long long click_time;
	size_t click_at;
	int clicks;
	size_t match_from, match_to;
	bool matched;
	size_t keep_source;                        /* the place to show again after a new layout */
	bool keep;
	bool live;                                 /* the caret's block is shown as it is written */
	char *live_text;                           /* the text, which the page's items point into */
	size_t live_length;
	size_t live_start, live_end;
	enum md_live_kind live_kind;
	size_t live_caret, live_anchor;
	int want_x;                                /* the column Up and Down keep to, in pixels from the page's left; -1 for none */
	bool task_hit;                             /* the last press was on a task's box */
	size_t task_offset;
};

/* --- The fonts ------------------------------------------------------------------------------ */

static int face_ids[5];   /* the font each face is drawn in: 0 is the viewer's own (monospace) */
static bool faces_ready;

static void faces_open(void) {
	if (faces_ready) {
		return;
	}
	faces_ready = true;
	char name[96];
	static const char *const styles[4] = {"", ":bold", ":italic", ":bold:italic"};
	for (int i = 0; i < 4; i++) {
		snprintf(name, sizeof(name), "%s%s", prose_font, styles[i]);
		face_ids[i] = font_add(name);
	}
	face_ids[MF_CODE] = 0;
}

static void face_use(enum md_face face, int size) {
	font_use(face_ids[face]);
	font_size_set(size);
}

static int measure_width(void *context, enum md_face face, int size, const char *text, size_t length) {
	(void)context;
	face_use(face, size);
	return ui_run_width64(text, length);
}

static int measure_ascent(void *context, enum md_face face, int size) {
	(void)context;
	face_use(face, size);
	return font_ascent();
}

static int measure_height(void *context, enum md_face face, int size) {
	(void)context;
	face_use(face, size);
	return font_line_height();
}

static void selection_draw(const struct mdview *view, const struct md_item *item, const struct md_item *next, int ix, int iy);
static void live_selection_draw(const struct mdview *view, const struct md_item *item, const struct md_item *next, int ix, int iy);
static void live_caret_draw(struct mdview *view);
static bool selected(const struct mdview *view);
static char *selection_text(const struct mdview *view, size_t *length);
static size_t plain_at(struct mdview *view, int px, int py);
static int line_step(const struct mdview *view);

/* --- Pictures --------------------------------------------------------------------------------- */

/*
 * A picture in a page is decoded in a child, as in the picture renderer, and scaled down there to no more
 * than a page's width twice over; one that is local and not yet asked for starts when it first comes on the
 * screen, three at a time. One from the web is not fetched (the page shows its description): nothing here
 * talks to a network.
 */
enum {
	images_max = 24,
	images_loading_max = 3,
	images_memory_max = 160 << 20,
};

struct mdimage {
	char *path;
	enum { IMG_NONE, IMG_LOADING, IMG_READY, IMG_FAILED } state;
	pid_t pid;
	int socket;
	uint32_t *pixels;
	size_t map_size;
	int width, height;
	unsigned long round; /* of the last page laid out that names it */
};

static struct mdimage images[images_max];
static unsigned long image_round;       /* one more with each page laid out */
static struct mdview *image_owner;      /* whose pictures these are: one page at a time */
static int image_decode_width;          /* for the child, set before it is started */

struct image_result {
	int ok, width, height;
	char error[160];
};

static void image_child(const char *path, int socket) {
	struct decoded decoded;
	struct image_result result = {0};
	char error[160];
	int fd = -1;
	if (!decode_file(path, &decoded, error, sizeof(error))) {
		snprintf(result.error, sizeof(result.error), "%s", error);
	} else {
		/* The first frame, boxed down to the width wanted. */
		int w = decoded.width, h = decoded.height, factor = 1;
		while (w / factor > image_decode_width && image_decode_width > 0) {
			factor++;
		}
		int out_w = MAX(1, w / factor), out_h = MAX(1, h / factor);
		uint32_t *pixels = malloc((size_t)out_w * (size_t)out_h * 4);
		if (pixels != NULL) {
			for (int y = 0; y < out_h; y++) {
				for (int x = 0; x < out_w; x++) {
					uint64_t a = 0, r = 0, g = 0, b = 0, count = 0;
					for (int sy = y * factor; sy < MIN(h, (y + 1) * factor); sy++) {
						for (int sx = x * factor; sx < MIN(w, (x + 1) * factor); sx++) {
							uint32_t p = decoded.pixels[(size_t)sy * (size_t)w + (size_t)sx], alpha = p >> 24;
							a += alpha;
							r += (p >> 16 & 0xff) * alpha;
							g += (p >> 8 & 0xff) * alpha;
							b += (p & 0xff) * alpha;
							count++;
						}
					}
					pixels[(size_t)y * (size_t)out_w + (size_t)x] = a == 0 ? 0 :
						(uint32_t)(a / count) << 24 | (uint32_t)(r / a) << 16 | (uint32_t)(g / a) << 8 | (uint32_t)(b / a);
				}
			}
			fd = memfd_create("tw-view-md-image", MFD_CLOEXEC | MFD_ALLOW_SEALING);
			size_t bytes = (size_t)out_w * (size_t)out_h * 4, done = 0;
			bool ok = fd >= 0;
			while (ok && done < bytes) {
				ssize_t wrote = write(fd, (const char *)pixels + done, bytes - done);
				ok = wrote > 0;
				done += ok ? (size_t)wrote : 0;
			}
			if (ok) {
				result.ok = 1;
				result.width = out_w;
				result.height = out_h;
			}
			free(pixels);
		}
		if (!result.ok) {
			snprintf(result.error, sizeof(result.error), "Could not hand the picture over");
		}
	}
	reader_reply(socket, &result, sizeof(result), result.ok ? fd : -1);
}

static void image_drop(struct mdimage *image) {
	if (image->state == IMG_LOADING) {
		core_watch(image->socket, NULL);
		reader_cancel(image->socket, image->pid);
	}
	if (image->pixels != NULL) {
		munmap(image->pixels, image->map_size);
	}
	free(image->path);
	memset(image, 0, sizeof(*image));
}

static void images_clear(void) {
	for (int i = 0; i < images_max; i++) {
		image_drop(&images[i]);
	}
}

/* Where the picture is, for an address the document gives: a file; NULL for what is not one. */
static char *image_path(const struct mdview *view, const char *url) {
	if (strstr(url, "://") != NULL || strncmp(url, "data:", 5) == 0 || strncmp(url, "mailto:", 7) == 0) {
		return NULL;
	}
	char clean[4096];
	size_t used = 0;
	for (const char *at = url; *at != '\0' && *at != '#' && *at != '?' && used + 1 < sizeof(clean); at++) {
		if (at[0] == '%' && isxdigit((unsigned char)at[1]) && isxdigit((unsigned char)at[2])) {
			char hex[3] = {at[1], at[2], '\0'};
			clean[used++] = (char)strtol(hex, NULL, 16);
			at += 2;
		} else {
			clean[used++] = *at;
		}
	}
	clean[used] = '\0';
	if (used == 0) {
		return NULL;
	}
	if (clean[0] == '/') {
		return strdup(clean);
	}
	char *folder = path_parent(view->path);
	char *full = folder != NULL ? path_join(folder, clean) : NULL;
	free(folder);
	return full;
}

/* The place of the picture at `path`. With `make` one is given it if there is one: a free one, or that of a picture
 * the page has not named for the longest, neither in this layout nor in the last. A name being typed is a picture
 * with every letter. */
static struct mdimage *image_find(const char *path, bool make) {
	for (int i = 0; i < images_max; i++) {
		if (images[i].path != NULL && strcmp(images[i].path, path) == 0) {
			return &images[i];
		}
	}
	if (!make) {
		return NULL;
	}
	struct mdimage *place = NULL;
	for (int i = 0; i < images_max; i++) {
		if (images[i].path == NULL) {
			place = &images[i];
			break;
		}
		if (images[i].round + 1 < image_round && (place == NULL || images[i].round < place->round)) {
			place = &images[i];
		}
	}
	if (place != NULL) {
		image_drop(place);
		place->path = strdup(path);
		place->socket = -1;
	}
	return place;
}

static size_t images_held(void) {
	size_t total = 0;
	for (int i = 0; i < images_max; i++) {
		total += images[i].state == IMG_READY ? images[i].map_size : 0;
	}
	return total;
}

static void image_ready(void) {
	bool changed = false;
	for (int i = 0; i < images_max; i++) {
		struct mdimage *image = &images[i];
		if (image->state != IMG_LOADING) {
			continue;
		}
		struct image_result result;
		int fd = -1;
		int got = reader_receive(image->socket, image->pid, &result, sizeof(result), &fd);
		if (got == 0) {
			continue;
		}
		core_watch(image->socket, NULL);
		image->socket = -1;
		image->pid = 0;
		image->state = IMG_FAILED;
		if (got > 0 && result.ok && fd >= 0 && result.width > 0 && result.height > 0) {
			size_t bytes = 0;
			void *map = reader_map(fd, &bytes, (size_t)images_memory_max - MIN(images_held(), (size_t)images_memory_max),
				(size_t)result.width, (size_t)result.height, 4);
			if (map != MAP_FAILED) {
				image->pixels = map;
				image->map_size = bytes;
				image->width = result.width;
				image->height = result.height;
				image->state = IMG_READY;
				say("md image ready");
			}
		}
		if (fd >= 0) {
			close(fd);
		}
		changed = true;
	}
	if (changed && image_owner != NULL) {
		/* Their sizes are known now: the page is laid out again, where it was. */
		image_owner->laid_out = false;
		core_redraw();
	}
}

/* Starts decoding the picture at `path` if it is time to. */
static void image_start(struct mdview *view, struct mdimage *image) {
	(void)view;
	int loading = 0;
	for (int i = 0; i < images_max; i++) {
		loading += images[i].state == IMG_LOADING;
	}
	if (image->state != IMG_NONE || loading >= images_loading_max) {
		return;
	}
	struct stat info;
	if (stat(image->path, &info) != 0 || !S_ISREG(info.st_mode) || !decode_supported(image->path) ||
			!reader_start(image->path, image_child, &image->pid, &image->socket)) {
		/* Nothing else will draw again: the page is set out once more, with the description in the picture's place. */
		image->state = IMG_FAILED;
		image_owner->laid_out = false;
		core_redraw();
		return;
	}
	image->state = IMG_LOADING;
	core_watch(image->socket, image_ready);
}

static enum md_image_state measure_image(void *context, const char *url, int *width, int *height) {
	struct mdview *view = context;
	char *path = image_path(view, url);
	if (path == NULL) {
		return MD_IMAGE_FAILED;
	}
	struct mdimage *image = image_find(path, true);
	free(path);
	if (image != NULL) {
		image->round = image_round;
	}
	if (image == NULL || image->state == IMG_FAILED) {
		return MD_IMAGE_FAILED;
	}
	if (image->state == IMG_READY) {
		*width = image->width;
		*height = image->height;
		return MD_IMAGE_READY;
	}
	return MD_IMAGE_UNKNOWN;
}

/* Draws a picture scaled into the box, over what is there. */
static void image_draw(const struct mdimage *image, int x, int y, int width, int height, int clip_top, int clip_bottom) {
	struct picture *canvas = ui_canvas();
	for (int row = MAX(0, clip_top - y); row < height && y + row < clip_bottom; row++) {
		if (y + row < 0 || y + row >= canvas->height) {
			continue;
		}
		/* Bilinear: where the row is in the picture, and its two neighbours. */
		double fy = ((double)row + 0.5) * image->height / height - 0.5;
		int y0 = MIN(MAX((int)floor(fy), 0), image->height - 1), y1 = MIN(y0 + 1, image->height - 1);
		double wy = MIN(MAX(fy - y0, 0.0), 1.0);
		for (int col = 0; col < width; col++) {
			int px = x + col;
			if (px < 0 || px >= canvas->width) {
				continue;
			}
			double fx = ((double)col + 0.5) * image->width / width - 0.5;
			int x0 = MIN(MAX((int)floor(fx), 0), image->width - 1), x1 = MIN(x0 + 1, image->width - 1);
			double wx = MIN(MAX(fx - x0, 0.0), 1.0);
			uint32_t p00 = image->pixels[(size_t)y0 * (size_t)image->width + (size_t)x0];
			uint32_t p10 = image->pixels[(size_t)y0 * (size_t)image->width + (size_t)x1];
			uint32_t p01 = image->pixels[(size_t)y1 * (size_t)image->width + (size_t)x0];
			uint32_t p11 = image->pixels[(size_t)y1 * (size_t)image->width + (size_t)x1];
			double a = 0, r = 0, g = 0, b = 0;
			const uint32_t samples[4] = {p00, p10, p01, p11};
			const double weights[4] = {(1 - wx) * (1 - wy), wx * (1 - wy), (1 - wx) * wy, wx * wy};
			for (int k = 0; k < 4; k++) {
				double alpha = (samples[k] >> 24) * weights[k];
				a += alpha;
				r += (samples[k] >> 16 & 0xff) * alpha;
				g += (samples[k] >> 8 & 0xff) * alpha;
				b += (samples[k] & 0xff) * alpha;
			}
			if (a < 1.0) {
				continue;
			}
			uint32_t *under = &canvas->pixels[(size_t)(y + row) * (size_t)canvas->width + (size_t)px];
			double cover = a / 255.0;
			uint32_t mixed = 0;
			double over[3] = {r / a, g / a, b / a};
			for (int c = 0; c < 3; c++) {
				uint32_t shift = (uint32_t)(16 - 8 * c);
				double below = (*under >> shift) & 0xff;
				mixed |= (uint32_t)(below * (1 - cover) + over[c] * cover + 0.5) << shift;
			}
			*under = mixed;
		}
	}
}

/* --- Opening ---------------------------------------------------------------------------------- */

struct mdview *mdview_open(const char *path, const char *text, size_t length) {
	struct mdview *view = calloc(1, sizeof(*view));
	if (view == NULL) {
		return NULL;
	}
	view->path = strdup(path);
	view->hover = -1;
	view->want_x = -1;
	if (view->path == NULL || !md_doc_read(&view->doc, text, length)) {
		mdview_close(view);
		return NULL;
	}
	return view;
}

void mdview_close(struct mdview *view) {
	if (view == NULL) {
		return;
	}
	if (image_owner == view) {
		images_clear();
		image_owner = NULL;
	}
	md_page_free(&view->page);
	md_doc_free(&view->doc);
	free(view->live_text);
	free(view->path);
	free(view);
}

bool mdview_reload(struct mdview *view, const char *text, size_t length) {
	struct md_doc doc;
	if (!md_doc_read(&doc, text, length)) {
		return false;
	}
	if (view->laid_out) {
		view->keep_source = md_page_source_at(&view->page, view->scroll);
		view->keep = true;
	}
	md_page_free(&view->page);
	md_doc_free(&view->doc);
	view->doc = doc;
	view->laid_out = false;
	view->matched = false;
	view->sel_anchor = view->sel_caret = 0;
	view->hover = -1;
	core_redraw();
	return true;
}

/* --- Laying out and drawing -------------------------------------------------------------------- */

static void layout_if_needed(struct mdview *view, int width, int text_px, int code_px) {
	if (view->laid_out && view->built_width == width && view->built_text == text_px && view->built_code == code_px) {
		return;
	}
	faces_open();
	if (view->laid_out && !view->keep) {
		view->keep_source = md_page_source_at(&view->page, view->scroll);
		view->keep = true;
	}
	md_page_free(&view->page);
	struct md_metrics metrics = {.context = view, .width64 = measure_width, .ascent = measure_ascent, .line_height = measure_height,
		.image = measure_image, .text_size = text_px, .code_size = code_px, .width = width};
	struct md_live live = {.source = view->live_text, .length = view->live_length, .start = view->live_start,
		.end = view->live_end, .kind = view->live_kind};
	image_round++;
	view->laid_out = md_layout(&view->doc, &metrics, view->live ? &live : NULL, &view->page);
	view->built_width = width;
	view->built_text = text_px;
	view->built_code = code_px;
	if (view->keep) {
		view->scroll = md_page_y_of_source(&view->page, view->keep_source);
		view->keep = false;
	}
	view->hover = -1;
}

/* The page laid out now, if a change made it wait for the next drawing: for what is asked of it between two. */
static void relayout_now(struct mdview *view) {
	if (!view->laid_out && view->built_width > 0) {
		layout_if_needed(view, view->built_width, view->built_text, view->built_code);
	}
}

static int max_scroll(const struct mdview *view) {
	return MAX(0, view->page.height + ui_px(padding * 2) - view->area_h);
}

static void scroll_to(struct mdview *view, int y) {
	view->scroll = MIN(MAX(y, 0), max_scroll(view));
	core_redraw();
}

/* A rectangle with its corners cut round, in pixels. */
static void fill_round(int x, int y, int width, int height, int radius, uint32_t colour) {
	radius = MIN(radius, MIN(width, height) / 2);
	for (int row = 0; row < height; row++) {
		int inset = 0;
		int from_edge = MIN(row, height - 1 - row);
		if (from_edge < radius) {
			int dy = radius - from_edge;
			inset = radius - (int)sqrt((double)(radius * radius - dy * dy) + 0.5);
		}
		ui_fill_px(x + inset, y + row, width - 2 * inset, 1, colour);
	}
}

void mdview_paint(struct mdview *view, int x, int y, int width, int height, int zoom) {
	faces_open();
	int px = ui_px(x), py = ui_px(y), pw = ui_px(x + width) - px, ph = ui_px(y + height) - py;
	int text_size = MAX(6, ui_px(prose_size) * zoom / 100), code_size_px = MAX(6, ui_px(code_size) * zoom / 100);
	int column = MIN(ui_px(md_column) * zoom / 100, pw - 2 * ui_px(padding * 2));
	column = MAX(column, MIN(pw, ui_px(120)));
	layout_if_needed(view, column, text_size, code_size_px);
	view->area_x = px;
	view->area_y = py;
	view->area_w = pw;
	view->area_h = ph;
	view->column_x = px + (pw - column) / 2;
	image_owner = view;
	image_decode_width = column * 2;
	view->scroll = MIN(MAX(view->scroll, 0), max_scroll(view));
	if (!view->laid_out) {
		font_use(0);
		return;
	}
	int top = py + ui_px(padding) - view->scroll;
	const struct md_page *page = &view->page;
	for (size_t i = 0; i < page->item_count; i++) {
		const struct md_item *item = &page->items[i];
		int iy = top + item->y;
		if (iy + item->height < py || iy > py + ph) {
			continue;
		}
		int ix = view->column_x + item->x;
		if (item->kind == MI_RECT) {
			if ((item->flags & MI_ROUND) != 0) {
				fill_round(ix, iy, item->width, item->height, ui_px(4), item->colour);
			} else {
				ui_fill_px(ix, iy, item->width, item->height, item->colour);
			}
		} else if (item->kind == MI_IMAGE) {
			char *path = view->doc.links != NULL && item->picture >= 0 ? image_path(view, view->doc.links[item->picture]) : NULL;
			struct mdimage *image = path != NULL ? image_find(path, false) : NULL;
			free(path);
			if (image != NULL && image->state == IMG_READY) {
				image_draw(image, ix, iy, item->width, item->height, py, py + ph);
			} else {
				if (image != NULL && image->state == IMG_NONE) {
					image_start(view, image);
				}
				fill_round(ix, iy, item->width, item->height, ui_px(4), md_colour_code_back);
				if (item->length > 0) {
					face_use(MF_ITALIC, view->built_text);
					ui_run_px(ix + ui_px(10), iy + item->height / 2 - font_ascent() / 2, item->text, item->length, md_colour_dim);
				}
			}
		} else if (item->kind == MI_TEXT) {
			if (view->live) {
				live_selection_draw(view, item, i + 1 < page->item_count ? &page->items[i + 1] : NULL, ix, iy);
			} else {
				selection_draw(view, item, i + 1 < page->item_count ? &page->items[i + 1] : NULL, ix, iy);
			}
			if (view->matched && md_item_in(page, i, view->match_from, view->match_to)) {
				ui_fill_px(ix - 1, iy, item->width + 2, item->height, colour_match_now);
			}
			face_use(item->face, item->size);
			ui_run_px(ix, iy, item->text, item->length, item->colour);
			int baseline = iy + font_ascent();
			if ((item->flags & MI_UNDERLINE) != 0) {
				ui_fill_px(ix, baseline + MAX(1, item->size / 9), item->width, MAX(1, item->size / 16), item->colour);
			}
			if ((item->flags & MI_STRIKE) != 0) {
				ui_fill_px(ix, baseline - font_ascent() * 3 / 10, item->width, MAX(1, item->size / 16), item->colour);
			}
		}
	}
	if (view->live) {
		live_caret_draw(view);
	}
	font_use(0); /* the viewer's own font again for what the caller draws */
	/* A scrollbar, as the text's. */
	if (page->height + ui_px(padding * 2) > ph) {
		int bar = ph;
		int thumb = MAX(ui_px(24), (int)((double)bar * ph / (page->height + ui_px(padding * 2))));
		int at = max_scroll(view) > 0 ? (int)((double)(bar - thumb) * view->scroll / max_scroll(view)) : 0;
		ui_fill_px(px + pw - ui_px(scrollbar_width + 2), py + at, ui_px(scrollbar_width), thumb, colour_line);
	}
}

int mdview_percent(const struct mdview *view) {
	int most = max_scroll(view);
	return most > 0 ? (int)((long)view->scroll * 100 / most) : 100;
}

/* --- Input -------------------------------------------------------------------------------------- */

static int line_step(const struct mdview *view) {
	return MAX(8, view->built_text * 2);
}

bool mdview_key(struct mdview *view, xkb_keysym_t sym, unsigned mods) {
	if (mods == WIN_CTRL && (sym == XKB_KEY_a || sym == XKB_KEY_A)) {
		view->sel_anchor = 0;
		view->sel_caret = view->page.plain_length;
		core_redraw();
		return true;
	}
	if (mods == WIN_CTRL && (sym == XKB_KEY_c || sym == XKB_KEY_C || sym == XKB_KEY_Insert)) {
		size_t length;
		char *text = selected(view) ? selection_text(view, &length) : NULL;
		if (text != NULL) {
			core_clipboard_set(text, length);
			say("copied page text");
			free(text);
		}
		return true;
	}
	if (mods != 0 && mods != WIN_SHIFT) {
		return false;
	}
	int page = MAX(line_step(view), view->area_h * 9 / 10);
	switch (sym) {
	case XKB_KEY_Down:
	case XKB_KEY_j:
		scroll_to(view, view->scroll + line_step(view));
		return true;
	case XKB_KEY_Up:
	case XKB_KEY_k:
		scroll_to(view, view->scroll - line_step(view));
		return true;
	case XKB_KEY_Page_Down:
	case XKB_KEY_f:
		scroll_to(view, view->scroll + page);
		return true;
	case XKB_KEY_Page_Up:
	case XKB_KEY_b:
		scroll_to(view, view->scroll - page);
		return true;
	case XKB_KEY_Home:
	case XKB_KEY_g:
		scroll_to(view, 0);
		return true;
	case XKB_KEY_End:
	case XKB_KEY_G:
		scroll_to(view, max_scroll(view));
		return true;
	default:
		return false;
	}
}

bool mdview_scroll(struct mdview *view, int delta, bool wheel) {
	if (wheel) {
		scroll_to(view, view->scroll + delta * wheel_lines * line_step(view));
	} else {
		view->pending += delta;
		scroll_to(view, view->scroll + view->pending);
		view->pending = 0;
	}
	return true;
}

/* --- Selecting the words of the page ------------------------------------------------------------------ */

/* Where in the page's plain text a point is: in the word under it, or on the line nearest it. */
static size_t plain_at(struct mdview *view, int px, int py) {
	int top = view->area_y + ui_px(padding) - view->scroll;
	const struct md_item *best = NULL;
	long best_cost = -1;
	for (size_t i = 0; i < view->page.item_count; i++) {
		const struct md_item *item = &view->page.items[i];
		if (item->kind != MI_TEXT || item->length == 0) {
			continue;
		}
		int ix = view->column_x + item->x, iy = top + item->y;
		long dy = py < iy ? iy - py : py >= iy + item->height ? py - (iy + item->height) + 1 : 0;
		long dx = px < ix ? ix - px : px >= ix + item->width ? px - (ix + item->width) + 1 : 0;
		long cost = dy * 100000 + dx;
		if (best == NULL || cost < best_cost) {
			best = item;
			best_cost = cost;
		}
	}
	if (best == NULL) {
		return 0;
	}
	int rel = px - (view->column_x + best->x);
	if (rel <= 0 || (best->flags & MI_LABEL) != 0) {
		return best->plain;
	}
	face_use(best->face, best->size);
	size_t at = 0;
	while (at < best->length) {
		size_t next = at + 1;
		while (next < best->length && ((unsigned char)best->text[next] & 0xc0) == 0x80) {
			next++;
		}
		int before = ui_run_width64(best->text, at), after = ui_run_width64(best->text, next);
		if (rel * 64 < (before + after) / 2) {
			break;
		}
		at = next;
	}
	font_use(0);
	return best->plain + at;
}

static bool selected(const struct mdview *view) {
	return view->sel_anchor != view->sel_caret;
}

static void selection_range(const struct mdview *view, size_t *from, size_t *to) {
	*from = MIN(view->sel_anchor, view->sel_caret);
	*to = MAX(view->sel_anchor, view->sel_caret);
}

/* The words selected, in a new string. */
static char *selection_text(const struct mdview *view, size_t *length) {
	size_t from, to;
	selection_range(view, &from, &to);
	to = MIN(to, view->page.plain_length);
	from = MIN(from, to);
	*length = to - from;
	return view->page.plain != NULL ? strndup(view->page.plain + from, to - from) : NULL;
}

/* The selection's colour behind the part of an item it covers, and the space after it up to the next if the
 * selection goes on into that. */
static void selection_draw(const struct mdview *view, const struct md_item *item, const struct md_item *next, int ix, int iy) {
	size_t from, to;
	selection_range(view, &from, &to);
	if (from == to || (item->flags & MI_LABEL) != 0 || item->plain >= to || item->plain + item->length <= from) {
		return;
	}
	size_t a = from > item->plain ? from - item->plain : 0, b = MIN(to - item->plain, item->length);
	face_use(item->face, item->size);
	int left = ui_run_width64(item->text, a), right = ui_run_width64(item->text, b);
	int width = ((right + 32) >> 6) - ((left + 32) >> 6);
	if (to > item->plain + item->length) {
		if (next != NULL && next->kind == MI_TEXT && next->y == item->y && next->x >= item->x + item->width) {
			width = view->column_x + next->x - (ix + ((left + 32) >> 6)); /* the gap to the next word */
		} else {
			width += ui_px(4); /* a line break inside the selection: a little more on the right */
		}
	}
	ui_fill_px(ix + ((left + 32) >> 6), iy, width, item->height, colour_selection);
}

/* The link under a point in the window, or -1. */
static int link_at(const struct mdview *view, int x, int y) {
	if (!view->laid_out) {
		return -1;
	}
	int px = ui_px(x), py = ui_px(y);
	int top = view->area_y + ui_px(padding) - view->scroll;
	for (size_t i = 0; i < view->page.item_count; i++) {
		const struct md_item *item = &view->page.items[i];
		if ((item->kind != MI_TEXT && item->kind != MI_IMAGE) || item->link < 0) {
			continue;
		}
		int ix = view->column_x + item->x, iy = top + item->y;
		if (px >= ix && px < ix + item->width && py >= iy && py < iy + item->height) {
			return item->link;
		}
	}
	return -1;
}

/* Where a link goes: an anchor on the page, a file beside this one (shown in a viewer of its own), or an
 * address on the web (handed to the program that opens it). */
static void link_follow(struct mdview *view, const char *url) {
	if (url[0] == '#') {
		int y = md_page_y_of_slug(&view->page, url + 1);
		if (y >= 0) {
			scroll_to(view, y);
		}
		return;
	}
	if (strstr(url, "://") != NULL || strncmp(url, "mailto:", 7) == 0) {
		core_spawn((char *[]){"xdg-open", (char *)url, NULL});
		return;
	}
	/* A file: relative to this one, without a #fragment or a ?query, with %20 and the like undone. */
	char clean[4096];
	size_t used = 0;
	for (const char *at = url; *at != '\0' && *at != '#' && *at != '?' && used + 1 < sizeof(clean); at++) {
		if (at[0] == '%' && isxdigit((unsigned char)at[1]) && isxdigit((unsigned char)at[2])) {
			char hex[3] = {at[1], at[2], '\0'};
			clean[used++] = (char)strtol(hex, NULL, 16);
			at += 2;
		} else {
			clean[used++] = *at;
		}
	}
	clean[used] = '\0';
	if (used == 0) {
		return;
	}
	char *folder = path_parent(view->path);
	char *full = clean[0] == '/' ? strdup(clean) : (folder != NULL ? path_join(folder, clean) : NULL);
	free(folder);
	struct stat info;
	if (full != NULL && stat(full, &info) == 0 && S_ISREG(info.st_mode)) {
		core_spawn((char *[]){"tw-view", full, NULL});
	}
	free(full);
}

/* The box of a task under a point (a little round it, to be easier to hit), or false. */
static bool task_at(struct mdview *view, int x, int y, size_t *offset) {
	if (!view->laid_out) {
		return false;
	}
	int px = ui_px(x), py = ui_px(y), slack = ui_px(4);
	int top = view->area_y + ui_px(padding) - view->scroll;
	for (size_t i = 0; i < view->page.item_count; i++) {
		const struct md_item *item = &view->page.items[i];
		if (item->kind != MI_RECT || (item->flags & MI_TASK) == 0) {
			continue;
		}
		int ix = view->column_x + item->x, iy = top + item->y;
		if (px >= ix - slack && px < ix + item->width + slack && py >= iy - slack && py < iy + item->height + slack) {
			*offset = item->source;
			return true;
		}
	}
	return false;
}

bool mdview_task_clicked(struct mdview *view, size_t *offset) {
	if (!view->task_hit) {
		return false;
	}
	view->task_hit = false;
	*offset = view->task_offset;
	return true;
}

void mdview_reveal_source(struct mdview *view, size_t offset) {
	if (!view->laid_out) {
		view->keep_source = offset;
		view->keep = true;
		return;
	}
	int y = md_page_y_of_source(&view->page, offset);
	if (y < view->scroll || y > view->scroll + view->area_h * 7 / 10) {
		scroll_to(view, y - view->area_h / 4);
	}
}

static long long now_ms(void) {
	struct timespec time;
	clock_gettime(CLOCK_MONOTONIC, &time);
	return (long long)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

bool mdview_button(struct mdview *view, int x, int y, unsigned button, bool pressed) {
	if (button != BTN_LEFT) {
		return false;
	}
	if (!pressed) {
		bool was = view->selecting;
		view->selecting = false;
		return was;
	}
	size_t task;
	if (task_at(view, x, y, &task)) {
		view->task_hit = true;
		view->task_offset = task;
		return true;
	}
	int link = link_at(view, x, y);
	if (link >= 0 && (size_t)link < view->doc.link_count) {
		link_follow(view, view->doc.links[link]);
		return true;
	}
	/* Words: a press puts the caret; two make a word selected and three the line. */
	if (!view->laid_out || view->page.plain == NULL) {
		return false;
	}
	size_t at = plain_at(view, ui_px(x), ui_px(y));
	long long now = now_ms();
	view->clicks = view->click_time != 0 && now - view->click_time < 450 && at >= view->click_at - MIN(view->click_at, 3) &&
		at <= view->click_at + 3 ? MIN(view->clicks + 1, 3) : 1;
	view->click_time = now;
	view->click_at = at;
	const char *plain = view->page.plain;
	size_t total = view->page.plain_length;
	if (view->clicks == 2) {
		size_t from = at, to = at;
		while (from > 0 && (isalnum((unsigned char)plain[from - 1]) || plain[from - 1] == '_' || (unsigned char)plain[from - 1] >= 0x80)) {
			from--;
		}
		while (to < total && (isalnum((unsigned char)plain[to]) || plain[to] == '_' || (unsigned char)plain[to] >= 0x80)) {
			to++;
		}
		view->sel_anchor = from;
		view->sel_caret = to;
	} else if (view->clicks == 3) {
		size_t from = at, to = at;
		while (from > 0 && plain[from - 1] != '\n') {
			from--;
		}
		while (to < total && plain[to] != '\n') {
			to++;
		}
		view->sel_anchor = from;
		view->sel_caret = MIN(to + 1, total);
	} else {
		view->sel_anchor = view->sel_caret = at;
	}
	view->selecting = true;
	view->matched = false;
	core_redraw();
	return true;
}

void mdview_motion(struct mdview *view, int x, int y) {
	if (view->selecting) {
		/* Dragging past the top or the bottom takes the page along. */
		if (ui_px(y) < view->area_y) {
			scroll_to(view, view->scroll - line_step(view) / 2);
		} else if (ui_px(y) > view->area_y + view->area_h) {
			scroll_to(view, view->scroll + line_step(view) / 2);
		}
		view->sel_caret = plain_at(view, ui_px(x), ui_px(y));
		core_redraw();
	}
	int shape = link_at(view, x, y) >= 0 ? 1 : 2;
	if (view->laid_out && shape == 2 && ui_px(x) < view->column_x - ui_px(padding)) {
		shape = 0;
	}
	if (shape != view->shape) {
		view->shape = shape;
		core_cursor(shape == 1 ? WIN_CURSOR_POINTER : shape == 2 ? WIN_CURSOR_TEXT : WIN_CURSOR_DEFAULT);
	}
}

/* --- The page as the place to write ------------------------------------------------------------------- */

bool mdview_live_set(struct mdview *view, const char *text, size_t length, size_t caret, size_t anchor) {
	if (text == NULL && view->live_text == NULL) {
		return true; /* nothing to go on from */
	}
	bool text_changed = text != NULL;
	if (text == NULL) {
		length = view->live_length;
	}
	size_t start, end;
	enum md_live_kind kind;
	const char *use = text;
	char *copy = NULL;
	if (text_changed) {
		copy = malloc(length + 1);
		if (copy == NULL) {
			return false;
		}
		memcpy(copy, text, length);
		copy[length] = '\0';
		use = copy;
	} else {
		use = view->live_text;
	}
	if (!md_region(use, length, caret, &start, &end, &kind)) {
		free(copy);
		return true;
	}
	bool region_changed = text_changed || start != view->live_start || end != view->live_end || kind != view->live_kind;
	if (region_changed) {
		if (text_changed) {
			struct md_doc doc;
			if (!md_doc_read(&doc, use, length)) {
				free(copy);
				return false;
			}
			if (view->laid_out && !view->keep) {
				view->keep_source = md_page_source_at(&view->page, view->scroll);
				view->keep = true;
			}
			md_page_free(&view->page);
			md_doc_free(&view->doc);
			view->doc = doc;
			free(view->live_text);
			view->live_text = copy;
			view->live_length = length;
			view->matched = false;
		} else if (view->laid_out && !view->keep) {
			view->keep_source = md_page_source_at(&view->page, view->scroll);
			view->keep = true;
		}
		view->live_start = start;
		view->live_end = end;
		view->live_kind = kind;
		view->laid_out = false;
	}
	view->live = true;
	if (caret != view->live_caret) {
		view->live_caret = caret;
	}
	view->live_anchor = anchor;
	return true;
}

void mdview_live_off(struct mdview *view) {
	if (view->live) {
		view->live = false;
		md_page_free(&view->page);   /* its items point into the text */
		free(view->live_text);
		view->live_text = NULL;
		view->laid_out = false;
		core_redraw();
	}
}

static int baseline_of(const struct md_item *item) {
	face_use(item->face, item->size);
	int ascent = font_ascent();
	font_use(0);
	return item->y + ascent;
}

/* How wide the first `count` bytes of a text item are, in pixels. */
static int prefix_width(const struct md_item *item, size_t count) {
	face_use(item->face, item->size);
	int w = ui_run_width64(item->text, MIN(count, item->length));
	font_use(0);
	return (w + 32) >> 6;
}

/* The item the caret is in, and how many bytes into it. */
static const struct md_item *caret_item(const struct mdview *view, size_t caret, size_t *into) {
	const struct md_item *fallback = NULL;
	for (size_t i = 0; i < view->page.item_count; i++) {
		const struct md_item *item = &view->page.items[i];
		if (item->kind != MI_TEXT || (item->flags & MI_EDIT) == 0) {
			continue;
		}
		if (caret >= item->source && caret < item->source + item->length) {
			*into = caret - item->source;
			return item;
		}
		if (caret == item->source + item->length) {
			fallback = item;
		}
	}
	if (fallback != NULL) {
		*into = fallback->length;
	}
	return fallback;
}

static void live_caret_draw(struct mdview *view) {
	size_t into;
	const struct md_item *item = view->laid_out ? caret_item(view, view->live_caret, &into) : NULL;
	if (item == NULL) {
		return;
	}
	int top = view->area_y + ui_px(padding) - view->scroll;
	int x = view->column_x + item->x + prefix_width(item, into), y = top + item->y;
	ui_fill_px(x, y, MAX(1, ui_px(2)), item->height, colour_caret);
}

/* The selection over an item of the page, from the places in the source it covers. */
static void live_selection_draw(const struct mdview *view, const struct md_item *item, const struct md_item *next, int ix, int iy) {
	size_t from = MIN(view->live_anchor, view->live_caret), to = MAX(view->live_anchor, view->live_caret);
	if (from == to) {
		return;
	}
	size_t a, b;
	if ((item->flags & MI_EXACT) != 0) {
		if (item->source >= to || item->source + item->length <= from) {
			return;
		}
		a = from > item->source ? from - item->source : 0;
		b = MIN(to - item->source, item->length);
	} else {
		if (item->source < from || item->source >= to) {
			return;
		}
		a = 0;
		b = item->length;
	}
	int left = prefix_width(item, a), right = prefix_width(item, b);
	int width = right - left;
	size_t item_end = (item->flags & MI_EXACT) != 0 ? item->source + item->length : item->source + 1;
	if (to > item_end && b == item->length) {
		if (next != NULL && next->kind == MI_TEXT && next->y == item->y && next->x >= item->x + item->width) {
			width = view->column_x + next->x - (ix + left);
		} else if (item->length > 0) {
			width += ui_px(4);
		}
	}
	if (width > 0) {
		ui_fill_px(ix + left, iy, width, item->height, colour_selection);
	}
}

/* Where a point is: the item nearest it, and the byte of it. */
size_t mdview_live_offset_at(struct mdview *view, int x, int y) {
	relayout_now(view);
	int px = ui_px(x), py = ui_px(y), top = view->area_y + ui_px(padding) - view->scroll;
	const struct md_item *best = NULL;
	long best_cost = -1;
	for (size_t i = 0; i < view->page.item_count; i++) {
		const struct md_item *item = &view->page.items[i];
		if (item->kind != MI_TEXT || (item->length == 0 && (item->flags & MI_EDIT) == 0)) {
			continue;
		}
		int ix = view->column_x + item->x, iy = top + item->y;
		long dy = py < iy ? iy - py : py >= iy + item->height ? py - (iy + item->height) + 1 : 0;
		long dx = px < ix ? ix - px : px >= ix + item->width ? px - (ix + item->width) + 1 : 0;
		long cost = dy * 100000 + dx;
		if (best == NULL || cost < best_cost) {
			best = item;
			best_cost = cost;
		}
	}
	if (best == NULL) {
		return view->live_caret;
	}
	if ((best->flags & MI_EXACT) == 0) {
		return best->source;
	}
	int rel = px - (view->column_x + best->x);
	size_t at = 0;
	if (rel > 0) {
		face_use(best->face, best->size);
		while (at < best->length) {
			size_t next = at + 1;
			while (next < best->length && ((unsigned char)best->text[next] & 0xc0) == 0x80) {
				next++;
			}
			int before = ui_run_width64(best->text, at), after = ui_run_width64(best->text, next);
			if (rel * 64 < (before + after) / 2) {
				break;
			}
			at = next;
		}
		font_use(0);
	}
	return best->source + at;
}

void mdview_live_column_reset(struct mdview *view) {
	view->want_x = -1;
}

bool mdview_live_vertical(struct mdview *view, int direction, int distance, size_t *to) {
	relayout_now(view);
	size_t into;
	const struct md_item *here = view->laid_out ? caret_item(view, view->live_caret, &into) : NULL;
	if (here == NULL) {
		return false;
	}
	int base = baseline_of(here);
	if (view->want_x < 0) {
		view->want_x = here->x + prefix_width(here, into);
	}
	/* The row that way: the nearest baseline beyond this one, or the one nearest `distance` away. */
	int target = 0;
	long best_gap = -1;
	bool found = false;
	int wanted = base + direction * ui_px(distance);
	for (size_t i = 0; i < view->page.item_count; i++) {
		const struct md_item *item = &view->page.items[i];
		if (item->kind != MI_TEXT || (item->length == 0 && (item->flags & MI_EDIT) == 0)) {
			continue;
		}
		int b = baseline_of(item);
		if ((direction > 0 && b <= base + 2) || (direction < 0 && b >= base - 2)) {
			continue;
		}
		long gap = distance > 0 ? labs((long)b - wanted) : labs((long)b - base);
		if (!found || gap < best_gap) {
			found = true;
			best_gap = gap;
			target = b;
		}
	}
	if (!found) {
		return false;
	}
	/* On that row, the item the column is in, or the nearest to it. */
	const struct md_item *best = NULL;
	long best_cost = -1;
	for (size_t i = 0; i < view->page.item_count; i++) {
		const struct md_item *item = &view->page.items[i];
		if (item->kind != MI_TEXT || (item->length == 0 && (item->flags & MI_EDIT) == 0) || abs(baseline_of(item) - target) > 2) {
			continue;
		}
		long dx = view->want_x < item->x ? item->x - view->want_x : view->want_x >= item->x + item->width ?
			view->want_x - (item->x + item->width) + 1 : 0;
		if (best == NULL || dx < best_cost) {
			best = item;
			best_cost = dx;
		}
	}
	if (best == NULL) {
		return false;
	}
	size_t at = 0;
	if ((best->flags & MI_EXACT) != 0) {
		int rel = view->want_x - best->x;
		face_use(best->face, best->size);
		while (rel > 0 && at < best->length) {
			size_t next = at + 1;
			while (next < best->length && ((unsigned char)best->text[next] & 0xc0) == 0x80) {
				next++;
			}
			int before = ui_run_width64(best->text, at), after = ui_run_width64(best->text, next);
			if (rel * 64 < (before + after) / 2) {
				break;
			}
			at = next;
		}
		font_use(0);
	}
	*to = best->source + at;
	return true;
}

bool mdview_live_row_bounds(struct mdview *view, size_t *start, size_t *end) {
	relayout_now(view);
	size_t into;
	const struct md_item *here = view->laid_out ? caret_item(view, view->live_caret, &into) : NULL;
	if (here == NULL) {
		return false;
	}
	int base = baseline_of(here);
	size_t first = SIZE_MAX, last = 0;
	for (size_t i = 0; i < view->page.item_count; i++) {
		const struct md_item *item = &view->page.items[i];
		if (item->kind != MI_TEXT || (item->flags & MI_EDIT) == 0 || abs(baseline_of(item) - base) > 2) {
			continue;
		}
		first = MIN(first, item->source);
		/* Blanks that end a wrapped row hang past it: the end is the last word's. */
		size_t n = item->length;
		while (n > 0 && (item->text[n - 1] == ' ' || item->text[n - 1] == '\t') && item->source + n < view->live_end) {
			n--;
		}
		if (n > 0 || item->length == 0) {
			last = MAX(last, item->source + n);
		}
	}
	if (first == SIZE_MAX) {
		return false;
	}
	*start = first;
	*end = MAX(last, first);
	return true;
}

void mdview_live_reveal(struct mdview *view) {
	relayout_now(view);
	size_t into;
	const struct md_item *item = view->laid_out ? caret_item(view, view->live_caret, &into) : NULL;
	if (item == NULL) {
		return;
	}
	int top = ui_px(padding), margin = ui_px(padding) * 2;
	int y0 = item->y + top, y1 = item->y + item->height + top;
	if (y0 - margin < view->scroll) {
		scroll_to(view, y0 - margin);
	} else if (y1 + margin > view->scroll + view->area_h) {
		scroll_to(view, y1 + margin - view->area_h);
	}
}

bool mdview_task_at(struct mdview *view, int x, int y, size_t *offset) {
	return task_at(view, x, y, offset);
}

bool mdview_follow_link_at(struct mdview *view, int x, int y) {
	int link = link_at(view, x, y);
	if (link < 0 || (size_t)link >= view->doc.link_count) {
		return false;
	}
	link_follow(view, view->doc.links[link]);
	return true;
}

/* --- Finding and following the source -------------------------------------------------------------- */

bool mdview_find(struct mdview *view, const char *needle, bool backward, bool from_top) {
	size_t length = strlen(needle);
	const char *plain = view->page.plain;
	size_t total = view->page.plain_length;
	if (length == 0 || plain == NULL || length > total) {
		return false;
	}
	bool fold = true;
	for (const char *c = needle; *c != '\0'; c++) {
		fold = fold && !isupper((unsigned char)*c);
	}
	size_t start = from_top ? 0 : view->matched ? (backward ? view->match_from : view->match_to) : 0;
	if (from_top) {
		/* From the top of the window: the first of the page that is at or after it. */
		int top = view->scroll - ui_px(padding);
		start = 0;
		for (size_t i = 0; i < view->page.item_count; i++) {
			if (view->page.items[i].kind == MI_TEXT && view->page.items[i].y + view->page.items[i].height >= top) {
				start = view->page.items[i].plain;
				break;
			}
		}
	}
	size_t found = (size_t)-1;
	for (int pass = 0; pass < 2 && found == (size_t)-1; pass++) {
		if (!backward) {
			size_t from = pass == 0 ? MIN(start, total) : 0;
			for (size_t i = from; i + length <= total; i++) {
				if (fold ? strncasecmp(plain + i, needle, length) == 0 : strncmp(plain + i, needle, length) == 0) {
					found = i;
					break;
				}
			}
		} else {
			size_t from = pass == 0 ? MIN(start, total) : total;
			for (size_t i = MIN(from, total - length + 1); i-- > 0;) {
				if (fold ? strncasecmp(plain + i, needle, length) == 0 : strncmp(plain + i, needle, length) == 0) {
					found = i;
					break;
				}
			}
		}
	}
	if (found == (size_t)-1) {
		view->matched = false;
		return false;
	}
	view->matched = true;
	view->match_from = found;
	view->match_to = found + length;
	for (size_t i = 0; i < view->page.item_count; i++) {
		if (md_item_in(&view->page, i, found, found + length)) {
			scroll_to(view, MAX(0, view->page.items[i].y - view->area_h / 3));
			break;
		}
	}
	return true;
}

void mdview_find_clear(struct mdview *view) {
	if (view->matched) {
		view->matched = false;
		core_redraw();
	}
}

void mdview_show_source(struct mdview *view, size_t offset) {
	if (view->laid_out) {
		scroll_to(view, md_page_y_of_source(&view->page, offset));
	} else {
		view->keep_source = offset;
		view->keep = true;
	}
}

size_t mdview_source_at_top(const struct mdview *view) {
	return view->laid_out ? md_page_source_at(&view->page, view->scroll) : 0;
}

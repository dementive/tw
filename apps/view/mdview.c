#define _GNU_SOURCE
#include <ctype.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../common/draw.h"
#include "../common/path.h"
#include "../common/ui.h"
#include "../common/win.h"
#include "config.h"
#include "core.h"
#include "markdown.h"
#include "mdview.h"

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
	bool hand;
	size_t match_from, match_to;
	bool matched;
	size_t keep_source;                        /* the place to show again after a new layout */
	bool keep;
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

/* --- Opening ---------------------------------------------------------------------------------- */

struct mdview *mdview_open(const char *path, const char *text, size_t length) {
	struct mdview *view = calloc(1, sizeof(*view));
	if (view == NULL) {
		return NULL;
	}
	view->path = strdup(path);
	view->hover = -1;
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
	md_page_free(&view->page);
	md_doc_free(&view->doc);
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
	struct md_metrics metrics = {.width64 = measure_width, .ascent = measure_ascent, .line_height = measure_height,
		.text_size = text_px, .code_size = code_px, .width = width};
	view->laid_out = md_layout(&view->doc, &metrics, &view->page);
	view->built_width = width;
	view->built_text = text_px;
	view->built_code = code_px;
	if (view->keep) {
		view->scroll = md_page_y_of_source(&view->page, view->keep_source);
		view->keep = false;
	}
	view->hover = -1;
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
		} else if (item->kind == MI_TEXT) {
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

/* The link under a point in the window, or -1. */
static int link_at(const struct mdview *view, int x, int y) {
	if (!view->laid_out) {
		return -1;
	}
	int px = ui_px(x), py = ui_px(y);
	int top = view->area_y + ui_px(padding) - view->scroll;
	for (size_t i = 0; i < view->page.item_count; i++) {
		const struct md_item *item = &view->page.items[i];
		if (item->kind != MI_TEXT || item->link < 0) {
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

bool mdview_button(struct mdview *view, int x, int y, unsigned button, bool pressed) {
	if (button != BTN_LEFT || !pressed) {
		return false;
	}
	int link = link_at(view, x, y);
	if (link < 0 || (size_t)link >= view->doc.link_count) {
		return false;
	}
	link_follow(view, view->doc.links[link]);
	return true;
}

void mdview_motion(struct mdview *view, int x, int y) {
	bool over = link_at(view, x, y) >= 0;
	if (over != view->hand) {
		view->hand = over;
		core_cursor(over ? WIN_CURSOR_POINTER : WIN_CURSOR_DEFAULT);
	}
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

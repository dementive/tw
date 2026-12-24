#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

#include "config.h"
#include "copy.h"
#include "draw.h"
#include "edit.h"
#include "encode.h"
#include "keys.h"
#include "marks.h"
#include "save.h"
#include "say.h"
#include "ui.h"
#include "win.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

enum {
	button = 34,
	row_height = 44, /* of the buttons */
	status_height = 26,
	group_gap = 13,
	swatch = 24,
	text_size = 13,
	letter_size = 9,
	grip_reach = 8,
	margin = 24,     /* round a picture that is smaller than the window */
	said_ms = 3500,
	strip_rows = 64, /* of the picture, drawn at a time as it is saved */
};

/* As in tw-files. */
static const uint32_t color_back = 0x161616;
static const uint32_t color_toolbar = 0x252525;
static const uint32_t color_line = 0x333333;
static const uint32_t color_text = 0xe6e6e6;
static const uint32_t color_dim = 0x8d8d8d;
static const uint32_t color_accent = 0x3d7bd6;
static const uint32_t color_hover = 0x383838;

/* --- What can be done ------------------------------------------------------------ */

enum act {
	ACT_NONE,
	ACT_SELECT, /* the tools, in the order of the bar */
	ACT_ARROW,
	ACT_LINE,
	ACT_BOX,
	ACT_ELLIPSE,
	ACT_PEN,
	ACT_MARKER,
	ACT_TEXT,
	ACT_NUMBER,
	ACT_HIDE,
	ACT_CROP,
	ACT_COLOR,
	ACT_WIDTH = ACT_COLOR + 16,
	ACT_UNDO = ACT_WIDTH + 16,
	ACT_REDO,
	ACT_FORMAT,
	ACT_COPY,
	ACT_SAVE,
	ACT_DONE,
	ACT_ASK_SAVE,
	ACT_ASK_DISCARD,
	ACT_ASK_STAY,
};

static const struct tool {
	xkb_keysym_t key;
	const char *letter, *name, *hint;
	enum mark_kind makes;
} tools[] = {
	[ACT_SELECT] = {XKB_KEY_v, "V", "Select", "Click a mark to move or change it; Delete removes it", 0},
	[ACT_ARROW] = {XKB_KEY_a, "A", "Arrow", "Drag to where it points; Shift keeps it straight", MARK_ARROW},
	[ACT_LINE] = {XKB_KEY_l, "L", "Line", "Drag; Shift keeps it straight", MARK_LINE},
	[ACT_BOX] = {XKB_KEY_r, "R", "Box", "Drag from corner to corner; Shift makes a square", MARK_BOX},
	[ACT_ELLIPSE] = {XKB_KEY_e, "E", "Ellipse", "Drag from corner to corner; Shift makes a circle",
		MARK_ELLIPSE},
	[ACT_PEN] = {XKB_KEY_p, "P", "Pen", "Draw", MARK_PEN},
	[ACT_MARKER] = {XKB_KEY_h, "H", "Highlighter", "Draw over it; Shift keeps it straight", MARK_MARKER},
	[ACT_TEXT] = {XKB_KEY_t, "T", "Text", "Click and type; Shift+Enter begins a line, Enter ends it",
		MARK_TEXT},
	[ACT_NUMBER] = {XKB_KEY_n, "N", "Number", "Click; each is one more than the last", MARK_NUMBER},
	[ACT_HIDE] = {XKB_KEY_b, "B", "Blur",
		"Drag over what nobody is to read; nothing of it is left in the picture", MARK_HIDE},
	[ACT_CROP] = {XKB_KEY_c, "C", "Crop", "Drag what is to be kept; Enter crops, Escape does not", 0},
};

enum format { FORMAT_PNG, FORMAT_JPEG, FORMAT_PDF, formats };
static const char *const format_names[] = {"PNG", "JPEG", "PDF"};
static const char *const format_endings[] = {".png", ".jpg", ".pdf"};

/* --- What there is ---------------------------------------------------------------- */

static const struct edit_picture *base;
static struct history history;
static unsigned long kept;  /* the serial of the step that has been saved */
static bool only_here;
static bool finished;       /* left with "Done" */

static enum act tool = ACT_ARROW;
static size_t color_at, width_at = 1;
static enum format format;
static int font_words;

static int area_top, area_width, area_height; /* the picture's part of the window, in pixels */
static double zoom;         /* 0: not chosen yet */
static bool fitted = true;  /* it follows the window's size */
static double view_x, view_y; /* the pixel of the scaled picture at the area's upper left */

static int pointer_x = -1, pointer_y = -1;
static enum act hover;
static bool asking;

static struct mark *draft;  /* being drawn, or changed */
static long draft_of = -1;  /* the mark it takes the place of */
static long selected = -1;
static enum { IDLE, DRAWING, CHANGING, PULLING_CROP, PANNING } doing;
static int grip;            /* of a box: PICK_...; of a line: 1 and 2 are its ends */
static struct point pressed; /* on the picture */
static int pan_x, pan_y;
static bool typing;
static struct field field;
static bool cropping;
static struct pick_box crop, crop_was; /* `crop_was`: as it began to be pulled */

static char said[160];

static double unit(void) {
	return win_scale() / 120.0;
}

static void tell(const char *text) {
	snprintf(said, sizeof(said), "%s", text);
	say("%s", text);
	win_timer(said_ms);
	win_redraw();
}

static bool unsaved(void) {
	return history_now(&history)->serial != kept || only_here;
}

static void have_kept(void) {
	kept = history_now(&history)->serial;
	only_here = false;
}

/* The part of the picture in the window: all of it while it is cropped. */
static struct pick_box shown(void) {
	return cropping ? (struct pick_box){0, 0, base->width, base->height} :
		history_now(&history)->crop;
}

/* --- Text --------------------------------------------------------------------------- */

static uint8_t *text_cover(const char *text, int size, const struct pick_box *part, int *width,
		int *height) {
	font_use(font_words);
	font_size_set(size);
	int line = font_line_height(), lines = 1, wide = 0;
	for (const char *at = text;;) {
		size_t length = strcspn(at, "\n");
		int long_as = (ui_run_width64(at, length) + 63) / 64;
		wide = long_as > wide ? long_as : wide;
		if (at[length] == '\0') {
			break;
		}
		at += length + 1;
		lines++;
	}
	*width = wide + 2;
	*height = line * lines;
	uint8_t *amount = NULL;
	struct picture drawn = {.fd = -1};
	if (part != NULL) {
		drawn.width = part->width;
		drawn.height = part->height;
		drawn.pixels = calloc((size_t)drawn.width * (size_t)drawn.height, sizeof(uint32_t));
		amount = malloc((size_t)drawn.width * (size_t)drawn.height);
	}
	if (drawn.pixels != NULL && amount != NULL) {
		int y = font_ascent() - part->y;
		for (const char *at = text;; y += line) {
			size_t length = strcspn(at, "\n");
			text_draw(&drawn, 1 - part->x, y, at, length, false, 0xffffff);
			if (at[length] == '\0') {
				break;
			}
			at += length + 1;
		}
		for (size_t i = 0; i < (size_t)drawn.width * (size_t)drawn.height; i++) {
			amount[i] = (uint8_t)drawn.pixels[i];
		}
	}
	free(drawn.pixels);
	font_use(0);
	return amount;
}

/* --- Out of it --------------------------------------------------------------------- */

struct strip {
	uint32_t *pixels;
	int first; /* the row of the picture it begins with; -1: none yet */
	struct pick_box crop;
};

static void strip_row(uint32_t *out, int y, void *data) {
	struct strip *strip = data;
	int width = strip->crop.width;
	if (strip->first < 0 || y < strip->first || y >= strip->first + strip_rows) {
		strip->first = y - y % strip_rows;
		int rows = strip->crop.height - strip->first;
		rows = rows > strip_rows ? strip_rows : rows;
		for (int row = 0; row < rows; row++) {
			memcpy(strip->pixels + (size_t)row * (size_t)width, base->pixels +
				(size_t)(strip->crop.y + strip->first + row) * (size_t)base->stride +
				strip->crop.x, (size_t)width * sizeof(uint32_t));
		}
		const struct sheet sheet = {strip->pixels, width, width, rows, 1, strip->crop.x,
			strip->crop.y + strip->first};
		const struct marks *marks = history_now(&history);
		for (size_t i = 0; i < marks->count; i++) {
			struct pick_box box = mark_bounds(marks->all[i]);
			int top = strip->crop.y + strip->first;
			if (box.y - 2 < top + rows && box.y + box.height + 2 > top) {
				mark_draw(&sheet, marks->all[i]);
			}
		}
	}
	memcpy(out, strip->pixels + (size_t)(y - strip->first) * (size_t)width,
		(size_t)width * sizeof(uint32_t));
}

static unsigned char *encoded(enum format as, size_t *size) {
	struct strip strip = {.first = -1, .crop = history_now(&history)->crop};
	strip.pixels = malloc((size_t)strip.crop.width * strip_rows * sizeof(uint32_t));
	unsigned char *bytes = NULL;
	if (strip.pixels != NULL) {
		int width = strip.crop.width, height = strip.crop.height;
		bytes = as == FORMAT_PNG ? png_encode(strip_row, &strip, width, height, compression, size) :
			as == FORMAT_JPEG ? jpeg_encode(strip_row, &strip, width, height, jpeg_quality, size) :
			pdf_encode(strip_row, &strip, width, height, compression, size);
	}
	free(strip.pixels);
	return bytes;
}

/* On the clipboard, in a file, or both. True if all that was asked for was done. */
static bool take_out(bool copy, bool file) {
	size_t size = 0;
	unsigned char *png = copy || format == FORMAT_PNG ? encoded(FORMAT_PNG, &size) : NULL;
	bool copied = copy && png != NULL && copy_alone("image/png", png, size);
	char *path = NULL;
	if (file) {
		size_t file_size = size;
		unsigned char *bytes = format == FORMAT_PNG ? png : encoded(format, &file_size);
		path = bytes != NULL ? save_picture(bytes, file_size, format_endings[format]) : NULL;
		if (bytes != png) {
			free(bytes);
		}
	}
	free(png);
	if (path != NULL) {
		printf("%s\n", path);
		fflush(stdout);
	}
	if (file ? path != NULL : copied) {
		have_kept();
	}
	const char *name = path != NULL ? strrchr(path, '/') : NULL;
	char text[sizeof(said)];
	if (file && path == NULL) {
		snprintf(text, sizeof(text), format == FORMAT_JPEG &&
			history_now(&history)->crop.height > 65535 ?
			"It could not be saved: a JPEG has at most 65535 rows" : "It could not be saved");
	} else if (copy && !copied) {
		snprintf(text, sizeof(text), "%sit is too large for the clipboard",
			file ? "Saved, but " : "Not copied: ");
	} else if (file) {
		snprintf(text, sizeof(text), "Saved as %.120s", name != NULL ? name + 1 : path);
	} else {
		snprintf(text, sizeof(text), "Copied");
	}
	tell(text);
	bool all = (!copy || copied) && (!file || path != NULL);
	free(path);
	return all;
}

/* --- Where things are ---------------------------------------------------------------- */

static struct point on_picture(int x, int y) {
	struct pick_box box = shown();
	return (struct point){(float)((win_px(x) + view_x) / zoom + box.x),
		(float)((win_px(y) - area_top + view_y) / zoom + box.y)};
}

/* Keeps the picture in the window: in its middle where it is smaller. */
static void view_keep(void) {
	struct pick_box box = shown();
	double width = box.width * zoom, height = box.height * zoom;
	double most_x = width - area_width, most_y = height - area_height;
	view_x = most_x <= 0 ? most_x / 2 : view_x < 0 ? 0 : view_x > most_x ? most_x : view_x;
	view_y = most_y <= 0 ? most_y / 2 : view_y < 0 ? 0 : view_y > most_y ? most_y : view_y;
	view_x = floor(view_x);
	view_y = floor(view_y);
}

static double zoom_fit(bool whole) {
	struct pick_box box = shown();
	double room_x = area_width - 2 * win_px(margin), room_y = area_height - 2 * win_px(margin);
	double across = room_x / box.width, down = room_y / box.height;
	double fit = whole && down < across ? down : across;
	return fit > 1 ? 1 : fit < 0.02 ? 0.02 : fit;
}

/* A tall picture is shown as wide as it can be, from its top. */
static void view_fit(void) {
	struct pick_box box = shown();
	fitted = true;
	zoom = zoom_fit(box.height < box.width * 3);
	view_x = view_y = 0;
	view_keep();
}

/* With the pixel at x,y of the area staying where it is. */
static void zoom_to(double to, double x, double y) {
	to = to > 16 ? 16 : to < 0.02 ? 0.02 : to;
	if (fabs(to - 1) < 0.06) {
		to = 1;
	}
	view_x = (view_x + x) / zoom * to - x;
	view_y = (view_y + y) / zoom * to - y;
	zoom = to;
	fitted = false;
	view_keep();
	win_redraw();
}

static void pan(double dx, double dy) {
	view_x += dx;
	view_y += dy;
	view_keep();
	win_redraw();
}

/* --- The picture, scaled ---------------------------------------------------------- */

/* What a pixel of the window is made of along one side: up to `span` of the
 * picture's, and how much of each. */
enum { span = 5 };
struct mix {
	int at[span];
	uint32_t much[span]; /* together 256 */
	int count;
};

static struct mix *mixes(int count, double from, int most) {
	struct mix *mix = malloc((size_t)count * sizeof(*mix));
	double wide = 1 / zoom;
	for (int i = 0; mix != NULL && i < count; i++) {
		double first = (from + i) * wide, last = first + wide;
		/* A great many are not all looked at. */
		int parts = wide > span - 1 ? span - 1 : (int)ceil(last) - (int)floor(first);
		uint32_t left = 256;
		parts = parts > span ? span : parts < 1 ? 1 : parts;
		mix[i].count = parts;
		for (int part = 0; part < parts; part++) {
			double at = wide > span - 1 ? first + (part + 0.5) * wide / parts : floor(first) + part;
			double covers = wide > span - 1 ? wide / parts : fmin(last, at + 1) - fmax(first, at);
			uint32_t much = part == parts - 1 ? left : (uint32_t)(covers / wide * 256 + 0.5);
			much = much > left ? left : much;
			left -= much;
			mix[i].much[part] = much;
			int pixel = (int)at;
			mix[i].at[part] = pixel < 0 ? 0 : pixel >= most ? most - 1 : pixel;
		}
	}
	return mix;
}

static void shrink(uint32_t *out, int width, int height, double x, double y) {
	struct mix *across = mixes(width, x, base->width), *down = mixes(height, y, base->height);
	for (int row = 0; across != NULL && down != NULL && row < height; row++) {
		for (int column = 0; column < width; column++) {
			const struct mix *mix = &across[column];
			uint32_t red = 0, green = 0, blue = 0;
			for (int j = 0; j < down[row].count; j++) {
				const uint32_t *from = base->pixels + (size_t)down[row].at[j] * (size_t)base->stride;
				for (int i = 0; i < mix->count; i++) {
					uint32_t pixel = from[mix->at[i]], much = mix->much[i] * down[row].much[j];
					red += (pixel >> 16 & 0xff) * much;
					green += (pixel >> 8 & 0xff) * much;
					blue += (pixel & 0xff) * much;
				}
			}
			*out++ = (red >> 16) << 16 | (green >> 16) << 8 | blue >> 16;
		}
	}
	free(across);
	free(down);
}

/* The picture itself as the sheet shows it. Smaller than it is it is kept, so
 * that what is drawn on it follows the hand. */
static void base_draw(const struct sheet *sheet) {
	static uint32_t *small;
	static struct sheet small_of;
	int width = sheet->width, height = sheet->height;
	if (zoom >= 1) {
		free(small);
		small = NULL;
		for (int y = 0; y < height; y++) {
			const uint32_t *from = base->pixels +
				(size_t)((y + sheet->y) / zoom) * (size_t)base->stride;
			uint32_t *out = sheet->pixels + (size_t)y * (size_t)sheet->stride;
			if (zoom == 1) {
				memcpy(out, from + (size_t)sheet->x, (size_t)width * sizeof(*out));
				continue;
			}
			for (int x = 0; x < width; x++) {
				out[x] = from[(size_t)((x + sheet->x) / zoom)];
			}
		}
		return;
	}
	if (small == NULL || small_of.width != width || small_of.height != height ||
			small_of.scale != zoom || small_of.x != sheet->x || small_of.y != sheet->y) {
		free(small);
		small = malloc((size_t)width * (size_t)height * sizeof(*small));
		if (small == NULL) {
			return;
		}
		small_of = *sheet;
		shrink(small, width, height, sheet->x, sheet->y);
	}
	for (int y = 0; y < height; y++) {
		memcpy(sheet->pixels + (size_t)y * (size_t)sheet->stride, small + (size_t)y * (size_t)width,
			(size_t)width * sizeof(*small));
	}
}

/* --- The buttons ---------------------------------------------------------------------- */

struct item {
	enum act act;
	int x, y, width, height;
};
static struct item items[64];
static size_t item_count;

static int item_add(enum act act, int x, int y, int width) {
	if (item_count < LENGTH(items)) {
		items[item_count++] = (struct item){act, x, y + (row_height - button) / 2, width, button};
	}
	return x + width;
}

/* Puts them in one row, or two in a narrow window; how high they are together. */
static int items_place(int width) {
	int x = 6, y = 0;
	item_count = 0;
	for (enum act act = ACT_SELECT; act <= ACT_CROP; act++) {
		x = item_add(act, x, y, button) + 1;
	}
	enum { right = 52 + 58 + 58 + 66 + 6, rest = 6 * swatch + 5 * button + 3 * group_gap };
	bool second = x + rest + right + group_gap > width;
	if (second) {
		x = 6 - group_gap;
		y = row_height;
	}
	x += group_gap;
	for (size_t i = 0; i < LENGTH(mark_colors); i++) {
		x = item_add(ACT_COLOR + i, x, y, swatch);
	}
	x += group_gap;
	for (size_t i = 0; i < LENGTH(mark_widths); i++) {
		x = item_add(ACT_WIDTH + i, x, y, button);
	}
	x += group_gap;
	x = item_add(ACT_UNDO, x, y, button);
	x = item_add(ACT_REDO, x, y, button);
	int from = width - right;
	from = from > x + group_gap || !second ? from : x + group_gap;
	from = item_add(ACT_FORMAT, from, y, 52);
	from = item_add(ACT_COPY, from, y, 58);
	from = item_add(ACT_SAVE, from, y, 58);
	item_add(ACT_DONE, from + 4, y, 62);
	return y + row_height;
}

static const struct item *item_at(int x, int y) {
	for (size_t i = 0; i < item_count; i++) {
		const struct item *item = &items[i];
		if (x >= item->x && y >= item->y && x < item->x + item->width &&
				y < item->y + item->height) {
			return item;
		}
	}
	return NULL;
}

/* Drawn in a square of 20, with the pens the picture is drawn on with. */
static void icon_draw(enum act act, int x, int y, uint32_t color) {
	struct picture *canvas = ui_canvas();
	const struct sheet sheet = {canvas->pixels, canvas->width, canvas->width, canvas->height,
		unit(), -(double)win_px(x), -(double)win_px(y)};
	static const struct point pointer[] = {{5, 2.5f}, {5, 16}, {8.4f, 13}, {10.6f, 17.6f},
		{12.7f, 16.6f}, {10.6f, 12.1f}, {15, 11.8f}};
	static const struct point slant[] = {{4, 16}, {16, 4}};
	static const struct point shaft[] = {{3.5f, 16.5f}, {13, 7}};
	static const struct point head[] = {{17, 3}, {15.2f, 10.4f}, {9.6f, 4.8f}};
	static const struct point box[] = {{3, 4.5f}, {17, 4.5f}, {17, 15.5f}, {3, 15.5f}, {3, 4.5f}};
	static const struct point wave[] = {{3, 13}, {4.5f, 8.5f}, {6.5f, 6}, {8.5f, 6.8f}, {9, 10},
		{9.8f, 13.4f}, {11.8f, 13.8f}, {13.6f, 11}, {15, 8}, {17, 6.5f}};
	static const struct point felt[] = {{5, 11.5f}, {15, 6.5f}};
	static const struct point under[] = {{3, 17}, {17, 17}};
	static const struct point bar[] = {{4.5f, 4.5f}, {15.5f, 4.5f}}, stem[] = {{10, 4.5f}, {10, 16.5f}};
	static const struct point one[] = {{8.3f, 8.2f}, {10.3f, 6.7f}, {10.3f, 13.5f}};
	static const struct point crop_one[] = {{6, 2}, {6, 14}, {18, 14}};
	static const struct point crop_two[] = {{2, 6}, {14, 6}, {14, 18}};
	struct point round[25];
	switch (act) {
	case ACT_SELECT:
		sheet_shape(&sheet, pointer, LENGTH(pointer), color);
		break;
	case ACT_ARROW:
		sheet_line(&sheet, shaft, 2, 2, color);
		sheet_shape(&sheet, head, 3, color);
		break;
	case ACT_LINE:
		sheet_line(&sheet, slant, 2, 2, color);
		break;
	case ACT_BOX:
		sheet_line(&sheet, box, 5, 1.7f, color);
		break;
	case ACT_ELLIPSE:
	case ACT_NUMBER:
		for (int i = 0; i < 25; i++) {
			float turn = (float)i * 6.2831853f / 24;
			round[i] = (struct point){10 + 7.4f * cosf(turn),
				10 + (act == ACT_NUMBER ? 7.4f : 5.6f) * sinf(turn)};
		}
		sheet_line(&sheet, round, 25, 1.7f, color);
		if (act == ACT_NUMBER) {
			sheet_line(&sheet, one, 3, 1.6f, color);
		}
		break;
	case ACT_PEN:
		sheet_line(&sheet, wave, LENGTH(wave), 1.9f, color);
		break;
	case ACT_MARKER:
		sheet_line(&sheet, felt, 2, 5.5f, color);
		sheet_line(&sheet, under, 2, 1.6f, color);
		break;
	case ACT_TEXT:
		sheet_line(&sheet, bar, 2, 2, color);
		sheet_line(&sheet, stem, 2, 2, color);
		break;
	case ACT_HIDE:
		for (int i = 0; i < 9; i += 1) {
			struct point at = {3 + (float)(i % 3) * 4.8f, 3 + (float)(i / 3) * 4.8f};
			const struct point square[] = {at, {at.x + 4.4f, at.y}, {at.x + 4.4f, at.y + 4.4f},
				{at.x, at.y + 4.4f}};
			sheet_shape(&sheet, square, 4, i % 2 == 0 ? color : 0x6a6a6a);
		}
		break;
	case ACT_CROP:
		sheet_line(&sheet, crop_one, 3, 1.8f, color);
		sheet_line(&sheet, crop_two, 3, 1.8f, color);
		break;
	case ACT_UNDO:
	case ACT_REDO: {
		float way = act == ACT_UNDO ? 1 : -1;
		for (int i = 0; i < 9; i++) {
			float turn = -1.5707963f + (float)i * 3.1415926f / 8;
			round[i + 1] = (struct point){10 + way * (2.4f + 4.2f * cosf(turn)),
				11.2f + 4.2f * sinf(turn)};
		}
		round[0] = (struct point){10 - way * 4, 7};
		round[10] = (struct point){10 - way * 2.5f, 15.4f};
		sheet_line(&sheet, round, 11, 1.8f, color);
		const struct point tip[] = {{10 - way * 7.5f, 7}, {10 - way * 3, 3}, {10 - way * 3, 11}};
		sheet_shape(&sheet, tip, 3, color);
		break;
	}
	default:
		break;
	}
}

static void item_draw(const struct item *item) {
	enum act act = item->act;
	int x = item->x, y = item->y, width = item->width;
	bool over = hover == act;
	bool usable = act == ACT_UNDO ? history.at > 0 : act == ACT_REDO ?
		history.at + 1 < history.count : true;
	if (act >= ACT_COLOR && act < ACT_WIDTH) {
		struct picture *canvas = ui_canvas();
		const struct sheet sheet = {canvas->pixels, canvas->width, canvas->width, canvas->height,
			unit(), 0, 0};
		size_t at = act - ACT_COLOR;
		struct point middle = {(float)x + (float)width / 2, (float)y + (float)button / 2};
		if (at == color_at) {
			sheet_disc(&sheet, middle, 11, 0xffffff);
			sheet_disc(&sheet, middle, 9.3f, color_toolbar);
		}
		sheet_disc(&sheet, middle, over && at != color_at ? 9 : 7.5f, 0x5a5a5a);
		sheet_disc(&sheet, middle, over && at != color_at ? 8.3f : 6.8f, mark_colors[at]);
		return;
	}
	bool active = act == tool || (act >= ACT_WIDTH && act < ACT_UNDO && act - ACT_WIDTH == width_at);
	bool words = act >= ACT_FORMAT;
	if (act == ACT_DONE || (active && act < ACT_WIDTH)) {
		ui_round(x, y, width, button, 6, act == ACT_DONE && over ? 0x5490e8 : color_accent, 255);
	} else if (active || (over && usable)) {
		ui_round(x, y, width, button, 6, color_hover, 255);
	}
	uint32_t color = !usable ? 0x5a5a5a : color_text;
	if (words) {
		const char *text = act == ACT_FORMAT ? format_names[format] : act == ACT_COPY ? "Copy" :
			act == ACT_SAVE ? "Save" : "Done";
		ui_font(text_size);
		int wide = ui_text_width(text, strlen(text));
		ui_text(x + (width - wide) / 2, y + (button - ui_line_height()) / 2, text, width,
			act == ACT_FORMAT ? color_dim : color);
		return;
	}
	if (act >= ACT_WIDTH && act < ACT_UNDO) {
		int thick = mark_widths[act - ACT_WIDTH];
		ui_round(x + 8, y + (button - thick) / 2, width - 16, thick, thick / 2, color, 255);
		return;
	}
	bool letter = act <= ACT_CROP;
	icon_draw(act, x + (width - 20) / 2 - (letter ? 2 : 0), y + (button - 20) / 2 - (letter ? 2 : 0),
		color);
	if (letter) {
		ui_font(letter_size);
		int wide = ui_text_width(tools[act].letter, 1);
		ui_text(x + width - wide - 4, y + button - ui_line_height() - 1, tools[act].letter, width,
			active ? 0xdce8fa : color_dim);
	}
}

/* --- Painting the window ---------------------------------------------------------------- */

/* The frame round what can be pulled at, in the window's logical pixels. */
static struct pick_box to_window(struct pick_box box) {
	struct pick_box part = shown();
	double x0 = ((box.x - part.x) * zoom - view_x), y0 = ((box.y - part.y) * zoom - view_y + area_top);
	double x1 = x0 + box.width * zoom, y1 = y0 + box.height * zoom, scale = unit();
	int x = (int)lround(x0 / scale), y = (int)lround(y0 / scale);
	return (struct pick_box){x, y, (int)lround(x1 / scale) - x, (int)lround(y1 / scale) - y};
}

static void handle_draw(int x, int y) {
	struct picture *canvas = ui_canvas();
	const struct sheet sheet = {canvas->pixels + (size_t)area_top * (size_t)canvas->width,
		canvas->width, canvas->width, area_height, unit(), 0, area_top};
	sheet_disc(&sheet, (struct point){(float)x, (float)y}, 5.5f, 0xffffff);
	sheet_disc(&sheet, (struct point){(float)x, (float)y}, 4, color_accent);
}

static void handles_draw(struct pick_box box) {
	for (int i = 0; i < 9; i++) {
		bool middle = i % 3 == 1 || i / 3 == 1;
		if (i != 4 && (!middle || (box.width > 48 && box.height > 48))) {
			handle_draw(box.x + box.width * (i % 3) / 2, box.y + box.height * (i / 3) / 2);
		}
	}
}

static bool is_line(const struct mark *mark) {
	return mark->kind == MARK_ARROW || mark->kind == MARK_LINE;
}

static bool is_box(const struct mark *mark) {
	return mark->kind == MARK_BOX || mark->kind == MARK_ELLIPSE || mark->kind == MARK_HIDE;
}

static struct pick_box corners_of(const struct mark *mark) {
	int x = (int)lroundf(fminf(mark->from.x, mark->to.x));
	int y = (int)lroundf(fminf(mark->from.y, mark->to.y));
	return (struct pick_box){x, y, (int)lroundf(fmaxf(mark->from.x, mark->to.x)) - x,
		(int)lroundf(fmaxf(mark->from.y, mark->to.y)) - y};
}

static void frame_area(struct pick_box box, uint32_t color) {
	/* Not over the buttons. */
	int top = area_top * 120 / win_scale(), left = box.x, right = box.x + box.width;
	int from = box.y < top ? top : box.y, bottom = box.y + box.height;
	if (bottom <= top) {
		return;
	}
	if (box.y >= top) {
		ui_fill(left, box.y, box.width, 1, color);
	}
	ui_fill(left, bottom - 1, box.width, 1, color);
	ui_fill(left, from, 1, bottom - from, color);
	ui_fill(right - 1, from, 1, bottom - from, color);
}

static void selection_draw(void) {
	const struct marks *marks = history_now(&history);
	const struct mark *mark = draft != NULL && draft_of >= 0 ? draft :
		selected >= 0 && (size_t)selected < marks->count ? marks->all[selected] : NULL;
	if (mark == NULL || typing) {
		return;
	}
	if (is_line(mark)) {
		struct pick_box a = to_window((struct pick_box){(int)mark->from.x, (int)mark->from.y, 0, 0});
		struct pick_box b = to_window((struct pick_box){(int)mark->to.x, (int)mark->to.y, 0, 0});
		handle_draw(a.x, a.y);
		handle_draw(b.x, b.y);
	} else if (is_box(mark)) {
		handles_draw(to_window(corners_of(mark)));
	} else {
		struct pick_box box = to_window(mark_bounds(mark));
		frame_area((struct pick_box){box.x - 3, box.y - 3, box.width + 6, box.height + 6},
			color_accent);
	}
}

static void caret_draw(void) {
	int width = 0, height = 0;
	char text[sizeof(field.text)];
	memcpy(text, field.text, field.cursor);
	text[field.cursor] = '\0';
	char *line = strrchr(text, '\n');
	int lines = 1;
	for (const char *at = text; *at != '\0'; at++) {
		lines += *at == '\n';
	}
	int size = (int)lround(draft->width * zoom);
	text_cover(line != NULL ? line + 1 : text, size, NULL, &width, &height);
	struct pick_box at = to_window((struct pick_box){(int)draft->from.x, (int)draft->from.y, 0, 0});
	double scale = unit();
	int x = at.x + (int)(width / scale), y = at.y + (int)(height * (lines - 1) / scale);
	int all_width = 0, all_height = 0;
	text_cover(field.text, size, NULL, &all_width, &all_height);
	frame_area((struct pick_box){at.x - 6, at.y - 4, (int)(all_width / scale) + 14,
		(int)(all_height / scale) + 8}, color_accent);
	ui_blend(x, y, 2, (int)(height / scale), 0xffffff, 255);
	ui_blend(x + 2, y, 1, (int)(height / scale), 0, 160);
}

static void crop_draw(int width) {
	struct pick_box box = to_window(crop);
	int top = area_top * 120 / win_scale(), bottom = top + area_height * 120 / win_scale();
	int upper = box.y < top ? top : box.y;
	int lower = box.y + box.height > bottom ? bottom : box.y + box.height;
	ui_blend(0, top, width, upper - top, 0, 150);
	ui_blend(0, lower, width, bottom - lower, 0, 150);
	ui_blend(0, upper, box.x, lower - upper, 0, 150);
	ui_blend(box.x + box.width, upper, width - box.x - box.width, lower - upper, 0, 150);
	frame_area(box, 0xffffff);
	handles_draw(box);
}

static void status_draw(int width, int height) {
	int y = height - status_height;
	ui_fill(0, y, width, status_height, color_toolbar);
	ui_fill(0, y, width, 1, color_line);
	ui_font(12);
	int text_y = y + (status_height - ui_line_height()) / 2 + 1;
	struct pick_box box = cropping ? crop : history_now(&history)->crop;
	if (draft != NULL && is_box(draft) && doing != IDLE) {
		box = corners_of(draft);
	}
	char size[80];
	snprintf(size, sizeof(size), "%d × %d    %d%%", box.width, box.height, (int)(zoom * 100 + 0.5));
	int wide = ui_text_width(size, strlen(size));
	ui_text(width - wide - 12, text_y, size, wide + 4, color_dim);
	char tip[200];
	const char *text = tip;
	uint32_t color = color_dim;
	if (said[0] != '\0') {
		text = said;
		color = color_text;
	} else if (hover >= ACT_SELECT && hover <= ACT_CROP) {
		snprintf(tip, sizeof(tip), "%s (%s)", tools[hover].name, tools[hover].letter);
	} else if (hover >= ACT_COLOR && hover < ACT_WIDTH) {
		snprintf(tip, sizeof(tip), "Colour (%d)", hover - ACT_COLOR + 1);
	} else if (hover >= ACT_WIDTH && hover < ACT_UNDO) {
		snprintf(tip, sizeof(tip), "Width ([ and ])");
	} else if (hover != ACT_NONE) {
		text = hover == ACT_UNDO ? "Undo (Ctrl+Z)" : hover == ACT_REDO ? "Redo (Ctrl+Shift+Z)" :
			hover == ACT_FORMAT ? "What it is saved as (F)" : hover == ACT_COPY ? "Copy (Ctrl+C)" :
			hover == ACT_SAVE ? "Save (Ctrl+S)" : hover == ACT_DONE ?
			"Save, copy and close (Enter)" : "";
	} else {
		snprintf(tip, sizeof(tip), "%s: %s", tools[tool].name, tools[tool].hint);
	}
	ui_text(12, text_y, text, width - wide - 40, color);
}

static void ask_draw(int width, int height) {
	enum { wide = 380, high = 128 };
	int x = (width - wide) / 2, y = (height - high) / 2;
	static const struct {
		enum act act;
		const char *text;
	} answers[] = {{ACT_ASK_SAVE, "Save  S"}, {ACT_ASK_DISCARD, "Discard  D"},
		{ACT_ASK_STAY, "Stay  Esc"}};
	ui_blend(0, 0, width, height, 0, 140);
	ui_round(x - 1, y - 1, wide + 2, high + 2, 11, 0x474747, 255);
	ui_round(x, y, wide, high, 10, 0x2a2a2a, 255);
	ui_font(15);
	ui_text(x + 22, y + 22, "This picture has not been saved", wide - 40, color_text);
	ui_font(text_size);
	item_count = 0;
	for (size_t i = 0; i < LENGTH(answers); i++) {
		struct item item = {answers[i].act, x + 22 + (int)i * 114, y + 70, 106, 36};
		items[item_count++] = item;
		bool over = hover == item.act;
		ui_round(item.x, item.y, item.width, item.height, 6,
			i == 0 ? over ? 0x5490e8 : color_accent : over ? 0x4a4a4a : color_hover, 255);
		int text_wide = ui_text_width(answers[i].text, strlen(answers[i].text));
		ui_text(item.x + (item.width - text_wide) / 2,
			item.y + (item.height - ui_line_height()) / 2, answers[i].text, item.width, color_text);
	}
}

static void draw(struct picture *picture, int width, int height) {
	ui_begin(picture, win_scale());
	int bar = items_place(width);
	area_top = win_px(bar);
	area_width = picture->width;
	area_height = win_px(height - status_height) - area_top;
	area_height = area_height < 1 ? 1 : area_height;
	if (font_words == 0) {
		font_words = font_add(font_mark);
	}
	if (zoom == 0 || fitted) {
		view_fit();
	}
	view_keep();
	ui_fill_px(0, area_top, area_width, area_height, color_back);

	/* The part of the picture that is in the window. */
	struct pick_box box = shown();
	int left = view_x < 0 ? (int)-view_x : 0, top = view_y < 0 ? (int)-view_y : 0;
	double from_x = view_x < 0 ? 0 : view_x, from_y = view_y < 0 ? 0 : view_y;
	int wide = (int)(box.width * zoom - from_x), high = (int)(box.height * zoom - from_y);
	wide = wide < 1 ? 1 : wide;
	high = high < 1 ? 1 : high;
	wide = wide > area_width - left ? area_width - left : wide;
	high = high > area_height - top ? area_height - top : high;
	/* A window that has no room for more than the buttons. */
	bool room = wide > 0 && high > 0 && area_top + top + high <= picture->height;
	const struct sheet sheet = {!room ? NULL : picture->pixels +
		(size_t)(area_top + top) * (size_t)picture->width + left, picture->width, wide, high, zoom, floor(from_x + box.x * zoom),
		floor(from_y + box.y * zoom)};
	if (room) {
		base_draw(&sheet);
	}
	const struct marks *marks = history_now(&history);
	for (size_t i = 0; room && i < marks->count; i++) {
		mark_draw(&sheet, draft != NULL && draft_of == (long)i ? draft : marks->all[i]);
	}
	if (room && draft != NULL && draft_of < 0) {
		mark_draw(&sheet, draft);
	}
	if (cropping) {
		crop_draw(width);
	}
	selection_draw();
	if (typing) {
		caret_draw();
	}

	ui_fill(0, 0, width, bar, color_toolbar);
	ui_fill(0, bar - 1, width, 1, color_line);
	for (size_t i = 0; i < item_count; i++) {
		item_draw(&items[i]);
	}
	status_draw(width, height);
	if (asking) {
		ask_draw(width, height);
	}
}

/* --- Changing it -------------------------------------------------------------------------- */

static void title_set(void) {
	struct pick_box box = history_now(&history)->crop;
	char title[80];
	snprintf(title, sizeof(title), "Screenshot %d × %d", box.width, box.height);
	win_title(title);
}

static void style(struct mark *mark) {
	double scale = unit();
	const int *widths = mark->kind == MARK_TEXT || mark->kind == MARK_NUMBER ? mark_text :
		mark->kind == MARK_MARKER ? mark_marker : mark_widths;
	mark->width = (float)(widths[width_at] * scale);
	mark->color = mark_colors[color_at];
}

/* The present mark becomes a step of the history. */
static void draft_keep(void) {
	struct mark *mark = draft;
	long of = draft_of;
	draft = NULL;
	draft_of = -1;
	if (mark == NULL) {
		return;
	}
	bool kept_it = of >= 0 ? history_replace(&history, (size_t)of, mark) :
		history_add(&history, mark);
	if (!kept_it) {
		tell("There is not enough memory");
	}
}

static void draft_drop(void) {
	mark_drop(draft);
	draft = NULL;
	draft_of = -1;
}

static void typing_end(void) {
	if (!typing) {
		return;
	}
	typing = false;
	if (strspn(field.text, " \n") == field.length) {
		long of = draft_of;
		draft_drop();
		if (of >= 0) {
			history_remove(&history, (size_t)of);
		}
	} else {
		draft_keep();
	}
}

static void typing_begin(struct mark *mark, long of) {
	draft_drop();
	draft = mark;
	draft_of = of;
	if (mark == NULL) {
		return;
	}
	typing = true;
	selected = -1;
	field_set(&field, mark->text != NULL ? mark->text : "");
	if (mark->text == NULL) {
		mark->text = calloc(1, 1);
	}
}

static void typed(void) {
	free(draft->text);
	draft->text = strdup(field.text);
	if (draft->text == NULL) {
		draft_drop();
		typing = false;
	}
}

static void crop_end(bool keep) {
	if (!cropping) {
		return;
	}
	cropping = false;
	struct pick_box now = history_now(&history)->crop;
	if (keep && memcmp(&crop, &now, sizeof(crop)) != 0) {
		history_crop(&history, crop);
		title_set();
	}
	tool = ACT_SELECT;
	view_fit();
}

/* Ends whatever is half done, so that something else can begin. */
static void settle(void) {
	typing_end();
	crop = doing == PULLING_CROP ? crop_was : crop; /* it may be of no size yet */
	crop_end(true);
	if (doing != IDLE) {
		draft_drop();
		doing = IDLE;
	}
}

static void restyle(void) {
	if (typing) {
		style(draft);
		return;
	}
	const struct marks *marks = history_now(&history);
	if (selected < 0 || (size_t)selected >= marks->count ||
			marks->all[selected]->kind == MARK_HIDE) {
		return;
	}
	struct mark *mark = mark_again(marks->all[selected]);
	if (mark != NULL) {
		style(mark);
		history_replace(&history, (size_t)selected, mark);
	}
}

static void leave(bool sure) {
	if (!sure && unsaved()) {
		asking = true;
		hover = ACT_NONE;
		win_cursor(WIN_CURSOR_DEFAULT);
		win_redraw();
		return;
	}
	win_quit();
}

static void act_do(enum act act) {
	if (act == ACT_NONE) {
		return;
	}
	if (act >= ACT_SELECT && act <= ACT_CROP) {
		settle();
		tool = act;
		selected = act == ACT_SELECT ? selected : -1;
		if (act == ACT_CROP) {
			crop = history_now(&history)->crop;
			cropping = true;
			view_fit();
		}
	} else if (act >= ACT_COLOR && act < ACT_WIDTH) {
		color_at = act - ACT_COLOR;
		restyle();
	} else if (act >= ACT_WIDTH && act < ACT_UNDO) {
		width_at = act - ACT_WIDTH;
		restyle();
	} else if (act == ACT_UNDO || act == ACT_REDO) {
		settle();
		struct pick_box before = history_now(&history)->crop;
		if (act == ACT_UNDO ? history_undo(&history) : history_redo(&history)) {
			struct pick_box after = history_now(&history)->crop;
			selected = -1;
			if (memcmp(&before, &after, sizeof(before)) != 0) {
				title_set();
				view_fit();
			}
		}
	} else if (act == ACT_FORMAT) {
		do {
			format = (format + 1) % formats;
		} while (format == FORMAT_JPEG && !jpeg_can());
	} else if (act == ACT_COPY || act == ACT_SAVE) {
		settle();
		take_out(act == ACT_COPY, act == ACT_SAVE);
	} else if (act == ACT_DONE) {
		settle();
		/* Told of by tw's key, once this has ended well. */
		if (take_out(true, true)) {
			finished = true;
			win_quit();
		}
	} else {
		asking = false;
		if (act == ACT_ASK_DISCARD || (act == ACT_ASK_SAVE && take_out(false, true))) {
			win_quit();
		}
	}
	win_redraw();
}

/* --- The mouse ------------------------------------------------------------------------------ */

static long mark_under(struct point at) {
	const struct marks *marks = history_now(&history);
	for (size_t i = marks->count; i-- > 0;) {
		if (mark_hit(marks->all[i], at.x, at.y, (float)(6 * unit() / zoom))) {
			return (long)i;
		}
	}
	return -1;
}

/* What of the selected mark is at a point of the window. */
static int grip_at(int x, int y) {
	const struct marks *marks = history_now(&history);
	if (selected < 0 || (size_t)selected >= marks->count) {
		return 0;
	}
	const struct mark *mark = marks->all[selected];
	if (is_line(mark)) {
		struct pick_box a = to_window((struct pick_box){(int)mark->from.x, (int)mark->from.y, 0, 0});
		struct pick_box b = to_window((struct pick_box){(int)mark->to.x, (int)mark->to.y, 0, 0});
		return abs(b.x - x) <= grip_reach && abs(b.y - y) <= grip_reach ? 2 :
			abs(a.x - x) <= grip_reach && abs(a.y - y) <= grip_reach ? 1 : 0;
	}
	int of = is_box(mark) ? pick_grip(to_window(corners_of(mark)), x, y, grip_reach) : 0;
	return of == PICK_MOVE ? 0 : of;
}

static enum win_cursor grip_cursor(int of) {
	switch (of) {
	case PICK_LEFT:
	case PICK_RIGHT:
		return WIN_CURSOR_RESIZE_COLUMN;
	case PICK_TOP:
	case PICK_BOTTOM:
		return WIN_CURSOR_RESIZE_ROW;
	case PICK_LEFT | PICK_TOP:
	case PICK_RIGHT | PICK_BOTTOM:
		return WIN_CURSOR_RESIZE_FALLING;
	case PICK_RIGHT | PICK_TOP:
	case PICK_LEFT | PICK_BOTTOM:
		return WIN_CURSOR_RESIZE_RISING;
	case PICK_MOVE:
		return WIN_CURSOR_MOVE;
	}
	return WIN_CURSOR_CROSSHAIR;
}

static bool in_area(int y) {
	int at = win_px(y);
	return at >= area_top && at < area_top + area_height;
}

static void cursor_set(int x, int y) {
	enum win_cursor shape = WIN_CURSOR_DEFAULT;
	if (doing == PANNING || doing == CHANGING) {
		shape = WIN_CURSOR_MOVE;
	} else if (asking || !in_area(y)) {
		shape = hover != ACT_NONE ? WIN_CURSOR_POINTER : WIN_CURSOR_DEFAULT;
	} else if (tool == ACT_CROP) {
		shape = grip_cursor(doing == PULLING_CROP ? grip :
			pick_grip(to_window(crop), x, y, grip_reach));
	} else if (tool == ACT_TEXT) {
		shape = WIN_CURSOR_TEXT;
	} else if (tool == ACT_SELECT) {
		int of = grip_at(x, y);
		const struct marks *marks = history_now(&history);
		bool line = of != 0 && is_line(marks->all[selected]);
		shape = line ? WIN_CURSOR_POINTER : of != 0 ? grip_cursor(of) :
			mark_under(on_picture(x, y)) >= 0 ? WIN_CURSOR_MOVE : WIN_CURSOR_DEFAULT;
	} else {
		shape = WIN_CURSOR_CROSSHAIR;
	}
	win_cursor(shape);
}

/* With Shift a line goes along the nearest eighth of a turn, and a box is as
 * wide as it is high. */
static struct point straight(struct point from, struct point to, bool line) {
	float dx = to.x - from.x, dy = to.y - from.y;
	if (line) {
		float length = hypotf(dx, dy), eighth = 0.78539816f;
		float turn = roundf(atan2f(dy, dx) / eighth) * eighth;
		return (struct point){from.x + length * cosf(turn), from.y + length * sinf(turn)};
	}
	float side = fmaxf(fabsf(dx), fabsf(dy));
	return (struct point){from.x + copysignf(side, dx), from.y + copysignf(side, dy)};
}

static void look_again(struct mark *mark) {
	mark_look(mark, base->pixels, base->stride, base->width, base->height);
}

static void drag(struct point at, bool shift) {
	switch (draft->kind) {
	case MARK_PEN:
		mark_point(draft, at.x, at.y);
		break;
	case MARK_MARKER:
		if (shift && draft->count > 1) {
			draft->points[1] = straight(draft->points[0], at, true);
			draft->count = 2;
		} else {
			mark_point(draft, at.x, at.y);
		}
		break;
	case MARK_NUMBER:
	case MARK_TEXT:
		draft->from = draft->to = at;
		break;
	default:
		draft->to = shift ? straight(draft->from, at, is_line(draft)) : at;
	}
	look_again(draft);
}

/* Moves or reshapes the selected mark, from what it was as the button went down. */
static void change(struct point at) {
	const struct mark *was = history_now(&history)->all[draft_of];
	struct mark *mark = mark_again(was);
	if (mark == NULL) {
		return;
	}
	if (grip == 0) {
		mark_move(mark, at.x - pressed.x, at.y - pressed.y);
	} else if (is_line(mark)) {
		*(grip == 1 ? &mark->from : &mark->to) = at;
	} else {
		struct pick_box box = pick_pull(corners_of(was), grip, (int)lroundf(at.x - pressed.x),
			(int)lroundf(at.y - pressed.y), base->width, base->height);
		mark->from = (struct point){(float)box.x, (float)box.y};
		mark->to = (struct point){(float)(box.x + box.width), (float)(box.y + box.height)};
	}
	look_again(mark);
	mark_drop(draft);
	draft = mark;
}

static void motion(int x, int y, unsigned mods) {
	enum act before = hover;
	const struct item *item = doing == IDLE ? item_at(x, y) : NULL;
	pointer_x = x;
	pointer_y = y;
	hover = item != NULL ? item->act : ACT_NONE;
	if (zoom == 0) {
		return;
	}
	struct point at = on_picture(x, y);
	if (doing == PANNING) {
		pan(win_px(pan_x) - win_px(x), win_px(pan_y) - win_px(y));
		pan_x = x;
		pan_y = y;
	} else if (doing == DRAWING && draft != NULL) {
		drag(at, (mods & WIN_SHIFT) != 0);
		win_redraw();
	} else if (doing == CHANGING) {
		change(at);
		win_redraw();
	} else if (doing == PULLING_CROP) {
		crop = grip != 0 ? pick_pull(crop_was, grip, (int)lroundf(at.x - pressed.x),
			(int)lroundf(at.y - pressed.y), base->width, base->height) :
			pick_between((int)pressed.x, (int)pressed.y, (int)at.x, (int)at.y, base->width,
				base->height);
		win_redraw();
	}
	if (x >= 0) {
		cursor_set(x, y);
	}
	if (hover != before) {
		win_redraw();
	}
}

/* Too small to have been meant: a click. */
static bool nothing(const struct mark *mark) {
	float least = (float)(3 * unit() / zoom);
	return (is_line(mark) || is_box(mark)) && fabsf(mark->to.x - mark->from.x) < least &&
		fabsf(mark->to.y - mark->from.y) < least;
}

static int number_next(void) {
	const struct marks *marks = history_now(&history);
	int most = 0;
	for (size_t i = 0; i < marks->count; i++) {
		if (marks->all[i]->kind == MARK_NUMBER && marks->all[i]->number > most) {
			most = marks->all[i]->number;
		}
	}
	return most < 999 ? most + 1 : 1;
}

static void select_press(int x, int y, struct point at) {
	static int64_t last_serial = -1; /* the mark of the click before this one */
	grip = grip_at(x, y);
	if (grip == 0) {
		selected = mark_under(at);
	}
	if (selected < 0) {
		last_serial = -1;
		return;
	}
	struct mark *mark = history_now(&history)->all[selected];
	if (grip == 0 && mark->kind == MARK_TEXT && last_serial == selected) {
		typing_begin(mark_again(mark), selected);
		last_serial = -1;
		return;
	}
	last_serial = selected;
	doing = CHANGING;
	draft_of = selected;
	draft = mark_use(mark);
}

static void press(int x, int y, struct point at) {
	pressed = at;
	if (typing) {
		typing_end();
		if (tool == ACT_TEXT) {
			return; /* the click ends it; the next begins another */
		}
	}
	if (tool == ACT_SELECT) {
		select_press(x, y, at);
		return;
	}
	if (tool == ACT_CROP) {
		grip = pick_grip(to_window(crop), x, y, grip_reach);
		struct pick_box all = shown();
		/* All of it cannot be moved: a drag in it draws what is kept. */
		if (grip == PICK_MOVE && memcmp(&all, &crop, sizeof(crop)) == 0) {
			grip = 0;
		}
		crop_was = crop;
		doing = PULLING_CROP;
		return;
	}
	if (tool == ACT_TEXT) {
		long under = mark_under(at);
		const struct marks *marks = history_now(&history);
		if (under >= 0 && marks->all[under]->kind == MARK_TEXT) {
			typing_begin(mark_again(marks->all[under]), under);
			return;
		}
	}
	struct mark *mark = mark_new(tools[tool].makes);
	if (mark == NULL) {
		return;
	}
	style(mark);
	mark->from = mark->to = at;
	if (tool == ACT_TEXT) {
		mark->from.y -= mark->width * 0.6f; /* the click is on the middle of the line */
		typing_begin(mark, -1);
		return;
	}
	if (mark->kind == MARK_PEN || mark->kind == MARK_MARKER) {
		mark_point(mark, at.x, at.y);
	}
	mark->number = mark->kind == MARK_NUMBER ? number_next() : 0;
	if (mark->kind == MARK_HIDE && getrandom(&mark->seed, sizeof(mark->seed), 0) < 0) {
		mark->seed = 1; /* what it is over is not in it either way */
	}
	draft = mark;
	draft_of = -1;
	doing = DRAWING;
}

static void release(void) {
	if (doing == DRAWING && draft != NULL) {
		if (nothing(draft)) {
			draft_drop();
		} else {
			draft_keep();
		}
	} else if (doing == CHANGING) {
		const struct marks *marks = history_now(&history);
		if (draft == marks->all[draft_of]) {
			draft_drop(); /* only clicked */
		} else {
			draft_keep();
		}
	} else if (doing == PULLING_CROP) {
		if (crop.width < 4 || crop.height < 4) {
			crop = crop_was;
		}
	}
	doing = IDLE;
}

static void button_event(int x, int y, uint32_t which, bool down, unsigned mods) {
	if (which == BTN_MIDDLE) {
		doing = down && doing == IDLE ? PANNING : doing == PANNING ? IDLE : doing;
		pan_x = x;
		pan_y = y;
		cursor_set(x, y);
		return;
	}
	if (which != BTN_LEFT || zoom == 0) {
		return;
	}
	if (!down) {
		if (doing != PANNING) {
			release();
		}
	} else if (doing == IDLE) {
		const struct item *item = item_at(x, y);
		if (item != NULL) {
			act_do(item->act);
		} else if (!asking && in_area(y)) {
			press(x, y, on_picture(x, y));
		}
	}
	cursor_set(x, y);
	win_redraw();
}

static void scroll(int x, int y, int delta, bool wheel, unsigned mods) {
	if (asking || zoom == 0) {
		return;
	}
	if ((mods & WIN_CTRL) != 0) {
		zoom_to(zoom * pow(1.2, wheel ? -delta : -delta / 40.0), win_px(x), win_px(y) - area_top);
		return;
	}
	double by = win_px(wheel ? delta * 90 : delta);
	pan((mods & WIN_SHIFT) != 0 ? by : 0, (mods & WIN_SHIFT) != 0 ? 0 : by);
}

static void sideways(int x, int y, int delta, bool wheel, unsigned mods) {
	if (!asking && zoom != 0) {
		pan(win_px(wheel ? delta * 90 : delta), 0);
	}
}

/* --- The keys -------------------------------------------------------------------------------- */

static void type_key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (sym == XKB_KEY_Escape || ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) &&
			(mods & WIN_SHIFT) == 0)) {
		typing_end();
	} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
		field_insert(&field, "\n");
		typed();
	} else if ((mods & WIN_CTRL) != 0 && sym == XKB_KEY_v) {
		size_t length = 0;
		char *pasted = win_clipboard_get("text/plain;charset=utf-8", &length);
		if (pasted != NULL) {
			field_paste(&field, pasted);
			free(pasted);
			typed();
		}
	} else if (field_key(&field, sym, mods)) {
		typed();
	} else if (text[0] != '\0' && (mods & (WIN_CTRL | WIN_ALT)) == 0) {
		field_insert(&field, text);
		typed();
	}
	win_redraw();
}

static void nudge(int dx, int dy, unsigned mods) {
	int step = (mods & WIN_SHIFT) != 0 ? 10 : 1;
	const struct marks *marks = history_now(&history);
	if (cropping) {
		crop = pick_pull(crop, PICK_MOVE, dx * step, dy * step, base->width, base->height);
	} else if (selected >= 0 && (size_t)selected < marks->count) {
		struct mark *mark = mark_again(marks->all[selected]);
		if (mark != NULL) {
			mark_move(mark, (float)(dx * step), (float)(dy * step));
			look_again(mark);
			/* A key held down is one step. */
			static unsigned long moved;
			bool same = keys_repeated() && marks->serial == moved;
			(same ? history_amend : history_replace)(&history, (size_t)selected, mark);
			moved = history_now(&history)->serial;
		}
	} else {
		pan(dx * win_px(60), dy * win_px(60));
	}
	win_redraw();
}

static void ctrl_key(xkb_keysym_t sym, unsigned mods) {
	switch (sym) {
	case XKB_KEY_z:
		act_do((mods & WIN_SHIFT) != 0 ? ACT_REDO : ACT_UNDO);
		break;
	case XKB_KEY_y:
		act_do(ACT_REDO);
		break;
	case XKB_KEY_c:
		act_do(ACT_COPY);
		break;
	case XKB_KEY_s:
		act_do(ACT_SAVE);
		break;
	case XKB_KEY_w:
	case XKB_KEY_q:
		settle();
		leave(false);
		break;
	}
}

static void key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (zoom == 0) {
		return;
	}
	if (keys_repeated() && (asking || (!typing && (sym == XKB_KEY_Return ||
			sym == XKB_KEY_KP_Enter || sym == XKB_KEY_Escape)) ||
			((mods & WIN_CTRL) != 0 && (sym == XKB_KEY_s || (sym == XKB_KEY_c && !typing))))) {
		return; /* held down it is still done once */
	}
	if (asking) {
		act_do(sym == XKB_KEY_s || sym == XKB_KEY_Return ? ACT_ASK_SAVE :
			sym == XKB_KEY_d ? ACT_ASK_DISCARD : sym == XKB_KEY_Escape ? ACT_ASK_STAY : ACT_NONE);
		return;
	}
	if (doing != IDLE) {
		if (sym == XKB_KEY_Escape) {
			draft_drop();
			crop = doing == PULLING_CROP ? crop_was : crop;
			doing = IDLE;
			win_redraw();
		}
		return; /* what is under the hand is finished first */
	}
	bool ours = (mods & WIN_CTRL) != 0 && (sym == XKB_KEY_s || sym == XKB_KEY_w || sym == XKB_KEY_q);
	if (typing && !ours) {
		type_key(sym, text, mods);
		return;
	}
	if ((mods & WIN_CTRL) != 0) {
		ctrl_key(sym, mods);
		return;
	}
	if (sym >= XKB_KEY_1 && sym < XKB_KEY_1 + LENGTH(mark_colors)) {
		act_do(ACT_COLOR + (sym - XKB_KEY_1));
		return;
	}
	for (enum act act = ACT_SELECT; act <= ACT_CROP; act++) {
		if (sym == tools[act].key) {
			act_do(act);
			return;
		}
	}
	double middle_x = area_width / 2.0, middle_y = area_height / 2.0;
	switch (sym) {
	case XKB_KEY_Escape:
		if (cropping) {
			crop_end(false);
		} else if (selected >= 0) {
			selected = -1;
		} else {
			leave(false);
		}
		break;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		if (cropping) {
			crop_end(true);
		} else {
			act_do(ACT_DONE);
		}
		break;
	case XKB_KEY_Delete:
	case XKB_KEY_BackSpace:
		if (selected >= 0 && (size_t)selected < history_now(&history)->count) {
			history_remove(&history, (size_t)selected);
			selected = -1;
		}
		break;
	case XKB_KEY_f:
		act_do(ACT_FORMAT);
		break;
	case XKB_KEY_bracketleft:
		act_do(ACT_WIDTH + (width_at > 0 ? width_at - 1 : 0));
		break;
	case XKB_KEY_bracketright:
		act_do(ACT_WIDTH + (width_at + 1 < LENGTH(mark_widths) ? width_at + 1 : width_at));
		break;
	case XKB_KEY_plus:
	case XKB_KEY_equal:
	case XKB_KEY_KP_Add:
		zoom_to(zoom * 1.25, middle_x, middle_y);
		break;
	case XKB_KEY_minus:
	case XKB_KEY_KP_Subtract:
		zoom_to(zoom / 1.25, middle_x, middle_y);
		break;
	case XKB_KEY_0:
		if (fitted) {
			zoom_to(zoom == 1 ? zoom_fit(true) : 1, middle_x, 0);
		} else {
			view_fit();
		}
		break;
	case XKB_KEY_Left:
		nudge(-1, 0, mods);
		break;
	case XKB_KEY_Right:
		nudge(1, 0, mods);
		break;
	case XKB_KEY_Up:
		nudge(0, -1, mods);
		break;
	case XKB_KEY_Down:
		nudge(0, 1, mods);
		break;
	case XKB_KEY_Page_Up:
		pan(0, -area_height * 0.9);
		break;
	case XKB_KEY_Page_Down:
	case XKB_KEY_space:
		pan(0, area_height * 0.9);
		break;
	case XKB_KEY_Home:
		pan(0, -1e9);
		break;
	case XKB_KEY_End:
		pan(0, 1e9);
		break;
	}
	win_redraw();
}

static void timer(void) {
	said[0] = '\0';
	win_redraw();
}

/* The compositor's key for closing a window: asked once, and not twice. */
static void closed(void) {
	settle();
	leave(asking);
}

bool edit_run(const struct edit_picture *picture) {
	base = picture;
	only_here = picture->only_here;
	if (!history_begin(&history, (struct pick_box){0, 0, picture->width, picture->height})) {
		return false;
	}
	const struct win_app app = {
		.app_id = "tw-shot",
		.title = "Screenshot",
		.font = font,
		.width = 1100,
		.height = 760,
		.draw = draw,
		.key = key,
		.button = button_event,
		.motion = motion,
		.scroll = scroll,
		.sideways = sideways,
		.timer = timer,
		.closed = closed,
	};
	marks_text = text_cover;
	if (!win_connect(&app)) {
		fprintf(stderr, "tw-shot: no Wayland display\n");
		history_end(&history);
		return false;
	}
	win_open();
	title_set();
	if (picture->said != NULL) {
		tell(picture->said);
	}
	win_run();
	win_disconnect();
	draft_drop();
	history_end(&history);
	font_close();
	return finished;
}

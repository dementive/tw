#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "choose.h"
#include "config.h"
#include "draw.h"
#include "hud.h"
#include "ui.h"
#include "veil.h"

enum {
	bar_height = 40,
	bar_pad = 5,       /* round the buttons */
	button_pad = 11,
	key_pad = 5,       /* in the little box of a key */
	between = 7,       /* a button's word and its key */
	word_height = 26,
	word_pad = 10,
	text_size = 13,
	key_size = 11,
	corner = 9,
};

static const uint32_t color_back = 0x232323;
static const uint32_t color_edge = 0x474747;
static const uint32_t color_hover = 0x3a3a3a;
static const uint32_t color_text = 0xf0f0f0;
static const uint32_t color_dim = 0xa6a6a6;
static const uint32_t color_accent = 0x3d7bd6;
static const uint32_t color_accent_hover = 0x5490e8;

struct button {
	const char *text, *key;
	enum choose_do does;
};

static const struct bar {
	const char *hint;
	struct button buttons[5]; /* the first is what Return does */
} bars[] = {
	[BAR_START] = {"Drag to draw a part, or click a window", {
		{"Whole screen", "Enter", DO_EDIT},
		{"Scroll", "S", DO_SCROLL},
		{"Cancel", "Esc", DO_CANCEL},
	}},
	[BAR_HELD] = {NULL, {
		{"Edit", "Enter", DO_EDIT},
		{"Save and copy", "Space", DO_TAKE},
		{"Scroll", "S", DO_SCROLL},
		{"Cancel", "Esc", DO_CANCEL},
	}},
};

static bool font_ready;

static int width_of(const char *text, int size) {
	ui_font(size);
	return ui_text_width(text, strlen(text));
}

static int button_width(const struct button *button) {
	return button_pad * 2 + width_of(button->text, text_size) + between + key_pad * 2 +
		width_of(button->key, key_size);
}

/* Words are measured at the screen's scale, before there is a picture. */
static void ready(int scale) {
	static struct picture nothing;
	if (!font_ready) {
		font_open(font);
		font_ready = true;
	}
	ui_begin(&nothing, scale);
}

/* Where the buttons begin: after the hint, if there is one. */
static int buttons_from(const struct bar *bar) {
	return bar->hint == NULL ? bar_pad :
		bar_pad + button_pad + width_of(bar->hint, text_size) + button_pad;
}

static int bar_width(const struct bar *bar) {
	int width = buttons_from(bar);
	for (int i = 0; bar->buttons[i].text != NULL; i++) {
		width += button_width(&bar->buttons[i]) + (i > 0 ? 2 : 0);
	}
	return width + bar_pad;
}

/* Cuts the corners round and hands the picture over with them clear: a picture
 * of draw.c's has no alpha of its own. */
static struct wl_buffer *rounded(struct picture *picture, int radius) {
	int width = picture->width, height = picture->height;
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			uint32_t *pixel = &picture->pixels[y * width + x];
			int dx = x < radius ? radius - x : x >= width - radius ? x - (width - radius) + 1 : 0;
			int dy = y < radius ? radius - y : y >= height - radius ? y - (height - radius) + 1 : 0;
			uint32_t cover = 0;
			if (dx == 0 || dy == 0) {
				*pixel |= 0xff000000;
				continue;
			}
			/* Sixteen points of the pixel, in quarters. */
			for (int i = 0; i < 16; i++) {
				int px = dx * 8 - 1 - i % 4 * 2, py = dy * 8 - 1 - i / 4 * 2;
				cover += px * px + py * py <= radius * radius * 64;
			}
			uint32_t alpha = cover * 255 / 16, out = alpha << 24;
			for (int shift = 0; shift < 24; shift += 8) {
				out |= (*pixel >> shift & 0xff) * alpha / 255 << shift;
			}
			*pixel = out;
		}
	}
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, picture->fd, (int32_t)picture->size);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4,
		WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	munmap(picture->pixels, picture->size);
	close(picture->fd);
	return buffer;
}

static bool begin(struct picture *picture, int width, int height, int scale) {
	if (!picture_open(picture, (width * scale + 60) / 120, (height * scale + 60) / 120)) {
		return false;
	}
	ui_begin(picture, scale);
	ui_fill(0, 0, width, height, color_edge);
	/* A line of one pixel, at any scale, that follows the corners. */
	ui_round(0, 0, width, height, corner, color_edge, 255);
	return true;
}

static struct wl_buffer *word_draw(const char *text, int scale, int *width, int *height) {
	struct picture picture;
	ready(scale);
	*width = word_pad * 2 + width_of(text, text_size);
	*height = word_height;
	if (!begin(&picture, *width, *height, scale)) {
		*width = 0;
		return NULL;
	}
	ui_fill(0, 0, *width, *height, color_back);
	ui_font(text_size);
	ui_text(word_pad, (word_height - ui_line_height()) / 2, text, *width, color_text);
	return rounded(&picture, ui_px(6));
}

static struct wl_buffer *bar_draw(int which, int hover, int scale, int *width, int *height) {
	const struct bar *bar = &bars[which];
	struct picture picture;
	ready(scale);
	*width = bar_width(bar);
	*height = bar_height;
	if (!begin(&picture, *width, *height, scale)) {
		*width = 0;
		return NULL;
	}
	ui_round(1, 1, *width - 2, bar_height - 2, corner - 1, color_back, 255);
	ui_font(text_size);
	int line = ui_line_height();
	if (bar->hint != NULL) {
		ui_text(bar_pad + button_pad, (bar_height - line) / 2, bar->hint, *width, color_dim);
	}
	int x = buttons_from(bar);
	for (int i = 0; bar->buttons[i].text != NULL; i++) {
		const struct button *button = &bar->buttons[i];
		int wide = button_width(button), key = width_of(button->key, key_size);
		bool over = hover == i + 1, main_one = i == 0;
		if (over || main_one) {
			ui_round(x, bar_pad, wide, bar_height - bar_pad * 2, 6, main_one ?
				over ? color_accent_hover : color_accent : color_hover, 255);
		}
		ui_font(text_size);
		ui_text(x + button_pad, (bar_height - line) / 2, button->text, wide, color_text);
		int key_x = x + wide - button_pad - key - key_pad * 2;
		ui_round(key_x, (bar_height - 18) / 2, key + key_pad * 2, 18, 4, 0xffffff,
			main_one ? 50 : 26);
		ui_font(key_size);
		ui_text(key_x + key_pad, (bar_height - ui_line_height()) / 2, button->key, wide,
			main_one ? color_text : color_dim);
		x += wide + 2;
	}
	return rounded(&picture, ui_px(corner));
}

static int button_at(int which, int x, int y, enum choose_do *what) {
	const struct bar *bar = &bars[which];
	int from = buttons_from(bar);
	*what = DO_NOTHING;
	for (int i = 0; bar->buttons[i].text != NULL; i++) {
		int wide = button_width(&bar->buttons[i]);
		if (x >= from && x < from + wide && y >= bar_pad && y < bar_height - bar_pad) {
			*what = bar->buttons[i].does;
			return i + 1;
		}
		from += wide + 2;
	}
	return 0;
}

static const struct veil_words words = {
	.word = word_draw,
	.bar = bar_draw,
};

void hud_open(void) {
	veil_words = &words;
	choose_button = button_at;
}

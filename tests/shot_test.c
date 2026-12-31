/*
 * tw-shot's parts that need no Wayland: boxes on a screen, the window at a
 * point, pixel formats, the PNG, the JPEG and the PDF, the line of
 * user-dirs.dirs, and one tall picture out of many of a made-up page.
 *
 *   shot-test                      runs the tests
 *   shot-test <file.png> [x,y]...  says what is in a PNG, for shot.sh:
 *                                  "<w>x<h> <rrggbb>..." and, on a line of
 *                                  its own, "<bytes> bytes, sum <sum>", in
 *                                  the words of tw-test-clip
 */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "encode.h"
#include "path.h"
#include "marks.h"
#include "page.h"
#include "pick.h"
#include "stitch.h"

static bool same(struct pick_box box, int x, int y, int width, int height) {
	return box.x == x && box.y == y && box.width == width && box.height == height;
}

static void test_boxes(void) {
	assert(same(pick_clip((struct pick_box){10, 20, 30, 40}, 100, 100), 10, 20, 30, 40));
	assert(same(pick_clip((struct pick_box){-10, -20, 30, 40}, 100, 100), 0, 0, 20, 20));
	assert(same(pick_clip((struct pick_box){90, 95, 30, 40}, 100, 100), 90, 95, 10, 5));
	assert(pick_clip((struct pick_box){100, 0, 10, 10}, 100, 100).width == 0);
	assert(pick_clip((struct pick_box){-10, 0, 10, 10}, 100, 100).width == 0);
	assert(pick_clip((struct pick_box){0, 0, 0, 10}, 100, 100).width == 0);
	assert(same(pick_clip((struct pick_box){5, 5, INT32_MAX, INT32_MAX}, 100, 100), 5, 5, 95, 95));
	/* Whichever way it is drawn, and past the edges. */
	assert(same(pick_between(10, 20, 40, 60, 100, 100), 10, 20, 30, 40));
	assert(same(pick_between(40, 60, 10, 20, 100, 100), 10, 20, 30, 40));
	assert(same(pick_between(40, 60, -500, 500, 100, 100), 0, 60, 40, 40));
}

static void test_scale(void) {
	assert(pick_scale(100, 1536, 1920) == 125);
	assert(pick_scale(1536, 1536, 1920) == 1920);
	assert(pick_scale(0, 1536, 1920) == 0);
	assert(pick_scale(3840, 3840, 2560) == 2560);
	assert(pick_scale(5, 0, 100) == 0);
	/* There and back is the same place, at any scale that magnifies. */
	for (int logical = 0; logical <= 1536; logical++) {
		assert(pick_scale(pick_scale(logical, 1536, 1920), 1920, 1536) == logical);
	}
}

static void test_windows(void) {
	const struct pick_window windows[] = {
		{1, false, {0, 0, 50, 100}},
		{2, false, {50, 0, 50, 100}},
		{3, true, {40, 40, 20, 20}}, /* in front of the next */
		{4, true, {30, 30, 20, 20}},
	};
	assert(pick_at(windows, 4, 10, 10)->id == 1);
	assert(pick_at(windows, 4, 49, 0)->id == 1 && pick_at(windows, 4, 50, 0)->id == 2);
	assert(pick_at(windows, 4, 45, 45)->id == 3);
	assert(pick_at(windows, 4, 31, 31)->id == 4);
	assert(pick_at(windows, 4, 100, 10) == NULL && pick_at(windows, 0, 10, 10) == NULL);
}

static void test_formats(void) {
	/* The colour 12 34 56 in each, as it lies in memory on this machine. */
	const uint32_t words[] = {0x00123456, 0x00563412};
	const uint32_t deep_rgb = 0x12u << 22 | 0x34u << 12 | 0x56u << 2;
	const uint32_t deep_bgr = 0x56u << 22 | 0x34u << 12 | 0x12u << 2;
	const unsigned char rgb[] = {0x56, 0x34, 0x12, 0, 0, 0xff};
	const unsigned char bgr[] = {0x12, 0x34, 0x56, 0xff, 0, 0};
	uint32_t out[2];
	pick_row(out, &words[0], PICK_XRGB8888, 1);
	assert(out[0] == 0xff123456);
	pick_row(out, &words[1], PICK_XBGR8888, 1);
	assert(out[0] == 0xff123456);
	pick_row(out, &deep_rgb, PICK_XRGB2101010, 1);
	assert(out[0] == 0xff123456);
	pick_row(out, &deep_bgr, PICK_XBGR2101010, 1);
	assert(out[0] == 0xff123456);
	pick_row(out, rgb, PICK_RGB888, 2);
	assert(out[0] == 0xff123456 && out[1] == 0xffff0000);
	pick_row(out, bgr, PICK_BGR888, 2);
	assert(out[0] == 0xff123456 && out[1] == 0xffff0000);
}

/* What a screen in HDR is sent for a colour of an ordinary window (docs/design.md),
 * worked out here the other way round from pick.c: ten bits each of PQ, BT.2020. */
static uint32_t sent_in_hdr(uint32_t color, double white) {
	static const double to_2020[3][3] = {{0.627404, 0.329283, 0.043313},
		{0.069097, 0.919540, 0.011362}, {0.016391, 0.088013, 0.895595}};
	double in[3];
	uint32_t word = 0;
	for (int i = 0; i < 3; i++) {
		in[i] = pow((color >> (16 - 8 * i) & 0xff) / 255.0, 2.2);
	}
	for (int i = 0; i < 3; i++) {
		double amount = to_2020[i][0] * in[0] + to_2020[i][1] * in[1] + to_2020[i][2] * in[2];
		double power = pow(amount * white / 10000, 0.1593017578125);
		double value = pow((0.8359375 + 18.8515625 * power) / (1 + 18.6875 * power), 78.84375);
		word |= (uint32_t)(value * 1023 + 0.5) << (10 * i);
	}
	return word;
}

static void test_hdr(void) {
	/* 336699 is 556175 if the bits are taken for ordinary ones, as was seen. */
	uint32_t word = sent_in_hdr(0x336699, 203), out;
	pick_row(&out, &word, PICK_XBGR2101010, 1);
	for (int shift = 0; shift < 24; shift += 8) {
		assert(abs((int)(out >> shift & 0xff) - (int)(0x556175 >> shift & 0xff)) <= 1);
	}
	static const int whites[] = {203, 100, 400};
	for (int i = 0; i < 3; i++) {
		pick_white(whites[i]);
		for (uint32_t red = 0; red < 256; red += 15) {
			for (uint32_t green = 0; green < 256; green += 15) {
				for (uint32_t blue = 0; blue < 256; blue += 15) {
					uint32_t color = red << 16 | green << 8 | blue;
					word = sent_in_hdr(color, whites[i]);
					pick_row(&out, &word, PICK_XBGR2101010_PQ, 1);
					/* Greys come back as they were. Of a strong colour ten bits
					 * of PQ do not hold all of the part that is nearly nothing:
					 * it is off by less than a hundredth of the white's light. */
					for (int shift = 0; shift < 24; shift += 8) {
						double is = (out >> shift & 0xff) / 255.0;
						double was = (color >> shift & 0xff) / 255.0;
						assert(fabs(pow(is, 2.2) - pow(was, 2.2)) < 0.01);
					}
					assert(red != green || green != blue || out == (0xff000000 | color));
				}
			}
		}
	}
	pick_white(203);
	word = sent_in_hdr(0x336699, 203);
	pick_row(&out, &word, PICK_XBGR2101010_PQ, 1);
	assert(out == 0xff336699);
	/* The very values tw sent a screen for it (the HDR test). */
	word = 343 | 389 << 10 | 471 << 20;
	pick_row(&out, &word, PICK_XBGR2101010_PQ, 1);
	assert(out == 0xff336699);
	uint32_t turned = (word & 0x3ff) << 20 | (word & 0xffc00) | word >> 20;
	pick_row(&out, &turned, PICK_XRGB2101010_PQ, 1);
	assert(out == 0xff336699);
	/* Brighter than white is white, and nothing is nothing. */
	const uint32_t ends[] = {0x3fffffff, 0};
	uint32_t both[2];
	pick_row(both, ends, PICK_XBGR2101010_PQ, 2);
	assert(both[0] == 0xffffffff && both[1] == 0xff000000);
	assert(pick_format_pq(PICK_XBGR2101010) == PICK_XBGR2101010_PQ);
	assert(pick_format_pq(PICK_XRGB8888) == PICK_XRGB8888);
}

static void test_user_dir(void) {
	const struct {
		const char *line, *path;
	} cases[] = {
		{"XDG_PICTURES_DIR=\"$HOME/Pictures\"\n", "/home/me/Pictures"},
		{"XDG_PICTURES_DIR=\"$HOME/Pictures/\"\n", "/home/me/Pictures"},
		{"XDG_PICTURES_DIR=\"$HOME/\"\n", "/home/me"},
		{"XDG_PICTURES_DIR=\"$HOME\"", "/home/me"},
		{"XDG_PICTURES_DIR=\"/data/my pictures\"\r\n", "/data/my pictures"},
		{"XDG_PICTURES_DIR=/data\n", "/data"},
		{"XDG_PICTURES_DIR=\"$HOMELAND/x\"\n", NULL},
		{"XDG_PICTURES_DIR=\"Pictures\"\n", NULL},
		{"XDG_PICTURES_DIR=\"\"\n", NULL},
		{"XDG_PICTURES_DIRS=\"/data\"\n", NULL},
		{"XDG_MUSIC_DIR=\"$HOME/Music\"\n", NULL},
		{"# XDG_PICTURES_DIR=\"/data\"\n", NULL},
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		char *path = path_user_dir(cases[i].line, "XDG_PICTURES_DIR", "/home/me");
		assert((path == NULL) == (cases[i].path == NULL));
		assert(path == NULL || strcmp(path, cases[i].path) == 0);
		free(path);
	}
}

static void made_up_row(uint32_t *out, int y, void *data) {
	int width = *(const int *)data;
	for (int x = 0; x < width; x++) {
		out[x] = 0xff000000 | (uint32_t)(x * 7919 + y * 104729) % 0xffffff;
	}
}

static void test_png(void) {
	int width = 137;
	size_t size = 0;
	unsigned char *bytes = png_encode(made_up_row, &width, width, 61, 2, &size);
	assert(bytes != NULL);
	png_image image = {.version = PNG_IMAGE_VERSION};
	assert(png_image_begin_read_from_memory(&image, bytes, size) != 0);
	assert(image.width == 137 && image.height == 61);
	image.format = PNG_FORMAT_RGB;
	unsigned char *pixels = malloc(PNG_IMAGE_SIZE(image));
	assert(pixels != NULL && png_image_finish_read(&image, NULL, pixels, 0, NULL) != 0);
	uint32_t row[137];
	for (int y = 0; y < 61; y++) {
		made_up_row(row, y, &width);
		for (int x = 0; x < width; x++) {
			const unsigned char *at = pixels + (y * width + x) * 3;
			assert((row[x] & 0xffffff) ==
				((uint32_t)at[0] << 16 | (uint32_t)at[1] << 8 | at[2]));
		}
	}
	free(pixels);
	free(bytes);
}

/* --- A page scrolled through ------------------------------------------------------- */

enum {
	view_w = 610, /* no whole number of cells */
	view_h = 400,
	page_h = 3000,
};

/* The same line over and over. */
static uint32_t page_repeats(int x, int y) {
	return page_at(x, y % 22 + 22 * 4);
}

static uint32_t *view;

static void view_show(uint32_t (*page)(int x, int y), int top) {
	for (int y = 0; y < view_h; y++) {
		for (int x = 0; x < view_w; x++) {
			view[y * view_w + x] = page(x, top + y);
		}
	}
}

/* A bar of the window with something on it, over the page. */
static void view_bar(int x0, int y0, int width, int height, uint32_t color) {
	for (int y = y0; y < y0 + height; y++) {
		for (int x = x0; x < x0 + width; x++) {
			bool mark = x > x0 + 8 && x < x0 + width - 8 && y > y0 + 6 && y < y0 + height - 6 &&
				mixed((uint32_t)(x / 3), (uint32_t)(y / 3) + color) % 4 == 0;
			view[y * view_w + x] = mark ? 0xffe0e0e0 : color;
		}
	}
}

struct joined {
	uint32_t *pixels;
	int width, height, fd;
};

static struct joined join(struct stitch *stitch) {
	struct joined joined;
	joined.fd = stitch_finish(stitch, &joined.width, &joined.height);
	assert(joined.fd >= 0);
	size_t size = (size_t)view_w * (size_t)joined.height * 4;
	assert(lseek(joined.fd, 0, SEEK_END) == (off_t)size);
	joined.pixels = mmap(NULL, size, PROT_READ, MAP_SHARED, joined.fd, 0);
	assert(joined.pixels != MAP_FAILED);
	return joined;
}

static void part(struct joined *joined) {
	munmap(joined->pixels, (size_t)view_w * (size_t)joined->height * 4);
	close(joined->fd);
}

/* The rows from `first` to `end` of the columns to `width` are the page's. */
static void is_page(const struct joined *joined, uint32_t (*page)(int x, int y), int x0,
		int width, int first, int end) {
	for (int y = first; y < end; y++) {
		for (int x = x0; x < width; x++) {
			if (joined->pixels[y * view_w + x] != page(x, y)) {
				fprintf(stderr, "%d,%d is %08x\n", x, y, joined->pixels[y * view_w + x]);
				abort();
			}
		}
	}
}

/* Where the wheel takes it: a short way first, then as far as is asked for. */
static const int stops[] = {0, 57, 230, 398, 570, 700, 871, 1040, 1200, 1377, 1500, 1660, 1830,
	2000, 2160, 2333, 2500, 2600};
enum { stop_count = sizeof(stops) / sizeof(stops[0]) };

static void test_stitch_plain(void) {
	struct stitch *stitch = stitch_new(view_w, view_h, page_h);
	int moved;
	for (int i = 0; i < stop_count; i++) {
		view_show(page_at, stops[i]);
		assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED);
		assert(moved == (i > 0 ? stops[i] - stops[i - 1] : 0));
		/* The same again, and with a caret that blinks. */
		assert(stitch_add(stitch, view, 0, &moved) == STITCH_SAME);
		view_bar(300, 200, 2, 16, 0xff000000);
		assert(stitch_add(stitch, view, 0, &moved) == STITCH_SAME && moved == 0);
	}
	assert(stitch_rows(stitch) == page_h);
	view_show(page_at, 2700);
	assert(stitch_add(stitch, view, 0, &moved) == STITCH_FULL);
	struct joined joined = join(stitch);
	assert(joined.width == view_w && joined.height == page_h);
	is_page(&joined, page_at, 0, view_w, 0, page_h);
	part(&joined);
}

/* Something else altogether, and nothing of it may reach the page. */
static uint32_t page_other(int x, int y) {
	return page_at(x + 7, y * 3 + 100000);
}

static void test_stitch_lost(void) {
	struct stitch *stitch = stitch_new(view_w, view_h, page_h);
	int moved;
	view_show(page_at, 0);
	assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED);
	view_show(page_other, 0);
	assert(stitch_add(stitch, view, 0, &moved) == STITCH_LOST);
	assert(stitch_add(stitch, view, 150, &moved) == STITCH_LOST && moved == 0);
	/* Too far: nothing of the last picture is left in it. */
	view_show(page_at, view_h + 50);
	assert(stitch_add(stitch, view, 0, &moved) == STITCH_LOST);
	/* Found again where it was, it goes on. */
	view_show(page_at, 120);
	assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED && moved == 120);
	struct joined joined = join(stitch);
	assert(joined.height == view_h + 120);
	is_page(&joined, page_at, 0, view_w, 0, view_h + 120);
	part(&joined);
}

/* Lines all alike: which of them it is only the wheel knows. */
static void test_stitch_repeats(void) {
	struct stitch *stitch = stitch_new(view_w, view_h, page_h);
	int moved;
	view_show(page_repeats, 0);
	assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED);
	view_show(page_repeats, 57);
	assert(stitch_add(stitch, view, 0, &moved) == STITCH_LOST);
	assert(stitch_add(stitch, view, 57, &moved) == STITCH_MOVED && moved == 57);
	view_show(page_repeats, 57 + 171);
	assert(stitch_add(stitch, view, 171, &moved) == STITCH_MOVED && moved == 171);
	struct joined joined = join(stitch);
	is_page(&joined, page_repeats, 0, view_w, 0, view_h + 228);
	part(&joined);
}

/* A header and a footer that stand still, with a shadow under the one, and a
 * button floating over the page. */
static void test_stitch_header(void) {
	struct stitch *stitch = stitch_new(view_w, view_h, page_h);
	int moved;
	for (int i = 0; i < stop_count; i++) {
		view_show(page_at, stops[i]);
		view_bar(0, 0, view_w, 50, 0xff303060);
		for (int y = 50; y < 56; y++) {
			for (int x = 0; x < view_w; x++) {
				uint32_t *at = &view[y * view_w + x];
				*at = 0xff000000 | (*at & 0xfefefe) >> 1;
			}
		}
		view_bar(0, view_h - 30, view_w, 30, 0xff604030);
		view_bar(500, 310, 41, 41, 0xff206020);
		assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED);
	}
	struct joined joined = join(stitch);
	assert(joined.width == view_w && joined.height == page_h);
	/* The header once, at the top; the footer once, at the end; and neither
	 * anywhere between. */
	assert(joined.pixels[2 * view_w + 2] == 0xff303060);
	assert(joined.pixels[(page_h - 2) * view_w + 2] == 0xff604030);
	is_page(&joined, page_at, 0, view_w, 56, page_h - 90);
	is_page(&joined, page_at, 0, 490, 56, page_h - 30);
	part(&joined);
}

/* A footer that lets the page through, so that it never looks the same. */
static void test_stitch_glass(void) {
	struct stitch *stitch = stitch_new(view_w, view_h, page_h);
	int moved;
	for (int i = 0; i < stop_count; i++) {
		view_show(page_at, stops[i]);
		for (int y = view_h - 40; y < view_h; y++) {
			for (int x = 0; x < view_w; x++) {
				uint32_t *at = &view[y * view_w + x];
				*at = 0xff000000 | (((*at & 0xfcfcfc) >> 2) + 0x203040);
			}
		}
		assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED);
	}
	struct joined joined = join(stitch);
	is_page(&joined, page_at, 0, view_w, 0, page_h - 40);
	part(&joined);
}

/* A bar at the side is there once, and what is behind it from there on; the
 * scrollbar at the right not at all. */
static uint32_t page_beside(int x, int y) {
	return x < 130 ? 0xfff0f0f4 : x >= 590 ? WHITE : page_at(x - 110, y);
}

static void test_stitch_sides(void) {
	struct stitch *stitch = stitch_new(view_w, view_h, page_h);
	int moved;
	for (int i = 0; i < stop_count; i++) {
		view_show(page_beside, stops[i]);
		for (int line = 0; line < 9; line++) {
			for (int y = 20 + line * 30; y < 32 + line * 30; y++) {
				for (int x = 16; x < 16 + 60 + line * 5; x++) {
					view[y * view_w + x] = mixed((uint32_t)x / 2, (uint32_t)y / 2) % 3 == 0 ?
						0xff404040 : 0xfff0f0f4;
				}
			}
		}
		for (int y = 0; y < view_h; y++) {
			for (int x = view_w - 12; x < view_w; x++) {
				int thumb = stops[i] * view_h / page_h;
				view[y * view_w + x] = y >= thumb && y < thumb + 53 && x > view_w - 10 ?
					0xff909090 : 0xffe8e8e8;
			}
		}
		assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED);
	}
	struct joined joined = join(stitch);
	assert(joined.height == page_h && joined.width <= view_w - 9 && joined.width >= view_w - 32);
	is_page(&joined, page_beside, 130, joined.width < 590 ? joined.width : 590, 0, page_h);
	is_page(&joined, page_beside, 0, 130, view_h, page_h);
	/* The bar itself, all of it, where the first picture has it. */
	for (int line = 0; line < 9; line++) {
		for (int x = 16; x < 76; x++) {
			bool dark = mixed((uint32_t)x / 2, (uint32_t)(25 + line * 30) / 2) % 3 == 0;
			assert(joined.pixels[(25 + line * 30) * view_w + x] ==
				(dark ? 0xff404040 : 0xfff0f0f4));
		}
	}
	part(&joined);
}

/* A round button over the ends of the lines, with a shadow that they are seen
 * through, in a window with a header that is scrolled by nearly half of it, and
 * once by next to nothing. */
static void test_stitch_button(void) {
	static const int tops[] = {0, 60, 240, 420, 600, 624, 744, 924, 1104, 1224, 1404, 1584};
	enum { count = sizeof(tops) / sizeof(tops[0]) };
	struct stitch *stitch = stitch_new(view_w, view_h, page_h);
	int moved;
	for (int i = 0; i < count; i++) {
		view_show(page_at, tops[i]);
		view_bar(0, 0, view_w, 62, 0xff303060);
		for (int y = 320; y < 392; y++) {
			for (int x = 500; x < 572; x++) {
				int far = (x - 536) * (x - 536) + (y - 356) * (y - 356);
				uint32_t *at = &view[y * view_w + x];
				uint32_t under = *at & 0xff;
				under = under * (128 + (uint32_t)far * 127 / (36 * 36)) / 255;
				if (far < 36 * 36) {
					*at = far < 28 * 28 ? 0xff22aa77 :
						0xff000000 | under << 16 | under << 8 | under;
				}
			}
		}
		assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED);
	}
	struct joined joined = join(stitch);
	assert(joined.width == view_w);
	is_page(&joined, page_at, 0, view_w, 62, joined.height - 80);
	part(&joined);
}

/* The page is not left with holes by a picture that plays on it. */
static void test_stitch_video(void) {
	struct stitch *stitch = stitch_new(view_w, view_h, page_h);
	int moved;
	for (int i = 0; i < 8; i++) {
		view_show(page_at, stops[i]);
		for (int y = 0; y < view_h; y++) {
			int on_page = stops[i] + y;
			for (int x = 300; x < 560 && on_page >= 500 && on_page < 650; x++) {
				view[y * view_w + x] = 0xff000000 | mixed((uint32_t)x, (uint32_t)(y + i * 977));
			}
		}
		assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED);
	}
	struct joined joined = join(stitch);
	is_page(&joined, page_at, 0, 290, 0, joined.height);
	is_page(&joined, page_at, 0, view_w, 660, joined.height);
	part(&joined);
}

static uint32_t page_blank(int x, int y) {
	return WHITE;
}

/* Tiles all alike but for what is written under them, 148 and a half pixels
 * apart, as things are at a scale of 1.25: a page that goes on by a tile looks
 * much as before, and each thing on it goes by one or the other. */
static void test_stitch_halves(void) {
	struct stitch *stitch = stitch_new(view_w, view_h, page_h);
	int moved, all = view_h;
	for (int i = 0; i < 12; i++) {
		int top = i * 297; /* in halves */
		view_show(page_blank, 0);
		for (int row = 0; row < 16; row++) {
			int tile = (row * 297 + 20 - top) / 2, words = (row * 297 + 241 - top) / 2;
			for (int x = 30; x < 570; x++) {
				bool in = x % 180 >= 30 && x % 180 < 150;
				for (int y = 0; in && y < 100; y++) {
					if (tile + y >= 0 && tile + y < view_h) {
						view[(tile + y) * view_w + x] = 0xffc0c0b0;
					}
				}
				for (int y = 0; in && y < 14; y++) {
					if (words + y >= 0 && words + y < view_h &&
							mixed((uint32_t)(x / 2 + row * 1000), (uint32_t)(y / 2)) % 3 == 0) {
						view[(words + y) * view_w + x] = 0xff202020;
					}
				}
			}
		}
		assert(stitch_add(stitch, view, 0, &moved) == STITCH_MOVED);
		assert(i == 0 || moved == 148 || moved == 149);
		all += moved;
	}
	assert(stitch_rows(stitch) == all);
	struct joined joined = join(stitch);
	/* Every tile is there, whole. */
	int tiles = 0;
	for (int y = 1; y < joined.height; y++) {
		tiles += joined.pixels[y * view_w + 100] == 0xffc0c0b0 &&
			joined.pixels[(y - 1) * view_w + 100] != 0xffc0c0b0;
	}
	assert(tiles == 14);
	part(&joined);
}

static void test_stitch(void) {
	view = malloc((size_t)view_w * view_h * 4);
	assert(view != NULL);
	test_stitch_plain();
	test_stitch_lost();
	test_stitch_repeats();
	test_stitch_header();
	test_stitch_glass();
	test_stitch_sides();
	test_stitch_button();
	test_stitch_video();
	test_stitch_halves();
	free(view);
}

static void test_grips(void) {
	const struct pick_box box = {100, 100, 200, 100};
	assert(pick_cursor(PICK_LEFT) == SEAT_CURSOR_RESIZE_COLUMN);
	assert(pick_cursor(PICK_BOTTOM) == SEAT_CURSOR_RESIZE_ROW);
	assert(pick_cursor(PICK_LEFT | PICK_TOP) == SEAT_CURSOR_RESIZE_FALLING);
	assert(pick_cursor(PICK_RIGHT | PICK_TOP) == SEAT_CURSOR_RESIZE_RISING);
	assert(pick_cursor(PICK_MOVE) == SEAT_CURSOR_MOVE);
	assert(pick_cursor(0) == SEAT_CURSOR_CROSSHAIR);
	assert(pick_grip(box, 100, 150, 8) == PICK_LEFT);
	assert(pick_grip(box, 306, 150, 8) == PICK_RIGHT);
	assert(pick_grip(box, 95, 95, 8) == (PICK_LEFT | PICK_TOP));
	assert(pick_grip(box, 300, 200, 8) == (PICK_RIGHT | PICK_BOTTOM));
	assert(pick_grip(box, 200, 150, 8) == PICK_MOVE);
	assert(pick_grip(box, 200, 220, 8) == 0 && pick_grip((struct pick_box){0}, 0, 0, 8) == 0);
	/* A small one can still be moved. */
	assert(pick_grip((struct pick_box){10, 10, 12, 12}, 16, 16, 8) == PICK_MOVE);
	assert(same(pick_pull(box, PICK_LEFT, -30, 99, 1000, 1000), 70, 100, 230, 100));
	assert(same(pick_pull(box, PICK_LEFT, 500, 0, 1000, 1000), 299, 100, 1, 100));
	assert(same(pick_pull(box, PICK_RIGHT | PICK_BOTTOM, 5000, -500, 1000, 1000),
		100, 100, 900, 1));
	assert(same(pick_pull(box, PICK_MOVE, 5000, -500, 1000, 1000), 800, 0, 200, 100));
	assert(same(pick_pull(box, PICK_MOVE, 3, -4, 1000, 1000), 103, 96, 200, 100));
}

static void test_pdf(void) {
	int width = 137;
	size_t size = 0;
	unsigned char *pdf = pdf_encode(made_up_row, &width, width, 61, 2, &size);
	assert(pdf != NULL && size > 500 && memcmp(pdf, "%PDF-1.5\n", 9) == 0);
	assert(memcmp(pdf + size - 6, "%%EOF\n", 6) == 0);
	/* Every object is where the table says. */
	char *text = malloc(size + 1);
	assert(text != NULL);
	memcpy(text, pdf, size);
	text[size] = '\0';
	const char *table = NULL;
	for (size_t i = 0; i + 10 < size; i++) {
		if (memcmp(text + i, "startxref\n", 10) == 0) {
			long at = strtol(text + i + 10, NULL, 10);
			assert(at > 0 && (size_t)at < size);
			table = text + at;
		}
	}
	assert(table != NULL && strncmp(table, "xref\n0 6\n", 9) == 0);
	for (int i = 1; i < 6; i++) {
		long at = strtol(table + 9 + i * 20, NULL, 10);
		assert(at > 0 && (size_t)at < size && strtol(text + at, NULL, 10) == i);
	}
	free(text);
	free(pdf);
}

static void test_jpeg(void) {
	int width = 137;
	size_t size = 0;
	unsigned char *jpeg = jpeg_encode(made_up_row, &width, width, 61, 90, &size);
	if (!jpeg_can()) {
		assert(jpeg == NULL);
		return;
	}
	assert(jpeg != NULL && size > 100 && jpeg[0] == 0xff && jpeg[1] == 0xd8 &&
		jpeg[size - 2] == 0xff && jpeg[size - 1] == 0xd9);
	free(jpeg);
	assert(jpeg_encode(made_up_row, &width, width, 70000, 90, &size) == NULL);
}

/* shot-test page <file.png> <rows> <header>: whether it is all of a page (page.h)
 * of so many rows, in a window whose own first `header` rows stand still. */
static int page_check(const char *path, int rows, int header) {
	png_image image = {.version = PNG_IMAGE_VERSION};
	if (png_image_begin_read_from_file(&image, path) == 0) {
		fprintf(stderr, "%s: %s\n", path, image.message);
		return 1;
	}
	image.format = PNG_FORMAT_RGB;
	unsigned char *pixels = malloc(PNG_IMAGE_SIZE(image));
	if (pixels == NULL || png_image_finish_read(&image, NULL, pixels, 0, NULL) == 0) {
		free(pixels);
		return 1;
	}
	int wrong = 0;
	for (uint32_t i = 0; i < image.width * image.height; i++) {
		uint32_t pixel = (uint32_t)pixels[i * 3] << 16 | (uint32_t)pixels[i * 3 + 1] << 8 |
			pixels[i * 3 + 2];
		int x = (int)(i % image.width), y = (int)(i / image.width);
		uint32_t right = y < header ? PAGE_HEADER : page_at(x, y);
		if (pixel != (right & 0xffffff) && wrong++ == 0) {
			printf("%d,%d is %06x; ", x, y, pixel);
		}
	}
	free(pixels);
	printf("%ux%u, %d wrong\n", image.width, image.height, wrong);
	return wrong != 0 || (int)image.height != rows;
}

static int describe(int argc, char *argv[]) {
	if (argc == 5 && strcmp(argv[1], "page") == 0) {
		return page_check(argv[2], atoi(argv[3]), atoi(argv[4]));
	}
	png_image image = {.version = PNG_IMAGE_VERSION};
	if (png_image_begin_read_from_file(&image, argv[1]) == 0) {
		fprintf(stderr, "%s: %s\n", argv[1], image.message);
		return 1;
	}
	image.format = PNG_FORMAT_RGB;
	unsigned char *pixels = malloc(PNG_IMAGE_SIZE(image));
	if (pixels == NULL || png_image_finish_read(&image, NULL, pixels, 0, NULL) == 0) {
		fprintf(stderr, "%s: %s\n", argv[1], image.message);
		free(pixels);
		return 1;
	}
	printf("%ux%u", image.width, image.height);
	for (int i = 2; i < argc; i++) {
		unsigned x = 0, y = 0;
		if (sscanf(argv[i], "%u,%u", &x, &y) == 2 && x < image.width && y < image.height) {
			const unsigned char *at = pixels + ((size_t)y * image.width + x) * 3;
			printf(" %02x%02x%02x", at[0], at[1], at[2]);
		} else {
			printf(" outside");
		}
	}
	free(pixels);
	FILE *file = fopen(argv[1], "rb");
	size_t count = 0;
	uint32_t sum = 0;
	for (int byte; file != NULL && (byte = fgetc(file)) != EOF; count++) {
		sum += (unsigned char)byte;
	}
	if (file != NULL) {
		fclose(file);
	}
	printf("\n%zu bytes, sum %u\n", count, sum);
	return 0;
}

/* --- The editor's marks ------------------------------------------------------------- */

enum { paper_w = 320, paper_h = 160 };

/* Something written in two colours, a different thing for each `what`. */
static uint32_t *paper(uint32_t what, uint32_t ink, uint32_t back) {
	uint32_t *pixels = malloc((size_t)paper_w * paper_h * 4);
	assert(pixels != NULL);
	for (uint32_t i = 0; i < paper_w * paper_h; i++) {
		pixels[i] = mixed(i % paper_w / 3 + what, i / paper_w / 3) % 4 == 0 ? ink : back;
	}
	return pixels;
}

static struct mark *mark_from(enum mark_kind kind, float x0, float y0, float x1, float y1) {
	struct mark *mark = mark_new(kind);
	assert(mark != NULL);
	mark->from = (struct point){x0, y0};
	mark->to = (struct point){x1, y1};
	mark->width = 4;
	mark->color = 0xe03030;
	mark->seed = 77;
	return mark;
}

/* What is hidden is gone: two different texts come out as the very same
 * picture, so nothing of either is in it. Beside it nothing is touched. */
static void test_marks_hide(void) {
	uint32_t *papers[2] = {paper(1, 0xff102030, 0xfff0f0e0), paper(5000, 0xff102030, 0xfff0f0e0)};
	uint32_t *whole = paper(1, 0xff102030, 0xfff0f0e0);
	struct pick_box box = {0};
	for (int i = 0; i < 2; i++) {
		struct mark *mark = mark_from(MARK_HIDE, 250, 120, 40, 30); /* drawn backwards */
		mark_look(mark, papers[i], paper_w, paper_w, paper_h);
		const struct sheet sheet = {papers[i], paper_w, paper_w, paper_h, 1, 0, 0};
		mark_draw(&sheet, mark);
		box = mark_bounds(mark);
		mark_drop(mark);
	}
	assert(box.x <= 40 && box.y <= 30 && box.x + box.width >= 250 && box.y + box.height >= 120);
	for (int y = 0; y < paper_h; y++) {
		for (int x = 0; x < paper_w; x++) {
			bool in = x >= box.x && y >= box.y && x < box.x + box.width && y < box.y + box.height;
			size_t at = (size_t)y * paper_w + (size_t)x;
			assert(papers[0][at] == (in ? papers[1][at] : whole[at]));
		}
	}
	free(whole);
	free(papers[0]);
	free(papers[1]);
}

/* Each kind draws, inside its bounds, and is hit where it is. In strips, as it
 * is saved, it is the same as at once. */
static void test_marks_draw(void) {
	static const enum mark_kind kinds[] = {MARK_ARROW, MARK_LINE, MARK_BOX, MARK_ELLIPSE,
		MARK_PEN, MARK_MARKER, MARK_NUMBER, MARK_HIDE};
	for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
		struct mark *mark = mark_from(kinds[k], 60, 40, 200, 110);
		mark->number = 3;
		mark->width = kinds[k] == MARK_NUMBER ? 24 : 4;
		for (int i = 0; i < 8 && (kinds[k] == MARK_PEN || kinds[k] == MARK_MARKER); i++) {
			assert(mark_point(mark, 60 + (float)i * 20, 40 + (float)i * 10));
		}
		uint32_t *before = paper(9, 0xff000000, WHITE), *at_once = paper(9, 0xff000000, WHITE);
		uint32_t *strips = paper(9, 0xff000000, WHITE);
		mark_look(mark, before, paper_w, paper_w, paper_h);
		mark_draw(&(struct sheet){at_once, paper_w, paper_w, paper_h, 1, 0, 0}, mark);
		for (int y = 0; y < paper_h; y += 32) {
			mark_draw(&(struct sheet){strips + y * paper_w, paper_w, paper_w, 32, 1, 0, y}, mark);
		}
		assert(memcmp(at_once, strips, (size_t)paper_w * paper_h * 4) == 0);
		struct pick_box box = mark_bounds(mark);
		int touched = 0;
		for (int y = 0; y < paper_h; y++) {
			for (int x = 0; x < paper_w; x++) {
				bool changed = at_once[y * paper_w + x] != before[y * paper_w + x];
				touched += changed;
				assert(!changed || (x >= box.x - 1 && y >= box.y - 1 && x <= box.x + box.width &&
					y <= box.y + box.height));
			}
		}
		assert(touched > 50);
		assert(mark_hit(mark, 60, 41, 3) || kinds[k] == MARK_ELLIPSE);
		assert(!mark_hit(mark, 300, 150, 3));
		free(before);
		free(at_once);
		free(strips);
		mark_drop(mark);
	}
}

/* A mark is inside its bounds however large it is: what is saved is made of
 * strips, and one that its bounds are not in does not have it drawn. */
static void test_marks_large(void) {
	struct mark *mark = mark_from(MARK_NUMBER, 200, 90, 200, 90);
	mark->number = 8;
	mark->width = 80;
	uint32_t *before = paper(9, 0xff000000, WHITE), *after = paper(9, 0xff000000, WHITE);
	mark_draw(&(struct sheet){after, paper_w, paper_w, paper_h, 1, 0, 0}, mark);
	struct pick_box box = mark_bounds(mark);
	for (int y = 0; y < paper_h; y++) {
		for (int x = 0; x < paper_w; x++) {
			assert(after[y * paper_w + x] == before[y * paper_w + x] || (x >= box.x && y >= box.y &&
				x < box.x + box.width && y < box.y + box.height));
		}
	}
	free(before);
	free(after);
	mark_drop(mark);
}

/* Half as large, what is hidden does not look larger than it is. */
static void test_marks_hide_small(void) {
	uint32_t *all = paper(9, WHITE, WHITE);
	struct mark *mark = mark_from(MARK_HIDE, 41, 31, 101, 91);
	mark_draw(&(struct sheet){all, paper_w, paper_w / 2, paper_h / 2, 0.5, 0, 0}, mark);
	assert(all[40 * paper_w + 20] == WHITE && all[40 * paper_w + 50] == WHITE);
	assert(all[40 * paper_w + 21] != WHITE && all[40 * paper_w + 49] != WHITE);
	free(all);
	mark_drop(mark);
}

static void test_marks_history(void) {
	struct history history;
	assert(history_begin(&history, (struct pick_box){0, 0, 100, 100}));
	assert(!history_undo(&history) && !history_redo(&history));
	assert(history_add(&history, mark_from(MARK_LINE, 1, 1, 9, 9)));
	assert(history_add(&history, mark_from(MARK_BOX, 5, 5, 50, 50)));
	assert(history_crop(&history, (struct pick_box){10, 10, 20, 20}));
	assert(history_now(&history)->count == 2 && history_now(&history)->crop.width == 20);
	assert(history_undo(&history));
	assert(history_now(&history)->count == 2 && history_now(&history)->crop.width == 100);
	/* A mark that is moved is another; the one before it is still in the past. */
	struct mark *moved = mark_again(history_now(&history)->all[0]);
	assert(moved != NULL);
	mark_move(moved, 30, 0);
	assert(history_replace(&history, 0, moved));
	assert(!history_redo(&history)); /* what was undone went with that */
	assert(history_now(&history)->all[0]->from.x == 31);
	assert(history_undo(&history) && history_now(&history)->all[0]->from.x == 1);
	assert(history_redo(&history) && history_now(&history)->all[0]->from.x == 31);
	assert(history_remove(&history, 0) && history_now(&history)->count == 1);
	assert(history_now(&history)->all[0]->kind == MARK_BOX);
	/* Every step that ever was has a serial of its own, also in an old one's
	 * place: that is what tells whether the present one was saved. */
	unsigned long saved = history_now(&history)->serial;
	assert(history_undo(&history) && history_now(&history)->serial != saved);
	assert(history_redo(&history) && history_now(&history)->serial == saved);
	assert(history_undo(&history) && history_add(&history, mark_from(MARK_LINE, 1, 1, 9, 9)));
	assert(history_now(&history)->serial != saved);
	/* Changed without a step: one undo takes back both. */
	saved = history_now(&history)->serial;
	assert(history_replace(&history, 0, mark_from(MARK_LINE, 2, 1, 9, 9)));
	assert(history_amend(&history, 0, mark_from(MARK_LINE, 3, 1, 9, 9)));
	assert(history_now(&history)->serial != saved && history_now(&history)->all[0]->from.x == 3);
	assert(history_undo(&history) && history_now(&history)->serial == saved);
	assert(history_now(&history)->all[0]->from.x == 31);
	assert(history_undo(&history) && history_remove(&history, 0));
	/* More than it keeps. */
	for (int i = 0; i < 1000; i++) {
		assert(history_add(&history, mark_from(MARK_LINE, 1, 1, 9, 9)));
	}
	assert(history_now(&history)->count == 1001);
	while (history_undo(&history)) {
	}
	history_end(&history);
}

int main(int argc, char *argv[]) {
	if (argc > 1) {
		return describe(argc, argv);
	}
	test_boxes();
	test_scale();
	test_windows();
	test_formats();
	test_hdr();
	test_user_dir();
	test_png();
	test_pdf();
	test_jpeg();
	test_grips();
	test_stitch();
	test_marks_hide();
	test_marks_draw();
	test_marks_history();
	test_marks_large();
	test_marks_hide_small();
	puts("ok");
	return 0;
}

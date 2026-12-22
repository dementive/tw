/*
 * tw-shot's parts that need no Wayland: boxes on a screen, the window at a
 * point, pixel formats, the PNG, and the line of user-dirs.dirs.
 *
 *   shot-test                      runs the tests
 *   shot-test <file.png> [x,y]...  says what is in a PNG, for shot.sh:
 *                                  "<w>x<h> <rrggbb>..." and, on a line of
 *                                  its own, "<bytes> bytes, sum <sum>", in
 *                                  the words of tw-test-clip
 */
#undef NDEBUG
#include <assert.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "encode.h"
#include "path.h"
#include "pick.h"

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

static int describe(int argc, char *argv[]) {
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

int main(int argc, char *argv[]) {
	if (argc > 1) {
		return describe(argc, argv);
	}
	test_boxes();
	test_scale();
	test_windows();
	test_formats();
	test_user_dir();
	test_png();
	puts("ok");
	return 0;
}

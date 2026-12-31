/*
 * Pictures read from and written to PNG files (through libpng, which wlroots
 * already needs), and scaled. The thumbnails and the icons are these.
 */
#ifndef TW_FILES_IMAGE_H
#define TW_FILES_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Pixels as 0xAARRGGBB, not premultiplied, `width` to a row. */
struct image {
	int width, height;
	uint32_t *pixels;
};

enum {
	image_pixels_usual = 64 * 1000 * 1000, /* the most of a picture an app takes in itself */
};

/* Average straight-alpha pixels in a rectangle inside the image. */
static inline uint32_t image_average(const uint32_t *source, int stride, long x0, long y0, long x1, long y1) {
	uint64_t a = 0, r = 0, g = 0, b = 0;
	for (long y = y0; y < y1; y++) {
		for (long x = x0; x < x1; x++) {
			uint32_t p = source[(size_t)y * (size_t)stride + (size_t)x], alpha = p >> 24;
			a += alpha;
			r += (p >> 16 & 0xff) * alpha;
			g += (p >> 8 & 0xff) * alpha;
			b += (p & 0xff) * alpha;
		}
	}
	uint64_t count = (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
	return a == 0 ? 0 : (uint32_t)(a / count) << 24 | (uint32_t)(r / a) << 16 |
		(uint32_t)(g / a) << 8 | (uint32_t)(b / a);
}

/* A PNG file as a picture, or NULL if it is not one, is too big, or cannot be
 * read. */
struct image *image_load(const char *path);
/* The same with a limit of the caller's, as a child that does nothing else may
 * have. */
struct image *image_load_within(const char *path, long pixels_max);
/* And from a PNG held in memory. */
struct image *image_load_memory(const void *data, size_t size, long pixels_max);
void image_free(struct image *image);
/* The value of a text chunk of a PNG file ("Thumb::MTime"), without reading
 * its pixels. False if the file has none of that name. */
bool image_text(const char *path, const char *key, char *out, size_t length);
/* Writes a picture as a PNG with text chunks, as the file's owner alone may
 * read it (0600, as the thumbnail standard has it). */
bool image_save(const char *path, const struct image *image, const char *const *keys,
	const char *const *values, size_t texts);
/* The picture scaled to fill a box of this size, keeping its shape: the box
 * is filled on its longer side. In a new picture; NULL if there is no memory. */
struct image *image_fit(const struct image *image, int box_width, int box_height);
/* A picture of this size, clear. */
struct image *image_new(int width, int height);

#endif

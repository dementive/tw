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

/* A PNG file as a picture, or NULL if it is not one, is too big (more than
 * 64 million pixels), or cannot be read. */
struct image *image_load(const char *path);
/* The same from a PNG held in memory. */
struct image *image_load_memory(const void *data, size_t size);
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

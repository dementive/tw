#define _GNU_SOURCE
#include <fcntl.h>
#include <limits.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "image.h"

static struct image *new_within(int width, int height, long pixels_max) {
	if (width <= 0 || height <= 0 || (long)width * height > pixels_max) {
		return NULL;
	}
	struct image *image = malloc(sizeof(*image));
	uint32_t *pixels = calloc((size_t)width * (size_t)height, sizeof(*pixels));
	if (image == NULL || pixels == NULL) {
		free(image);
		free(pixels);
		return NULL;
	}
	*image = (struct image){.width = width, .height = height, .pixels = pixels};
	return image;
}

struct image *image_new(int width, int height) {
	return new_within(width, height, image_pixels_usual);
}

void image_free(struct image *image) {
	if (image != NULL) {
		free(image->pixels);
		free(image);
	}
}

/* --- Reading ------------------------------------------------------------------- */

/* libpng says what is wrong on stderr by default; a file that is not a picture is not news. */
static void png_quiet(png_structp png, png_const_charp message) {
	(void)message;
	png_longjmp(png, 1);
}

static void png_quiet_warning(png_structp png, png_const_charp message) {
	(void)png;
	(void)message;
}

/* Sets libpng up on an open file, at its first chunk after the signature. */
static bool png_open_file(FILE *file, png_structp *png, png_infop *info) {
	if (file == NULL) {
		return false;
	}
	unsigned char signature[8];
	if (fread(signature, 1, sizeof(signature), file) != sizeof(signature) ||
			png_sig_cmp(signature, 0, sizeof(signature)) != 0) {
		fclose(file);
		return false;
	}
	*png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, png_quiet, png_quiet_warning);
	*info = *png != NULL ? png_create_info_struct(*png) : NULL;
	if (*png == NULL || *info == NULL) {
		png_destroy_read_struct(png, info, NULL);
		fclose(file);
		return false;
	}
	return true;
}

static bool png_open(const char *path, FILE **file, png_structp *png, png_infop *info) {
	*file = fopen(path, "rb");
	return png_open_file(*file, png, info);
}

/* Reads a picture from an open file, which it closes. */
static struct image *load_from(FILE *file, long pixels_max) {
	png_structp png;
	png_infop info;
	if (!png_open_file(file, &png, &info)) {
		return NULL;
	}
	/* volatile: assigned after setjmp() and freed after longjmp() back to it,
	 * where the value of any other is not defined. */
	struct image *volatile image = NULL;
	unsigned char *volatile row = NULL;
	if (setjmp(png_jmpbuf(png)) != 0) {
		free(row);
		image_free(image);
		png_destroy_read_struct(&png, &info, NULL);
		fclose(file);
		return NULL;
	}
	png_init_io(png, file);
	png_set_sig_bytes(png, 8);
	png_read_info(png, info);
	png_uint_32 width = png_get_image_width(png, info), height = png_get_image_height(png, info);
	int depth = png_get_bit_depth(png, info), type = png_get_color_type(png, info);
	/* libpng has its own limit to each, a million. */
	if (width == 0 || height == 0 || width > INT_MAX || height > INT_MAX) {
		png_error(png, "size");
	}
	if (depth == 16) {
		png_set_strip_16(png);
	}
	if (type == PNG_COLOR_TYPE_PALETTE) {
		png_set_palette_to_rgb(png);
	}
	if ((type == PNG_COLOR_TYPE_GRAY || type == PNG_COLOR_TYPE_GRAY_ALPHA) && depth < 8) {
		png_set_expand_gray_1_2_4_to_8(png);
	}
	if (png_get_valid(png, info, PNG_INFO_tRNS)) {
		png_set_tRNS_to_alpha(png);
	}
	if (type == PNG_COLOR_TYPE_GRAY || type == PNG_COLOR_TYPE_GRAY_ALPHA) {
		png_set_gray_to_rgb(png);
	}
	png_set_add_alpha(png, 0xff, PNG_FILLER_AFTER);
	int passes = png_set_interlace_handling(png);
	png_read_update_info(png, info);
	struct image *out_image = image = new_within((int)width, (int)height, pixels_max);
	unsigned char *line = row = malloc((size_t)width * 4);
	if (out_image == NULL || line == NULL) {
		png_error(png, "memory");
	}
	/* An interlaced picture is read in passes over the whole of it. */
	for (int pass = 0; pass < passes; pass++) {
		for (png_uint_32 y = 0; y < height; y++) {
			uint32_t *out = &out_image->pixels[y * width];
			if (pass > 0) {
				for (png_uint_32 x = 0; x < width; x++) {
					uint32_t p = out[x];
					line[x * 4] = (unsigned char)(p >> 16);
					line[x * 4 + 1] = (unsigned char)(p >> 8);
					line[x * 4 + 2] = (unsigned char)p;
					line[x * 4 + 3] = (unsigned char)(p >> 24);
				}
			}
			png_read_row(png, line, NULL);
			for (png_uint_32 x = 0; x < width; x++) {
				out[x] = (uint32_t)line[x * 4 + 3] << 24 | (uint32_t)line[x * 4] << 16 |
					(uint32_t)line[x * 4 + 1] << 8 | line[x * 4 + 2];
			}
		}
	}
	free(line);
	png_destroy_read_struct(&png, &info, NULL);
	fclose(file);
	return out_image;
}

struct image *image_load(const char *path) {
	return image_load_within(path, image_pixels_usual);
}

struct image *image_load_within(const char *path, long pixels_max) {
	return load_from(fopen(path, "rb"), pixels_max);
}

struct image *image_load_memory(const void *data, size_t size, long pixels_max) {
	return load_from(fmemopen((void *)data, size, "rb"), pixels_max);
}

bool image_text(const char *path, const char *key, char *out, size_t length) {
	FILE *file;
	png_structp png;
	png_infop info;
	if (!png_open(path, &file, &png, &info)) {
		return false;
	}
	bool found = false;
	if (setjmp(png_jmpbuf(png)) != 0) {
		png_destroy_read_struct(&png, &info, NULL);
		fclose(file);
		return found;
	}
	png_init_io(png, file);
	png_set_sig_bytes(png, 8);
	png_read_info(png, info);
	png_textp text;
	int count = 0;
	if (png_get_text(png, info, &text, &count) > 0) {
		for (int i = 0; i < count && !found; i++) {
			if (strcmp(text[i].key, key) == 0 && text[i].text != NULL) {
				snprintf(out, length, "%s", text[i].text);
				found = true;
			}
		}
	}
	png_destroy_read_struct(&png, &info, NULL);
	fclose(file);
	return found;
}

/* --- Writing ------------------------------------------------------------------- */

bool image_save(const char *path, const struct image *image, const char *const *keys,
		const char *const *values, size_t texts) {
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	FILE *file = fd >= 0 ? fdopen(fd, "wb") : NULL;
	if (file == NULL) {
		if (fd >= 0) {
			close(fd);
		}
		return false;
	}
	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	png_infop info = png != NULL ? png_create_info_struct(png) : NULL;
	png_text *text = calloc(texts + 1, sizeof(*text));
	unsigned char *row = malloc((size_t)image->width * 4);
	if (png == NULL || info == NULL || text == NULL || row == NULL) {
		png_destroy_write_struct(&png, &info);
		free(text);
		free(row);
		fclose(file);
		unlink(path);
		return false;
	}
	if (setjmp(png_jmpbuf(png)) != 0) {
		png_destroy_write_struct(&png, &info);
		free(text);
		free(row);
		fclose(file);
		unlink(path);
		return false;
	}
	png_init_io(png, file);
	png_set_IHDR(png, info, (png_uint_32)image->width, (png_uint_32)image->height, 8,
		PNG_COLOR_TYPE_RGB_ALPHA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
		PNG_FILTER_TYPE_DEFAULT);
	for (size_t i = 0; i < texts; i++) {
		text[i].compression = PNG_TEXT_COMPRESSION_NONE;
		text[i].key = (char *)keys[i];
		text[i].text = (char *)values[i];
		text[i].text_length = strlen(values[i]);
	}
	if (texts > 0) {
		png_set_text(png, info, text, (int)texts);
	}
	png_write_info(png, info);
	for (int y = 0; y < image->height; y++) {
		const uint32_t *in = &image->pixels[(size_t)y * (size_t)image->width];
		for (int x = 0; x < image->width; x++) {
			row[x * 4] = (unsigned char)(in[x] >> 16);
			row[x * 4 + 1] = (unsigned char)(in[x] >> 8);
			row[x * 4 + 2] = (unsigned char)in[x];
			row[x * 4 + 3] = (unsigned char)(in[x] >> 24);
		}
		png_write_row(png, row);
	}
	png_write_end(png, NULL);
	png_destroy_write_struct(&png, &info);
	free(text);
	free(row);
	bool ok = fclose(file) == 0;
	if (!ok) {
		unlink(path);
	}
	return ok;
}

/* --- Scaling ------------------------------------------------------------------- */

struct image *image_fit(const struct image *image, int box_width, int box_height) {
	if (image == NULL || box_width <= 0 || box_height <= 0) {
		return NULL;
	}
	/* The scale that makes the longer side fill the box. */
	long scaled_width = box_width, scaled_height = box_height;
	if ((long)image->width * box_height >= (long)image->height * box_width) {
		scaled_height = ((long)image->height * box_width + image->width / 2) / image->width;
	} else {
		scaled_width = ((long)image->width * box_height + image->height / 2) / image->height;
	}
	if (scaled_width < 1) {
		scaled_width = 1;
	}
	if (scaled_height < 1) {
		scaled_height = 1;
	}
	struct image *out = image_new((int)scaled_width, (int)scaled_height);
	if (out == NULL) {
		return NULL;
	}
	/* Each new pixel is the average of the old ones it covers (premultiplied,
	 * so that a clear edge does not tint what it borders); one that covers
	 * less than a pixel takes the nearest's, blended with its neighbours. */
	for (int y = 0; y < out->height; y++) {
		long y0 = (long)y * image->height / out->height;
		long y1 = ((long)(y + 1) * image->height + out->height - 1) / out->height;
		if (y1 <= y0) {
			y1 = y0 + 1;
		}
		for (int x = 0; x < out->width; x++) {
			long x0 = (long)x * image->width / out->width;
			long x1 = ((long)(x + 1) * image->width + out->width - 1) / out->width;
			if (x1 <= x0) {
				x1 = x0 + 1;
			}
			unsigned long long a = 0, r = 0, g = 0, b = 0, count = 0;
			for (long sy = y0; sy < y1 && sy < image->height; sy++) {
				for (long sx = x0; sx < x1 && sx < image->width; sx++) {
					uint32_t p = image->pixels[(size_t)sy * (size_t)image->width + (size_t)sx];
					unsigned alpha = p >> 24;
					a += alpha;
					r += (p >> 16 & 0xff) * alpha;
					g += (p >> 8 & 0xff) * alpha;
					b += (p & 0xff) * alpha;
					count++;
				}
			}
			if (count == 0 || a == 0) {
				out->pixels[(size_t)y * (size_t)out->width + (size_t)x] = 0;
				continue;
			}
			out->pixels[(size_t)y * (size_t)out->width + (size_t)x] = (uint32_t)(a / count) << 24 |
				(uint32_t)(r / a) << 16 | (uint32_t)(g / a) << 8 | (uint32_t)(b / a);
		}
	}
	return out;
}

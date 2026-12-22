#include <png.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "encode.h"

struct sink {
	unsigned char *data;
	size_t size, room;
};

static void sink_write(png_structp png, png_bytep data, size_t length) {
	struct sink *sink = png_get_io_ptr(png);
	if (sink->room - sink->size < length) {
		size_t room = sink->room * 2 > sink->size + length ? sink->room * 2 : sink->size + length;
		unsigned char *grown = realloc(sink->data, room);
		if (grown == NULL) {
			png_error(png, "out of memory");
		}
		sink->data = grown;
		sink->room = room;
	}
	memcpy(sink->data + sink->size, data, length);
	sink->size += length;
}

static void sink_flush(png_structp png) {
}

/* Everything between setjmp() and a longjmp() out of libpng: what it changes
 * is in `sink` and `line`, the caller's. `line` has room for a row as it is
 * given and, over it, as it is written. */
static bool encode(png_structp png, png_infop info, struct sink *sink, uint32_t *line,
		void (*row)(uint32_t *out, int y, void *data), void *data,
		int width, int height, int level) {
	if (setjmp(png_jmpbuf(png)) != 0) {
		return false;
	}
	png_set_write_fn(png, sink, sink_write, sink_flush);
	png_set_compression_level(png, level);
	/* The one filter that does for both text and pictures, instead of trying
	 * all five on every row. */
	png_set_filter(png, PNG_FILTER_TYPE_BASE, PNG_FILTER_UP);
	png_set_IHDR(png, info, (png_uint_32)width, (png_uint_32)height, 8, PNG_COLOR_TYPE_RGB,
		PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	png_write_info(png, info);
	for (int y = 0; y < height; y++) {
		row(line, y, data);
		unsigned char *out = (unsigned char *)line;
		for (int x = 0; x < width; x++) {
			uint32_t pixel = line[x];
			out[x * 3] = (unsigned char)(pixel >> 16);
			out[x * 3 + 1] = (unsigned char)(pixel >> 8);
			out[x * 3 + 2] = (unsigned char)pixel;
		}
		png_write_row(png, out);
	}
	png_write_end(png, NULL);
	return true;
}

unsigned char *png_encode(void (*row)(uint32_t *out, int y, void *data), void *data,
		int width, int height, int level, size_t *size) {
	struct sink sink = {0};
	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	png_infop info = png != NULL ? png_create_info_struct(png) : NULL;
	uint32_t *line = malloc((size_t)width * sizeof(*line));
	bool ok = info != NULL && line != NULL &&
		encode(png, info, &sink, line, row, data, width, height, level);
	png_destroy_write_struct(&png, &info);
	free(line);
	if (!ok) {
		free(sink.data);
		return NULL;
	}
	*size = sink.size;
	return sink.data;
}

/*
 * Pictures from files, whatever they are in: PNG, JPEG, WebP, GIF, HEIC and
 * AVIF, JPEG XL, camera RAW, SVG, and through ffmpeg most of the rest. The
 * result is always the same: frames of 0xAARRGGBB pixels, upright, with
 * what the file says of itself. A format whose library is not built in
 * is reported as not supported. Run in a child of the viewer, never in
 * the viewer itself: a bad file may crash a decoder.
 */
#ifndef TW_VIEW_DECODE_H
#define TW_VIEW_DECODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "exif.h"

enum {
	decode_frames_max = 512,
	decode_bytes_max = 1 << 30, /* a picture's frames and all */
};

struct decoded {
	int width, height;
	int frames;
	uint32_t *pixels;           /* frames * width * height, one frame after another */
	int delays_ms[decode_frames_max];
	bool alpha;                 /* some pixel is not opaque */
	char format[24];            /* "JPEG", "HEIC"... */
	struct exif exif;
	char depth[16];             /* "8 bits", when the file says */
};

bool decode_file(const char *path, struct decoded *out, char *error, size_t error_length);
void decoded_free(struct decoded *decoded);
/* Whether the name is one of a picture this can read (by its extension). */
bool decode_supported(const char *path);

/* The pieces, for the tests. */
void decode_orient(struct decoded *decoded, int exif_orientation);

#endif

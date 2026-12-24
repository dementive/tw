/* A picture as a PNG, a JPEG or a PDF in memory (libpng, libjpeg). */
#ifndef TW_SHOT_ENCODE_H
#define TW_SHOT_ENCODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* `row` is asked for each row in turn, as 0xXXRRGGBB, so that no copy of the
 * whole picture is made. `level` is how hard it is compressed, 1 to 9. The
 * bytes, to be freed, or NULL without the memory. */
unsigned char *png_encode(void (*row)(uint32_t *out, int y, void *data), void *data,
	int width, int height, int level, size_t *size);
/* The same as a JPEG of `quality`, 1 to 100; NULL also where tw was built without
 * libjpeg (jpeg_can()), or the picture is larger than a JPEG can be. */
unsigned char *jpeg_encode(void (*row)(uint32_t *out, int y, void *data), void *data,
	int width, int height, int quality, size_t *size);
bool jpeg_can(void);
/* The same as a PDF of one page of the picture's own shape, a pixel being 1/96
 * inch, or less where the page would be larger than a PDF's may. Nothing is
 * lost: the page holds what png_encode() makes of it. */
unsigned char *pdf_encode(void (*row)(uint32_t *out, int y, void *data), void *data,
	int width, int height, int level, size_t *size);

#endif

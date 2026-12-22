/* A picture as a PNG in memory (libpng). */
#ifndef TW_SHOT_ENCODE_H
#define TW_SHOT_ENCODE_H

#include <stddef.h>
#include <stdint.h>

/* `row` is asked for each row in turn, as 0xXXRRGGBB, so that no copy of the
 * whole picture is made. `level` is how hard it is compressed, 1 to 9. The
 * bytes, to be freed, or NULL without the memory. */
unsigned char *png_encode(void (*row)(uint32_t *out, int y, void *data), void *data,
	int width, int height, int level, size_t *size);

#endif

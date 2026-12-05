/*
 * What the decoders share, in tw-view and in the modules of the formats whose
 * libraries it does not link (module.h). A module finds these in the program
 * that loads it.
 */
#ifndef TW_VIEW_DECODE_PARTS_H
#define TW_VIEW_DECODE_PARTS_H

#include "decode.h"

enum {
	pixels_max = 400 * 1000 * 1000,       /* a picture bigger than this is refused */
	bytes_max = 1 << 30,                  /* frames and all */
	file_max = 512 << 20,
};

/* What a picture format's module offers, under this name. */
#define DECODE_MODULE "tw_decode_module"
struct decode_module {
	bool (*decode)(const char *path, struct decoded *out, char *error, size_t error_length);
};
extern const struct decode_module tw_decode_module;

void decode_fail(char *error, size_t length, const char *format, ...) __attribute__((format(printf, 3, 4)));
/* Room for the frames of a picture, which the caller fills. */
bool decode_allocate(struct decoded *d, int width, int height, int frames, char *error, size_t error_length);
/* A whole file, in new memory. */
unsigned char *decode_read_file(const char *path, size_t *size, char *error, size_t error_length);
#ifdef HAVE_JPEG
/* A JPEG in memory, as it is stored; its Exif too if asked. */
bool decode_jpeg_memory(const unsigned char *data, size_t size, struct decoded *d, bool want_exif,
	char *error, size_t error_length);
#endif

#endif

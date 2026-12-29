/*
 * Pictures for the model: which shape, and a PNG of a part of a window. A model
 * misplaces what it sees when a second picture has another shape than the first,
 * so every picture of a thing, whole or a part, has the one that belongs to the
 * thing's size.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../shot/encode.h"
#include "agent.h"
#include "config.h"

void picture_shape(double width, double height, int *to_width, int *to_height) {
	double most = (double)picture_most / (picture_unit * picture_unit);
	width = width < 1 ? 1 : width;
	height = height < 1 ? 1 : height;
	double fit = sqrt(picture_most / (width * height));
	double scale = (fit < 1 ? fit : 1) / picture_unit;
	int across = (int)lround(width * scale), down = (int)lround(height * scale);
	across = across < 1 ? 1 : across > most ? (int)most : across;
	down = down < 1 ? 1 : down > most ? (int)most : down;
	/* Rounding up both can be one row too many: the side that loses least by it. */
	while (across * down > most) {
		if (across > down) {
			across--;
		} else {
			down--;
		}
	}
	*to_width = across * picture_unit;
	*to_height = down * picture_unit;
}

static void grow(double whole, double to, double *at, double *length) {
	*at -= (to - *length) / 2;
	*length = to;
	*at = *at < 0 ? 0 : *at + to > whole ? whole - to : *at;
}

void picture_part(double whole_width, double whole_height, double *x, double *y, double *width, double *height) {
	double shape = whole_width / whole_height;
	/* Not less than a twentieth of it: nothing is sharper for being larger than that. */
	*width = fmin(fmax(*width, whole_width / 20), whole_width);
	*height = fmin(fmax(*height, whole_height / 20), whole_height);
	if (*width / *height < shape) {
		grow(whole_width, fmin(*height * shape, whole_width), x, width);
	} else {
		grow(whole_height, fmin(*width / shape, whole_height), y, height);
	}
	grow(whole_width, *width, x, width);
	grow(whole_height, *height, y, height);
}

/* Bytes as a file in memory that nobody can change any more. */
static int memory_file(const void *bytes, size_t size) {
	int file = memfd_create("picture", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	const char *from = bytes;
	while (file >= 0 && size > 0) {
		ssize_t done = write(file, from, size);
		if (done <= 0) {
			close(file);
			return -1;
		}
		from += done;
		size -= (size_t)done;
	}
	if (file >= 0) {
		lseek(file, 0, SEEK_SET);
		fcntl(file, F_ADD_SEALS, F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE);
	}
	return file;
}

struct pixels {
	const uint32_t *data;
	int width;
};

static void row(uint32_t *out, int y, void *data) {
	const struct pixels *pixels = data;
	memcpy(out, pixels->data + (size_t)y * (size_t)pixels->width, (size_t)pixels->width * sizeof(*out));
}

int picture_take(uint32_t id, double x, double y, double width, double height, int to_width, int to_height, char *why) {
	size_t size = (size_t)to_width * (size_t)to_height * 4;
	int memory = memfd_create("capture", MFD_CLOEXEC), file = -1;
	if (memory < 0 || ftruncate(memory, (off_t)size) != 0) {
		snprintf(why, why_most, "there is no memory for a picture");
		close(memory);
		return -1;
	}
	enum status status = hand_capture(id, x, y, width, height, memory, to_width, to_height);
	if (status != DONE) {
		snprintf(why, why_most, "no picture: %s", status_words(status));
		close(memory);
		return -1;
	}
	void *map = mmap(NULL, size, PROT_READ, MAP_SHARED, memory, 0);
	if (map != MAP_FAILED) {
		size_t length;
		struct pixels pixels = {map, to_width};
		/* As little compressed as it can be: it goes next door and is taken apart at once. */
		unsigned char *png = png_encode(row, &pixels, to_width, to_height, 1, &length);
		file = png != NULL ? memory_file(png, length) : -1;
		if (png != NULL) {
			explicit_bzero(png, length);
		}
		free(png);
		munmap(map, size);
	}
	close(memory);
	if (file < 0) {
		snprintf(why, why_most, "there is no memory for a picture");
	}
	return file;
}

int picture_decode(const char *base64) {
	size_t length = strlen(base64), n = 0;
	unsigned char *bytes = malloc(length / 4 * 3 + 4);
	unsigned held = 0;
	int have = 0;
	for (size_t i = 0; bytes != NULL && i < length && base64[i] != '='; i++) {
		char c = base64[i];
		int digit = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 :
			c == '+' ? 62 : c == '/' ? 63 : -1;
		if (digit < 0) {
			break;
		}
		held = (held << 6 | (unsigned)digit) & 0xffffff;
		have += 6;
		if (have >= 8) {
			have -= 8;
			bytes[n++] = (unsigned char)(held >> have);
		}
	}
	int file = n > 8 && memcmp(bytes, "\x89PNG", 4) == 0 ? memory_file(bytes, n) : -1;
	if (bytes != NULL) {
		explicit_bzero(bytes, n);
	}
	free(bytes);
	return file;
}

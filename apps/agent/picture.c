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

struct pixels {
	const uint32_t *data;
	int width;
};

static void row(uint32_t *out, int y, void *data) {
	const struct pixels *pixels = data;
	memcpy(out, pixels->data + (size_t)y * (size_t)pixels->width, (size_t)pixels->width * sizeof(*out));
}

void add_base64(struct text *out, const unsigned char *bytes, size_t length) {
	static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	/* Leave room for the closing fields and newline without doubling the image. */
	if (!text_reserve(out, 4 * ((length + 2) / 3) + 128)) {
		return;
	}
	char *piece = out->data + out->length;
	size_t n = 0;
	for (size_t i = 0; i < length; i += 3) {
		unsigned three = (unsigned)bytes[i] << 16 | (i + 1 < length ? (unsigned)bytes[i + 1] << 8 : 0) |
			(i + 2 < length ? bytes[i + 2] : 0);
		piece[n++] = letters[three >> 18];
		piece[n++] = letters[three >> 12 & 63];
		piece[n++] = i + 1 < length ? letters[three >> 6 & 63] : '=';
		piece[n++] = i + 2 < length ? letters[three & 63] : '=';
	}
	out->length += n;
	out->data[out->length] = '\0';
}

static uint32_t *capture(uint32_t id, double x, double y, double width, double height, int to_width, int to_height, char *why) {
	size_t size = (size_t)to_width * (size_t)to_height * 4;
	/* A large capture can cost tw another six MiB. For small ones the
	 * software renderer is quicker writing through its ordinary buffer. */
	bool direct = size >= 2 * 1024 * 1024;
	int memory = memfd_create("capture", MFD_CLOEXEC | (direct ? MFD_ALLOW_SEALING : 0));
	if (memory < 0 || ftruncate(memory, (off_t)size) != 0) {
		snprintf(why, why_most, "there is no memory for a picture");
		close(memory);
		return NULL;
	}
	if (direct) {
		/* Without the seal tw safely falls back to pwrite. */
		fcntl(memory, F_ADD_SEALS, F_SEAL_SHRINK);
	}
	enum status status = hand_capture(id, x, y, width, height, memory, to_width, to_height);
	if (status != DONE) {
		snprintf(why, why_most, "no picture: %s", status_words(status));
		close(memory);
		return NULL;
	}
	void *map = mmap(NULL, size, PROT_READ, MAP_SHARED, memory, 0);
	close(memory);
	if (map == MAP_FAILED) {
		snprintf(why, why_most, "there is no memory for a picture");
		return NULL;
	}
	return map;
}

uint64_t picture_fingerprint(uint32_t id, double x, double y, int width, int height) {
	char why[why_most];
	uint32_t *map = capture(id, x, y, width, height, width, height, why);
	if (map == NULL) {
		return 0;
	}
	/* Compare what a PNG would show. The high byte of XRGB is unspecified. */
	uint64_t hash = 14695981039346656037ull ^ ((uint64_t)width << 32) ^ (unsigned)height;
	size_t count = (size_t)width * (size_t)height;
	for (size_t i = 0; i < count; i++) {
		hash = (hash ^ (map[i] & 0xffffff)) * 1099511628211ull;
	}
	munmap(map, count * sizeof(*map));
	return hash ? hash : 1;
}

bool picture_take(uint32_t id, double x, double y, double width, double height, int to_width, int to_height, struct text *out,
		char *why) {
	uint32_t *map = capture(id, x, y, width, height, to_width, to_height, why);
	if (map == NULL) {
		return false;
	}
	size_t length;
	struct pixels pixels = {map, to_width};
	/* As little compressed as it can be: it goes next door and is taken apart at once. */
	unsigned char *png = png_encode(row, &pixels, to_width, to_height, 1, &length);
	munmap(map, (size_t)to_width * (size_t)to_height * sizeof(*map));
	if (png != NULL) {
		add_base64(out, png, length);
		explicit_bzero(png, length);
		free(png);
		if (!out->failed) {
			return true;
		}
	}
	snprintf(why, why_most, "there is no memory for a picture");
	return false;
}

bool picture_good(const char *base64) {
	size_t length = strspn(base64, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/");
	return strncmp(base64, "iVBORw0KGgo", 11) == 0 && base64[length + strspn(base64 + length, "=")] == '\0';
}

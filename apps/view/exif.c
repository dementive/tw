#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "exif.h"

struct reader {
	const unsigned char *data;
	size_t size;
	bool big;
};

static bool in_range(const struct reader *r, size_t offset, size_t length) {
	return offset <= r->size && length <= r->size - offset;
}

static uint32_t u16(const struct reader *r, size_t at) {
	if (!in_range(r, at, 2)) {
		return 0;
	}
	return r->big ? (uint32_t)r->data[at] << 8 | r->data[at + 1] : (uint32_t)r->data[at + 1] << 8 | r->data[at];
}

static uint32_t u32(const struct reader *r, size_t at) {
	if (!in_range(r, at, 4)) {
		return 0;
	}
	return r->big ? (uint32_t)r->data[at] << 24 | (uint32_t)r->data[at + 1] << 16 | (uint32_t)r->data[at + 2] << 8 | r->data[at + 3] :
		(uint32_t)r->data[at + 3] << 24 | (uint32_t)r->data[at + 2] << 16 | (uint32_t)r->data[at + 1] << 8 | r->data[at];
}

enum {
	TYPE_ASCII = 2,
	TYPE_SHORT = 3,
	TYPE_LONG = 4,
	TYPE_RATIONAL = 5,
};

/* Where the value of an entry is: in its four bytes if it fits, else at the
 * offset they hold. Returns an offset into the data, or 0. */
static size_t value_at(const struct reader *r, size_t entry, uint32_t type, uint32_t count) {
	size_t unit = type == TYPE_SHORT ? 2 : type == TYPE_LONG ? 4 : type == TYPE_RATIONAL ? 8 : 1;
	if (count > (1u << 20) || unit * count == 0) {
		return 0;
	}
	size_t total = unit * count;
	size_t at = total <= 4 ? entry + 8 : u32(r, entry + 8);
	return in_range(r, at, total) ? at : 0;
}

static double rational(const struct reader *r, size_t at) {
	uint32_t numerator = u32(r, at), denominator = u32(r, at + 4);
	return denominator != 0 ? (double)numerator / (double)denominator : 0;
}

static void ascii(const struct reader *r, size_t entry, uint32_t count, char *out, size_t length) {
	size_t at = value_at(r, entry, TYPE_ASCII, count);
	if (at == 0) {
		return;
	}
	size_t n = count < length - 1 ? count : length - 1;
	memcpy(out, r->data + at, n);
	out[n] = '\0';
	/* Trailing blanks and a NUL are padding. */
	for (size_t i = strlen(out); i > 0 && (out[i - 1] == ' ' || out[i - 1] == '\0'); i--) {
		out[i - 1] = '\0';
	}
}

static void ifd(const struct reader *r, size_t offset, struct exif *out, int depth) {
	if (!in_range(r, offset, 2) || depth > 2) {
		return;
	}
	uint32_t entries = u16(r, offset);
	if (entries > 512 || !in_range(r, offset + 2, (size_t)entries * 12)) {
		return;
	}
	for (uint32_t i = 0; i < entries; i++) {
		size_t entry = offset + 2 + (size_t)i * 12;
		uint32_t tag = u16(r, entry), type = u16(r, entry + 2), count = u32(r, entry + 4);
		size_t at;
		switch (tag) {
		case 0x010f:
			ascii(r, entry, count, out->make, sizeof(out->make));
			out->any = true;
			break;
		case 0x0110:
			ascii(r, entry, count, out->model, sizeof(out->model));
			out->any = true;
			break;
		case 0x0112:
			if (type == TYPE_SHORT) {
				uint32_t value = u16(r, entry + 8);
				out->orientation = value >= 1 && value <= 8 ? (int)value : 0;
				out->any = true;
			}
			break;
		case 0x8769: /* Exif IFD */
			if (type == TYPE_LONG) {
				ifd(r, u32(r, entry + 8), out, depth + 1);
			}
			break;
		case 0x9003: /* DateTimeOriginal wins over DateTime */
			ascii(r, entry, count, out->taken, sizeof(out->taken));
			out->any = true;
			break;
		case 0x0132:
			if (out->taken[0] == '\0') {
				ascii(r, entry, count, out->taken, sizeof(out->taken));
				out->any = true;
			}
			break;
		case 0x829a:
			at = type == TYPE_RATIONAL ? value_at(r, entry, type, count) : 0;
			out->exposure = at != 0 ? rational(r, at) : 0;
			break;
		case 0x829d:
			at = type == TYPE_RATIONAL ? value_at(r, entry, type, count) : 0;
			out->aperture = at != 0 ? rational(r, at) : 0;
			break;
		case 0x8827:
			out->iso = type == TYPE_SHORT ? (int)u16(r, entry + 8) : 0;
			break;
		case 0x920a:
			at = type == TYPE_RATIONAL ? value_at(r, entry, type, count) : 0;
			out->focal = at != 0 ? rational(r, at) : 0;
			break;
		case 0xa434:
			ascii(r, entry, count, out->lens, sizeof(out->lens));
			break;
		default:
			break;
		}
	}
}

bool exif_parse(const unsigned char *tiff, size_t size, struct exif *out) {
	memset(out, 0, sizeof(*out));
	if (size < 8 || !((tiff[0] == 'I' && tiff[1] == 'I') || (tiff[0] == 'M' && tiff[1] == 'M'))) {
		return false;
	}
	struct reader r = {tiff, size, tiff[0] == 'M'};
	if (u16(&r, 2) != 42) {
		return false;
	}
	ifd(&r, u32(&r, 4), out, 0);
	return out->any;
}

bool exif_parse_block(const unsigned char *block, size_t size, struct exif *out) {
	memset(out, 0, sizeof(*out));
	if (size >= 6 && memcmp(block, "Exif\0\0", 6) == 0) {
		return exif_parse(block + 6, size - 6, out);
	}
	if (size >= 4) {
		/* HEIF: the offset of the TIFF header from after these four bytes. */
		uint32_t skip = (uint32_t)block[0] << 24 | (uint32_t)block[1] << 16 | (uint32_t)block[2] << 8 | block[3];
		if (skip < size - 4 && size - 4 - skip >= 8) {
			return exif_parse(block + 4 + skip, size - 4 - skip, out);
		}
	}
	return exif_parse(block, size, out);
}

void exif_describe(const struct exif *exif, char *out, size_t length) {
	size_t used = 0;
	out[0] = '\0';
/* Appends while there is room: a crafted file's numbers can be any length. */
#define APPEND(to, size, at, ...) \
	do { \
		if (at < size) { \
			at += (size_t)snprintf(to + at, size - at, __VA_ARGS__); \
		} \
	} while (0)
#define ADD(...) APPEND(out, length, used, __VA_ARGS__)
	if (exif->make[0] != '\0' || exif->model[0] != '\0') {
		/* The model often begins with the make. */
		bool repeats = exif->make[0] != '\0' && strncmp(exif->model, exif->make, strlen(exif->make)) == 0;
		ADD("Camera\t%s%s%s\n", repeats ? "" : exif->make, repeats || exif->make[0] == '\0' ? "" : " ", exif->model);
	}
	if (exif->lens[0] != '\0') {
		ADD("Lens\t%s\n", exif->lens);
	}
	if (exif->taken[0] != '\0') {
		ADD("Taken\t%s\n", exif->taken);
	}
	char shot[128] = "";
	size_t n = 0;
	if (exif->focal > 0) {
		APPEND(shot, sizeof(shot), n, "%.0f mm  ", exif->focal);
	}
	if (exif->aperture > 0) {
		APPEND(shot, sizeof(shot), n, "f/%.1f  ", exif->aperture);
	}
	if (exif->exposure > 0) {
		if (exif->exposure < 1) {
			APPEND(shot, sizeof(shot), n, "1/%.0f s  ", 1 / exif->exposure);
		} else {
			APPEND(shot, sizeof(shot), n, "%.1f s  ", exif->exposure);
		}
	}
	if (exif->iso > 0) {
		APPEND(shot, sizeof(shot), n, "ISO %d", exif->iso);
	}
	if (n > 0) {
		ADD("Exposure\t%s\n", shot);
	}
#undef ADD
#undef APPEND
}

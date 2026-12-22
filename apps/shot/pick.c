#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>

#include "pick.h"

static int within(int value, int most) {
	return value < 0 ? 0 : value > most ? most : value;
}

struct pick_box pick_clip(struct pick_box box, int width, int height) {
	int64_t right = (int64_t)box.x + box.width, bottom = (int64_t)box.y + box.height;
	int x0 = within(box.x, width), y0 = within(box.y, height);
	int x1 = right > width ? width : within((int)right, width);
	int y1 = bottom > height ? height : within((int)bottom, height);
	if (x1 <= x0 || y1 <= y0) {
		return (struct pick_box){0};
	}
	return (struct pick_box){x0, y0, x1 - x0, y1 - y0};
}

struct pick_box pick_between(int x0, int y0, int x1, int y1, int width, int height) {
	x0 = within(x0, width);
	x1 = within(x1, width);
	y0 = within(y0, height);
	y1 = within(y1, height);
	return (struct pick_box){x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, abs(x1 - x0), abs(y1 - y0)};
}

const struct pick_window *pick_at(const struct pick_window *windows, size_t count,
		int x, int y) {
	const struct pick_window *found = NULL;
	for (size_t i = 0; i < count; i++) {
		const struct pick_box *box = &windows[i].box;
		if (x < box->x || y < box->y || x - box->x >= box->width || y - box->y >= box->height) {
			continue;
		}
		if (found == NULL || (windows[i].floating && !found->floating)) {
			found = &windows[i];
		}
	}
	return found;
}

int pick_scale(int at, int from, int to) {
	return from > 0 ? (int)(((int64_t)at * to * 2 + from) / ((int64_t)from * 2)) : 0;
}

size_t pick_format_bytes(enum pick_format format) {
	return format == PICK_RGB888 || format == PICK_BGR888 ? 3 : 4;
}

void pick_row(uint32_t *out, const void *in, enum pick_format format, int count) {
	const unsigned char *bytes = in;
	size_t each = pick_format_bytes(format);
	for (int i = 0; i < count; i++, bytes += each) {
		uint32_t red = 0, green = 0, blue = 0, word = 0;
		if (each == 4) {
			memcpy(&word, bytes, sizeof(word));
		}
		switch (format) {
		case PICK_XRGB8888:
			out[i] = word | 0xff000000;
			continue;
		case PICK_XBGR8888:
			red = word & 0xff;
			green = word >> 8 & 0xff;
			blue = word >> 16 & 0xff;
			break;
		case PICK_XRGB2101010:
			red = word >> 22 & 0xff;
			green = word >> 12 & 0xff;
			blue = word >> 2 & 0xff;
			break;
		case PICK_XBGR2101010:
			red = word >> 2 & 0xff;
			green = word >> 12 & 0xff;
			blue = word >> 22 & 0xff;
			break;
		case PICK_RGB888:
			blue = bytes[0];
			green = bytes[1];
			red = bytes[2];
			break;
		case PICK_BGR888:
			red = bytes[0];
			green = bytes[1];
			blue = bytes[2];
			break;
		}
		out[i] = 0xff000000 | red << 16 | green << 8 | blue;
	}
}

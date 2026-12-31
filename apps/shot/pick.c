#define _GNU_SOURCE
#include <math.h>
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

/* Which of two edges is at `at`, the nearer one where both are in reach. */
static int edge_at(int at, int first, int last, int reach, int first_bit, int last_bit) {
	int before = abs(at - first), after = abs(at - last);
	if (before > reach && after > reach) {
		return 0;
	}
	return before < after ? first_bit : last_bit;
}

int pick_grip(struct pick_box box, int x, int y, int reach) {
	int right = box.x + box.width, bottom = box.y + box.height;
	if (box.width <= 0 || x < box.x - reach || x > right + reach || y < box.y - reach ||
			y > bottom + reach) {
		return 0;
	}
	/* In a box too small to leave a middle, the middle third still is one. */
	bool inside = x >= box.x && x < right && y >= box.y && y < bottom;
	int reach_x = inside && box.width < reach * 3 ? box.width / 3 : reach;
	int reach_y = inside && box.height < reach * 3 ? box.height / 3 : reach;
	int grip = edge_at(x, box.x, right, reach_x, PICK_LEFT, PICK_RIGHT) |
		edge_at(y, box.y, bottom, reach_y, PICK_TOP, PICK_BOTTOM);
	return grip != 0 ? grip : PICK_MOVE;
}

struct pick_box pick_pull(struct pick_box box, int grip, int dx, int dy, int width, int height) {
	int left = box.x, right = box.x + box.width, top = box.y, bottom = box.y + box.height;
	if ((grip & PICK_MOVE) != 0) {
		return (struct pick_box){within(left + dx, width - box.width),
			within(top + dy, height - box.height), box.width, box.height};
	}
	if ((grip & PICK_LEFT) != 0) {
		left = within(left + dx, right - 1);
	}
	if ((grip & PICK_RIGHT) != 0) {
		right = within(right + dx, width);
		right = right <= left ? left + 1 : right;
	}
	if ((grip & PICK_TOP) != 0) {
		top = within(top + dy, bottom - 1);
	}
	if ((grip & PICK_BOTTOM) != 0) {
		bottom = within(bottom + dy, height);
		bottom = bottom <= top ? top + 1 : bottom;
	}
	return (struct pick_box){left, top, right - left, bottom - top};
}

int pick_scale(int at, int from, int to) {
	return from > 0 ? (int)(((int64_t)at * to * 2 + from) / ((int64_t)from * 2)) : 0;
}

size_t pick_format_bytes(enum pick_format format) {
	return format == PICK_RGB888 || format == PICK_BGR888 ? 3 : 4;
}

enum pick_format pick_format_pq(enum pick_format format) {
	return format == PICK_XRGB2101010 ? PICK_XRGB2101010_PQ :
		format == PICK_XBGR2101010 ? PICK_XBGR2101010_PQ : format;
}

/* --- HDR --------------------------------------------------------------------- */

enum { shades = 4096 };
static int white_at = 203;  /* cd/m2 */
static int tables_for;      /* the white the tables are of; 0: there are none yet */
static float light[1024];   /* of a PQ value, in parts of the white */
/* The value 0 to 255 of the light whose square root is i / (shades - 1): dark
 * shades, which the eye tells apart best, are as fine as bright ones. */
static uint8_t shade[shades];

void pick_white(int white) {
	white_at = white > 0 ? white : 203;
}

static void tables_make(void) {
	/* SMPTE ST 2084 */
	const double m1 = 2610 / 16384.0, m2 = 2523 / 4096.0 * 128;
	const double c1 = 3424 / 4096.0, c2 = 2413 / 4096.0 * 32, c3 = 2392 / 4096.0 * 32;
	for (int i = 0; i < 1024; i++) {
		double power = pow(i / 1023.0, 1 / m2);
		double left = power > c1 ? power - c1 : 0;
		light[i] = (float)(10000 * pow(left / (c2 - c3 * power), 1 / m1) / white_at);
	}
	for (int i = 0; i < shades; i++) {
		/* 2.2, which is how tw takes ordinary colours to light. */
		shade[i] = (uint8_t)(255 * pow((double)i / (shades - 1), 2 / 2.2) + 0.5);
	}
	tables_for = white_at;
}

static uint32_t shade_of(float amount) {
	return shade[amount <= 0 ? 0 : amount >= 1 ? shades - 1 :
		(int)(sqrtf(amount) * (shades - 1) + 0.5f)];
}

/* Three ten-bit values of BT.2020 to sRGB. */
static uint32_t from_pq(uint32_t red, uint32_t green, uint32_t blue) {
	float r = light[red], g = light[green], b = light[blue];
	return 0xff000000 |
		shade_of(1.660491f * r - 0.587641f * g - 0.072850f * b) << 16 |
		shade_of(-0.124550f * r + 1.132900f * g - 0.008349f * b) << 8 |
		shade_of(-0.018151f * r - 0.100579f * g + 1.118730f * b);
}

void pick_row(uint32_t *out, const void *in, enum pick_format format, int count) {
	bool pq = format == PICK_XRGB2101010_PQ || format == PICK_XBGR2101010_PQ;
	if (pq && tables_for != white_at) {
		tables_make();
	}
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
		case PICK_XRGB2101010_PQ:
			out[i] = from_pq(word >> 20 & 0x3ff, word >> 10 & 0x3ff, word & 0x3ff);
			continue;
		case PICK_XBGR2101010_PQ:
			out[i] = from_pq(word & 0x3ff, word >> 10 & 0x3ff, word >> 20 & 0x3ff);
			continue;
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

enum seat_cursor pick_cursor(int of) {
	switch (of) {
	case PICK_LEFT:
	case PICK_RIGHT:
		return SEAT_CURSOR_RESIZE_COLUMN;
	case PICK_TOP:
	case PICK_BOTTOM:
		return SEAT_CURSOR_RESIZE_ROW;
	case PICK_LEFT | PICK_TOP:
	case PICK_RIGHT | PICK_BOTTOM:
		return SEAT_CURSOR_RESIZE_FALLING;
	case PICK_RIGHT | PICK_TOP:
	case PICK_LEFT | PICK_BOTTOM:
		return SEAT_CURSOR_RESIZE_RISING;
	case PICK_MOVE:
		return SEAT_CURSOR_MOVE;
	}
	return SEAT_CURSOR_CROSSHAIR;
}

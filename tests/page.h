/*
 * A made-up page that is scrolled through: for the unit tests of the stitching
 * (shot_test.c), and for the window that shows it (client.c, TW_TEST_PAGE).
 */
#ifndef TW_TEST_PAGE_H
#define TW_TEST_PAGE_H

#include <stdint.h>

#define WHITE 0xffffffffu
#define PAGE_HEADER 0xff303060u

static inline uint32_t mixed(uint32_t a, uint32_t b) {
	uint32_t hash = a * 0x9e3779b1u ^ b * 0x85ebca77u;
	hash = (hash ^ hash >> 15) * 0x2c1b3c6du;
	return hash ^ hash >> 13;
}

/* Lines of made-up text, 16 rows each with 6 blank, some shorter than others
 * and some left out. */
static inline uint32_t page_at(int x, int y) {
	int line = y / 22, row = y % 22;
	int length = 200 + (int)(mixed((uint32_t)line, 1) % 380);
	if (row >= 16 || x < 20 || x > length || mixed((uint32_t)line, 2) % 9 == 0) {
		return WHITE;
	}
	return mixed((uint32_t)(x / 2), (uint32_t)(y / 2)) % 3 == 0 ? 0xff202020 : WHITE;
}

#endif

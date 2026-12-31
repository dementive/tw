#ifndef TW_UTF8_H
#define TW_UTF8_H

#include <stdbool.h>
#include <string.h>

static inline size_t utf8_encode(unsigned long code, char *out) {
	if (code < 0x80) {
		out[0] = (char)code;
		return 1;
	}
	if (code < 0x800) {
		out[0] = (char)(0xc0 | code >> 6);
		out[1] = (char)(0x80 | (code & 63));
		return 2;
	}
	if (code < 0x10000) {
		out[0] = (char)(0xe0 | code >> 12);
		out[1] = (char)(0x80 | (code >> 6 & 63));
		out[2] = (char)(0x80 | (code & 63));
		return 3;
	}
	out[0] = (char)(0xf0 | code >> 18);
	out[1] = (char)(0x80 | (code >> 12 & 63));
	out[2] = (char)(0x80 | (code >> 6 & 63));
	out[3] = (char)(0x80 | (code & 63));
	return 4;
}

/* A sample checks only sequence shape and may end inside a character.
 * An editable buffer needs complete scalar values and no NUL. */
static inline bool utf8_valid(const unsigned char *text, size_t length, bool sample) {
	for (size_t i = 0; i < length;) {
		unsigned char c = text[i];
		size_t more = c < 0x80 ? 0 : c < 0xc2 ? 99 : c < 0xe0 ? 1 :
			c < 0xf0 ? 2 : c < (sample ? 0xf8 : 0xf5) ? 3 : 99;
		if ((!sample && c == 0) || more == 99) {
			return false;
		}
		if (i + more >= length) {
			return sample;
		}
		for (size_t k = 1; k <= more; k++) {
			if ((text[i + k] & 0xc0) != 0x80) {
				return false;
			}
		}
		if (!sample && more == 2 && ((c == 0xe0 && text[i + 1] < 0xa0) || (c == 0xed && text[i + 1] >= 0xa0))) {
			return false; /* overlong, surrogate */
		}
		if (!sample && more == 3 && ((c == 0xf0 && text[i + 1] < 0x90) || (c == 0xf4 && text[i + 1] >= 0x90))) {
			return false;
		}
		i += more + 1;
	}
	return true;
}

/* A byte limit may fall partway through a character. */
static inline size_t utf8_fit(const char *text, size_t length, size_t most) {
	if (length > most) {
		length = most;
		while (length > 0 && ((unsigned char)text[length] & 0xc0) == 0x80) {
			length--;
		}
	}
	return length;
}

/* Copy into a nonempty buffer, stopping at a character boundary. */
static inline size_t utf8_copy(char *to, size_t size, const char *from) {
	size_t length = utf8_fit(from, strnlen(from, size), size - 1);
	memcpy(to, from, length);
	to[length] = '\0';
	return length;
}

static inline size_t utf8_previous(const char *text, size_t end) {
	while (end > 0 && (text[end - 1] & 0xc0) == 0x80) {
		end--;
	}
	return end > 0 ? end - 1 : 0;
}

#endif

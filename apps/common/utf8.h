#ifndef TW_UTF8_H
#define TW_UTF8_H

#include <string.h>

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

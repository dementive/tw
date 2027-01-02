#ifndef TW_TERM_PASTE_H
#define TW_TERM_PASTE_H

#include "utf8.h"

/* Only a user paste can write the clipboard to the pty. Keep escape and
 * other control keys out, including an embedded end of bracketed paste. */
static inline size_t term_clean(char *text, size_t length) {
	if (!utf8_valid((const unsigned char *)text, length, false)) {
		return 0;
	}
	size_t n = 0;
	for (size_t i = 0; i < length; i++) {
		unsigned char c = text[i];
		if (c == 0xc2 && (unsigned char)text[i + 1] <= 0x9f) {
			i++;
			continue;
		}
		if (c == '\r' && i + 1 < length && text[i + 1] == '\n') {
			continue;
		}
		if (c == '\n' || c == '\r' || c == '\t' || (c >= 32 && c != 127)) {
			text[n++] = c == '\n' ? '\r' : c;
		}
	}
	return n;
}

#endif

#include "fuzz.h"
#include "paste.h"

/* The user's clipboard goes into a pty only as UTF-8 text. Filtering it a
 * second time should do nothing. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	char *text = malloc(size + 1);
	if (!text) {
		return 0;
	}
	memcpy(text, data, size);
	size_t n = term_clean(text, size);
	if (n > size || !utf8_valid((const unsigned char *)text, n, false)) {
		abort();
	}
	for (size_t i = 0; i < n; i++) {
		unsigned char c = text[i];
		if ((c < 32 && c != '\r' && c != '\t') || c == 127) {
			abort();
		}
	}
	if (term_clean(text, n) != n) {
		abort();
	}
	free(text);
	return 0;
}

#ifndef TW_STRLIST_H
#define TW_STRLIST_H

#include <stdlib.h>

static inline void argv_free(char **argv) {
	for (size_t i = 0; argv != NULL && argv[i] != NULL; i++) {
		free(argv[i]);
	}
	free(argv);
}

static inline void strings_free(char **strings, size_t count) {
	for (size_t i = 0; i < count; i++) {
		free(strings[i]);
	}
	free(strings);
}

#endif

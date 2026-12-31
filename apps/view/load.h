#ifndef TW_VIEW_LOAD_H
#define TW_VIEW_LOAD_H

#include <stddef.h>

void decode_fail(char *error, size_t length, const char *format, ...) __attribute__((format(printf, 3, 4)));
/* Read a nonempty file, reserving tail bytes for the parser's terminators. */
void *load_bytes(const char *path, int limit, size_t tail, size_t *size, char *error, size_t error_length);

#endif

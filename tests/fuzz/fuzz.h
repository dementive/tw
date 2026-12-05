/* What the fuzz targets share. Each reads one kind of file or message that
 * comes from outside; `meson setup build-fuzz -Dfuzz=true` with clang builds
 * them (docs/testing.md). */
#ifndef TW_TESTS_FUZZ_H
#define TW_TESTS_FUZZ_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/* A directory of this run's own, made once and left in /tmp. */
static inline const char *fuzz_dir(void) {
	static char dir[] = "/tmp/tw-fuzz-XXXXXX";
	static const char *made;
	if (made == NULL && (made = mkdtemp(dir)) == NULL) {
		abort();
	}
	return made;
}

/* The input as the file `name` there, for what reads files. */
static inline const char *fuzz_file(const char *name, const uint8_t *data, size_t size) {
	static char path[256];
	snprintf(path, sizeof(path), "%s/%s", fuzz_dir(), name);
	FILE *stream = fopen(path, "w");
	if (stream == NULL || (size > 0 && fwrite(data, 1, size, stream) != size) || fclose(stream) != 0) {
		abort();
	}
	return path;
}

#endif

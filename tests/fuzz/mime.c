#include <string.h>
#include <sys/stat.h>

#include "fuzz.h"
#include "mime.h"

/* A file's name, up to the first newline, and its contents. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	const uint8_t *end = memchr(data, '\n', size);
	size_t length = end != NULL ? (size_t)(end - data) : size;
	char name[200];
	snprintf(name, sizeof(name), "%.*s", (int)(length < 199 ? length : 199), (const char *)data);
	const char *path = fuzz_file("a", end != NULL ? end + 1 : data, end != NULL ? size - length - 1 : 0);
	struct stat info;
	if (stat(path, &info) != 0) {
		abort();
	}
	const char *type = mime_of_file(path, name, info.st_mode);
	const char *names[8];
	mime_comment(type);
	mime_icon_names(mime_of_name(name), names, 8);
	mime_is_a(type, "text/plain");
	return 0;
}

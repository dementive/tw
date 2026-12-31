#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "load.h"

void decode_fail(char *error, size_t length, const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(error, length, format, args);
	va_end(args);
}

void *load_bytes(const char *path, int limit, size_t tail, size_t *size, char *error, size_t error_length) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat info;
	if (fd < 0 || fstat(fd, &info) != 0) {
		decode_fail(error, error_length, "Cannot read it: %s", strerror(errno));
		if (fd >= 0) {
			close(fd);
		}
		return NULL;
	}
	if (info.st_size <= 0 || info.st_size > limit || tail > (size_t)-1 - (size_t)info.st_size) {
		decode_fail(error, error_length, info.st_size <= 0 ? "The file is empty" : "The file is too big");
		close(fd);
		return NULL;
	}
	unsigned char *data = malloc((size_t)info.st_size + tail);
	size_t used = 0;
	while (data != NULL && used < (size_t)info.st_size) {
		ssize_t got = read(fd, data + used, (size_t)info.st_size - used);
		if (got < 0 && errno == EINTR) {
			continue;
		}
		if (got <= 0) {
			break;
		}
		used += (size_t)got;
	}
	close(fd);
	if (data == NULL || used != (size_t)info.st_size) {
		free(data);
		decode_fail(error, error_length, "Cannot read it");
		return NULL;
	}
	*size = used;
	return data;
}

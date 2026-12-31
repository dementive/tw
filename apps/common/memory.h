#ifndef TW_MEMORY_H
#define TW_MEMORY_H

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static inline bool memory_write(int fd, const void *data, size_t size) {
	for (size_t done = 0; done < size;) {
		ssize_t wrote = write(fd, (const char *)data + done, size - done);
		if (wrote < 0 && errno == EINTR) {
			continue;
		}
		if (wrote <= 0) {
			return false;
		}
		done += (size_t)wrote;
	}
	return true;
}

static inline int memory_copy(const char *name, const void *data, size_t size, unsigned flags) {
	int fd = memfd_create(name, MFD_CLOEXEC | flags);
	if (fd < 0) {
		return -1;
	}
	if (!memory_write(fd, data, size)) {
		close(fd);
		return -1;
	}
	return fd;
}

/* Seal before measuring so the sender cannot shrink the mapping under us. */
static inline bool memory_check(int fd, size_t size) {
	struct stat info;
	return fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) == 0 && fstat(fd, &info) == 0 &&
		S_ISREG(info.st_mode) && (unsigned long long)info.st_size >= size;
}

#endif

/* The compositor writes the picture. The app only reads it. */
#ifndef TW_CAPTURE_H
#define TW_CAPTURE_H

#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>

/* wl_shm_pool takes a signed 32-bit size. On success the caller owns both
 * the mapping and the descriptor, which may be closed at different times. */
static inline void *capture_map(const char *name, int64_t size, int *fd) {
	*fd = size > 0 && size <= INT32_MAX ? memfd_create(name, MFD_CLOEXEC) : -1;
	if (*fd < 0) {
		return MAP_FAILED;
	}
	void *map = ftruncate(*fd, (off_t)size) == 0 ?
		mmap(NULL, (size_t)size, PROT_READ, MAP_SHARED, *fd, 0) : MAP_FAILED;
	if (map == MAP_FAILED) {
		close(*fd);
		*fd = -1;
	}
	return map;
}

#endif

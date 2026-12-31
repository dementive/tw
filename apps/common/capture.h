#ifndef TW_CAPTURE_H
#define TW_CAPTURE_H

#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

static inline struct wl_buffer *shm_buffer(struct wl_shm *shm, int fd, int32_t size,
		int width, int height, int32_t stride, uint32_t format) {
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride, format);
	wl_shm_pool_destroy(pool);
	return buffer;
}

/* For capture the compositor writes the picture and the app only reads it.
 * wl_shm_pool takes a signed 32-bit size. On success the caller owns both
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

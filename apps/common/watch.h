#ifndef TW_WATCH_H
#define TW_WATCH_H

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>
#include <wayland-client.h>

#include "keys.h"

struct watch {
	int fd;
	void (*ready)(void);
};

static inline void watch_set(struct watch *list, size_t count, int fd, void (*ready)(void)) {
	struct watch *empty = NULL;
	for (size_t i = 0; i < count; i++) {
		if (list[i].ready != NULL && list[i].fd == fd) {
			list[i].ready = ready;
			return;
		}
		if (list[i].ready == NULL && empty == NULL) {
			empty = &list[i];
		}
	}
	if (ready != NULL && empty != NULL) {
		*empty = (struct watch){fd, ready};
	}
}

/* The caller fills any extra descriptors after these, before waiting. */
enum { watch_base = 3 };
static inline int watch_wait(struct wl_display *display, int timer, const struct watch *list,
		size_t count, struct pollfd *fds, size_t total) {
	if (wl_display_flush(display) < 0 && errno != EAGAIN) {
		return -1;
	}
	fds[0] = (struct pollfd){wl_display_get_fd(display), POLLIN, 0};
	fds[1] = (struct pollfd){keys_fd(), POLLIN, 0};
	fds[2] = (struct pollfd){timer, POLLIN, 0};
	for (size_t i = 0; i < count; i++) {
		fds[watch_base + i] = (struct pollfd){list[i].ready != NULL ? list[i].fd : -1, POLLIN, 0};
	}
	if (poll(fds, total, -1) < 0) {
		return errno == EINTR ? 0 : -1;
	}
	return fds[0].revents != 0 && wl_display_dispatch(display) < 0 ? -1 : 1;
}

/* After the app has handled a close from the compositor. A callback can
 * stop the app or remove another watch. */
static inline void watch_dispatch(const struct watch *list, size_t count, const struct pollfd *fds,
		const bool *running, void (*timer)(void)) {
	if ((fds[1].revents & POLLIN) != 0 && *running) {
		keys_repeat();
	}
	uint64_t fired;
	if ((fds[2].revents & POLLIN) != 0 &&
			read(fds[2].fd, &fired, sizeof(fired)) == sizeof(fired) && timer != NULL) {
		timer();
	}
	for (size_t i = 0; i < count; i++) {
		if (fds[watch_base + i].revents != 0 && list[i].ready != NULL && *running) {
			list[i].ready();
		}
	}
}

#endif

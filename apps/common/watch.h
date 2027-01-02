#ifndef TW_WATCH_H
#define TW_WATCH_H

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>
#include <wayland-client.h>

#include "keys.h"
#include "length.h"

#define WATCHES(list) (list), LENGTH(list)

struct watch {
	int fd;
	bool writable;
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
		*empty = (struct watch){.fd = fd, .ready = ready};
	}
}

static inline void watch_poll(const struct watch *list, size_t count, struct pollfd *fds) {
	for (size_t i = 0; i < count; i++) {
		fds[i] = (struct pollfd){list[i].ready != NULL ? list[i].fd : -1,
			list[i].writable ? POLLIN | POLLOUT : POLLIN, 0};
	}
}

static inline void watch_ready_all(const struct watch *list, size_t count,
		const struct pollfd *fds, const bool *running) {
	for (size_t i = 0; i < count; i++) {
		if (*running && fds[i].revents != 0 && fds[i].fd == list[i].fd && list[i].ready != NULL) {
			list[i].ready();
		}
	}
}

/* The caller fills any extra descriptors after these, before waiting. */
enum { watch_base = 3 };
static inline int watch_wait(struct wl_display *connection, int timer, const struct watch *list,
		size_t count, struct pollfd *fds, size_t total) {
	short events = POLLIN;
	if (wl_display_flush(connection) < 0) {
		if (errno != EAGAIN) {
			return -1;
		}
		events |= POLLOUT;
	}
	fds[0] = (struct pollfd){wl_display_get_fd(connection), events, 0};
	fds[1] = (struct pollfd){keys_fd(), POLLIN, 0};
	fds[2] = (struct pollfd){timer, POLLIN, 0};
	watch_poll(list, count, fds + watch_base);
	if (poll(fds, total, -1) < 0) {
		return errno == EINTR ? 0 : -1;
	}
	/* A writable socket only needs another flush, dispatch would block. */
	return (fds[0].revents & ~POLLOUT) && wl_display_dispatch(connection) < 0 ? -1 : 1;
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
	watch_ready_all(list, count, fds + watch_base, running);
}

#endif

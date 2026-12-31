#ifndef TW_MONOTONIC_H
#define TW_MONOTONIC_H

#include <stdint.h>
#include <time.h>
#include <sys/timerfd.h>

static inline struct timespec milliseconds(long long ms) {
	return (struct timespec){ms / 1000, (long)(ms % 1000) * 1000000};
}

static inline int timer_open(void) {
	return timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
}

static inline void timer_after(int fd, int ms) {
	if (fd >= 0) {
		struct itimerspec spec = {.it_value = milliseconds(ms)};
		timerfd_settime(fd, 0, &spec, NULL);
	}
}

static inline int64_t now_us(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static inline long long now_ms(void) {
	return now_us() / 1000;
}

#endif

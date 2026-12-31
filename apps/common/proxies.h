#ifndef TW_PROXIES_H
#define TW_PROXIES_H

#include <wayland-client.h>
#include "length.h"

/* Drop only our side on disconnect. Some bound versions have no destructor request. */
static inline void proxies_drop(struct wl_proxy **list, size_t count) {
	for (size_t i = 0; i < count; i++) {
		if (list[i] != NULL) {
			wl_proxy_destroy(list[i]);
		}
	}
}

#endif

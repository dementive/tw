#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "copy.h"
#include "ext-data-control-v1-client-protocol.h"

static struct ext_data_control_manager_v1 *manager;
static struct ext_data_control_source_v1 *source;
static struct ext_data_control_device_v1 *device;
static struct copy_type offered[4];
static size_t offered_count, read_count; /* the compositor asks for one after the other */
static bool replaced; /* another copy took its place */

/* One reader at a time: the compositor is the first, as soon as the copy is
 * made. */
static int reader = -1;
static const struct copy_type *reads; /* what it wants */
static size_t sent;

bool copy_global(struct wl_registry *registry, uint32_t name, const char *interface,
		uint32_t version) {
	if (strcmp(interface, ext_data_control_manager_v1_interface.name) != 0) {
		return false;
	}
	manager = wl_registry_bind(registry, name, &ext_data_control_manager_v1_interface, 1);
	return true;
}

static void source_send(void *data, struct ext_data_control_source_v1 *from,
		const char *mime, int32_t fd) {
	int flags = fcntl(fd, F_GETFL);
	const struct copy_type *type = NULL;
	for (size_t i = 0; i < offered_count && type == NULL; i++) {
		type = strcmp(offered[i].mime, mime) == 0 ? &offered[i] : NULL;
	}
	if (reader >= 0 || type == NULL || flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
		close(fd);
		return;
	}
	reads = type;
	reader = fd;
	sent = 0;
}

static void source_cancelled(void *data, struct ext_data_control_source_v1 *from) {
	replaced = true;
}

static const struct ext_data_control_source_v1_listener source_listener = {
	.send = source_send,
	.cancelled = source_cancelled,
};

/* What is on the clipboard is told to whoever has a device, and is of no
 * interest here. An offer is let go when it is said what it is of, right after
 * it is made: libwayland never frees one destroyed while an event that names
 * it waits. */
static void device_offer(void *data, struct ext_data_control_device_v1 *from,
		struct ext_data_control_offer_v1 *offer) {
}

static void device_selection(void *data, struct ext_data_control_device_v1 *from,
		struct ext_data_control_offer_v1 *offer) {
	if (offer != NULL) {
		ext_data_control_offer_v1_destroy(offer);
	}
}

static void device_finished(void *data, struct ext_data_control_device_v1 *from) {
	replaced = true;
}

static const struct ext_data_control_device_v1_listener device_listener = {
	.data_offer = device_offer,
	.selection = device_selection,
	.finished = device_finished,
	.primary_selection = device_selection,
};

bool copy_offer(struct wl_seat *seat, const char *mime, const void *bytes, size_t size) {
	return copy_offer_types(seat, &(struct copy_type){mime, bytes, size}, 1);
}

bool copy_offer_types(struct wl_seat *seat, const struct copy_type *types, size_t count) {
	if (manager == NULL || seat == NULL || count > sizeof(offered) / sizeof(offered[0])) {
		return false;
	}
	memcpy(offered, types, count * sizeof(*types));
	offered_count = count;
	read_count = 0;
	device = ext_data_control_manager_v1_get_data_device(manager, seat);
	ext_data_control_device_v1_add_listener(device, &device_listener, NULL);
	source = ext_data_control_manager_v1_create_data_source(manager);
	ext_data_control_source_v1_add_listener(source, &source_listener, NULL);
	for (size_t i = 0; i < count; i++) {
		ext_data_control_source_v1_offer(source, types[i].mime);
	}
	ext_data_control_device_v1_set_selection(device, source);
	return true;
}

static int64_t now_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/*
 * Writes what the reader takes. True once it has taken the last byte out of
 * the pipe: written is not enough, since a program that is gone while its copy
 * is still being read has it dropped as cut short (src/clipboard.c).
 */
static bool reader_feed(bool *gone) {
	while (sent < reads->size) {
		ssize_t wrote = write(reader, (const unsigned char *)reads->bytes + sent,
			reads->size - sent);
		if (wrote < 0) {
			*gone = errno != EAGAIN && errno != EINTR;
			return false;
		}
		sent += (size_t)wrote;
	}
	int left = 0;
	return ioctl(reader, FIONREAD, &left) == 0 && left == 0;
}

bool copy_leave(struct wl_display *display, int limit_ms) {
	int64_t end = now_ms() + limit_ms;
	while (!replaced) {
		int64_t left = end - now_ms();
		while (wl_display_prepare_read(display) != 0) {
			wl_display_dispatch_pending(display);
		}
		wl_display_flush(display);
		if (left <= 0) {
			wl_display_cancel_read(display);
			return false;
		}
		/* All written but not all read: nothing tells when it is. */
		bool draining = reader >= 0 && sent == reads->size;
		struct pollfd fds[2] = {
			{.fd = wl_display_get_fd(display), .events = POLLIN},
			{.fd = draining ? -1 : reader, .events = POLLOUT},
		};
		int ready = poll(fds, 2, draining ? 1 : (int)left);
		if (ready > 0 && fds[0].revents != 0) {
			if (wl_display_read_events(display) < 0) {
				return false;
			}
		} else {
			wl_display_cancel_read(display);
		}
		if (wl_display_dispatch_pending(display) < 0) {
			return false;
		}
		if (reader < 0) {
			continue;
		}
		bool gone = false, read = reader_feed(&gone);
		if (read || gone) {
			close(reader);
			reader = -1;
		}
		if (read && ++read_count == offered_count) {
			/* The end of the pipe is seen before the answer to this, and
			 * so before the end of the connection. */
			return wl_display_roundtrip(display) >= 0 &&
				wl_display_roundtrip(display) >= 0;
		}
	}
	return true;
}

static void alone_global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	struct wl_seat **seat = data;
	if (!copy_global(registry, name, interface, version) && *seat == NULL &&
			strcmp(interface, wl_seat_interface.name) == 0) {
		*seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
	}
}

static void alone_remove(void *data, struct wl_registry *registry, uint32_t name) {
}

static const struct wl_registry_listener alone_listener = {
	.global = alone_global,
	.global_remove = alone_remove,
};

bool copy_alone(const char *mime, const void *bytes, size_t size) {
	struct wl_display *display = wl_display_connect(NULL);
	if (display == NULL) {
		return false;
	}
	struct wl_seat *seat = NULL;
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &alone_listener, &seat);
	replaced = false;
	wl_display_roundtrip(display);
	bool left = copy_offer(seat, mime, bytes, size) && copy_leave(display, copy_ms);
	if (reader >= 0) {
		close(reader);
		reader = -1;
	}
	if (source != NULL) {
		ext_data_control_source_v1_destroy(source);
		source = NULL;
	}
	if (device != NULL) {
		ext_data_control_device_v1_destroy(device);
		device = NULL;
	}
	if (manager != NULL) {
		ext_data_control_manager_v1_destroy(manager);
		manager = NULL;
	}
	if (seat != NULL) {
		wl_seat_destroy(seat);
	}
	wl_registry_destroy(registry);
	wl_display_disconnect(display);
	return left;
}

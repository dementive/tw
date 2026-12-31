/* Common to the layer-shell box and the xdg window. Each app uses one. */
#ifndef TW_FRONTEND_H
#define TW_FRONTEND_H

#include <errno.h>
#include <stdio.h>
#include <unistd.h>
#include "keys.h"
#include "monotonic.h"
#include "proxies.h"
#include "seat.h"
#include "surface.h"

static struct wl_display *display;
static struct wl_registry *registry;
static int timer_fd = -1;

static bool frontend_global(const struct seat_app *seat, struct wl_registry *from,
		uint32_t name, const char *interface, uint32_t version) {
	return surface_global(from, name, interface, version) ||
		seat_global(seat, from, name, interface, version);
}

static void registry_global_remove(void *data, struct wl_registry *from, uint32_t name) {
}

static bool frontend_connect(const struct keys_app *keys, const struct wl_registry_listener *listener) {
	bool keys_ready = keys_open(keys);
	timer_fd = timer_open();
	display = wl_display_connect(NULL);
	if (display == NULL) {
		fprintf(stderr, "%s: no Wayland compositor\n", program_invocation_short_name);
		return false;
	}
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, listener, NULL);
	if (wl_display_roundtrip(display) < 0 || !surface_globals() ||
			seat_get() == NULL || !keys_ready) {
		fprintf(stderr, "%s: missing Wayland input or surface support\n", program_invocation_short_name);
		return false;
	}
	return true;
}

static bool frontend_picture(struct picture *picture, const char *font, int width, int height) {
	font_open(font);
	if (picture_open(picture, width, height)) {
		return true;
	}
	fprintf(stderr, "%s: no memory for the picture\n", program_invocation_short_name);
	return false;
}

static void frontend_disconnect(struct wl_proxy **proxies, size_t count) {
	seat_finish();
	surfaces_finish();
	proxies_drop(proxies, count);
	wl_display_flush(display);
	wl_display_disconnect(display);
	display = NULL;
}

static void frontend_finish(void) {
	keys_close();
	if (timer_fd >= 0) {
		close(timer_fd);
	}
	timer_fd = -1;
	font_close();
}

#endif

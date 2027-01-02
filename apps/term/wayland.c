#define _GNU_SOURCE
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "primary-selection-unstable-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "seat.h"
#include "win.h"
#include "wayland.h"

static struct xdg_activation_v1 *activation;
static struct xdg_activation_token_v1 *pending;
static struct zwp_primary_selection_device_manager_v1 *manager;
static struct zwp_primary_selection_device_v1 *device;
static struct zwp_primary_selection_source_v1 *source;
static struct zwp_primary_selection_offer_v1 *selection;
static const char *const types[] = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING"};
static char *own;

void term_global(struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
	if (!strcmp(interface, xdg_activation_v1_interface.name)) {
		activation = wl_registry_bind(registry, name, &xdg_activation_v1_interface, 1);
	} else if (!strcmp(interface, zwp_primary_selection_device_manager_v1_interface.name)) {
		manager = wl_registry_bind(registry, name, &zwp_primary_selection_device_manager_v1_interface, 1);
	}
}

static void done(void *data, struct xdg_activation_token_v1 *token, const char *name) {
	xdg_activation_v1_activate(activation, name, win_surface());
	xdg_activation_token_v1_destroy(token);
	pending = NULL;
}

void term_bell(void) {
	static const struct xdg_activation_token_v1_listener listener = {.done = done};
	if (activation && !pending) {
		/* No serial or surface. This asks for attention, never focus. */
		pending = xdg_activation_v1_get_activation_token(activation);
		xdg_activation_token_v1_add_listener(pending, &listener, NULL);
		xdg_activation_token_v1_commit(pending);
	}
}

static void send_primary(void *data, struct zwp_primary_selection_source_v1 *from,
		const char *mime, int32_t fd) {
	if (from == source && own) {
		win_send(fd, own);
	} else {
		close(fd);
	}
}

static void cancelled(void *data, struct zwp_primary_selection_source_v1 *from) {
	if (from == source) {
		source = NULL;
		free(own);
		own = NULL;
	}
	zwp_primary_selection_source_v1_destroy(from);
}

void primary_set(char *text) {
	static const struct zwp_primary_selection_source_v1_listener listener = {
		.send = send_primary, .cancelled = cancelled,
	};
	if (!device || !text || !*text) {
		free(text);
		return;
	}
	if (source) {
		zwp_primary_selection_source_v1_destroy(source);
	}
	free(own);
	own = text;
	source = zwp_primary_selection_device_manager_v1_create_source(manager);
	zwp_primary_selection_source_v1_add_listener(source, &listener, NULL);
	for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		zwp_primary_selection_source_v1_offer(source, types[i]);
	}
	zwp_primary_selection_device_v1_set_selection(device, source, seat_serial());
}

static void mime_type(void *data, struct zwp_primary_selection_offer_v1 *offer, const char *type) {
	for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		if (!strcmp(type, types[i]) && (!data || data == &types[2] || i == 0)) {
			zwp_primary_selection_offer_v1_set_user_data(offer, (void *)&types[i]);
		}
	}
}

static void offered(void *data, struct zwp_primary_selection_device_v1 *from,
		struct zwp_primary_selection_offer_v1 *offer) {
	static const struct zwp_primary_selection_offer_v1_listener listener = {.offer = mime_type};
	zwp_primary_selection_offer_v1_add_listener(offer, &listener, NULL);
}

static void selected(void *data, struct zwp_primary_selection_device_v1 *from,
		struct zwp_primary_selection_offer_v1 *offer) {
	if (selection) {
		zwp_primary_selection_offer_v1_destroy(selection);
	}
	selection = offer;
}

char *primary_get(size_t *length) {
	if (own) {
		*length = strlen(own);
		return strdup(own);
	}
	const char *const *type = selection ? zwp_primary_selection_offer_v1_get_user_data(selection) : NULL;
	int fds[2];
	if (!type || pipe2(fds, O_CLOEXEC) < 0) {
		return NULL;
	}
	zwp_primary_selection_offer_v1_receive(selection, *type, fds[1]);
	close(fds[1]);
	return win_receive(fds[0], length);
}

void term_devices(void) {
	static const struct zwp_primary_selection_device_v1_listener listener = {
		.data_offer = offered, .selection = selected,
	};
	if (manager && seat_get()) {
		device = zwp_primary_selection_device_manager_v1_get_device(manager, seat_get());
		zwp_primary_selection_device_v1_add_listener(device, &listener, NULL);
	}
}

void term_devices_close(void) {
	if (pending) {
		xdg_activation_token_v1_destroy(pending);
	}
	if (activation) {
		xdg_activation_v1_destroy(activation);
	}
	if (selection) {
		zwp_primary_selection_offer_v1_destroy(selection);
	}
	if (source) {
		zwp_primary_selection_source_v1_destroy(source);
	}
	free(own);
	if (device) {
		zwp_primary_selection_device_v1_destroy(device);
	}
	if (manager) {
		zwp_primary_selection_device_manager_v1_destroy(manager);
	}
}

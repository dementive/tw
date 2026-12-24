#define _GNU_SOURCE
#include <glob.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "dbus.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "mark.h"
#include "path.h"
#include "say.h"
#include "set.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

enum {
	finer = 3, /* drawn at so many times its size, for screens of any scale */
	answer_ms = 500,
};

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wp_viewporter *viewporter;
static struct zwlr_layer_shell_v1 *layers;
static struct zwp_idle_inhibit_manager_v1 *inhibitors;

static struct wl_surface *surface;
static struct wp_viewport *viewport;
static struct zwlr_layer_surface_v1 *layer;
static struct wl_buffer *dot;
static int dot_across;

bool mark_global(struct wl_registry *registry, uint32_t name, const char *interface,
		uint32_t version) {
	if (strcmp(interface, wl_compositor_interface.name) == 0 && version >= 4) {
		compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
		return false; /* the pictures want it too */
	} else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
		viewporter = wl_registry_bind(registry, name, &wp_viewporter_interface, 1);
	} else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
		layers = wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(interface, zwp_idle_inhibit_manager_v1_interface.name) == 0) {
		inhibitors = wl_registry_bind(registry, name, &zwp_idle_inhibit_manager_v1_interface, 1);
	} else {
		return false;
	}
	return true;
}

/* A round dot with a dark edge, to be seen on anything. */
static struct wl_buffer *dot_draw(int across, uint32_t color) {
	int side = across * finer;
	size_t size = (size_t)side * (size_t)side * 4;
	int fd = memfd_create("tw-clip-dot", MFD_CLOEXEC);
	uint32_t *pixels = fd >= 0 && ftruncate(fd, (off_t)size) == 0 ?
		mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
	if (pixels == MAP_FAILED) {
		if (fd >= 0) {
			close(fd);
		}
		return NULL;
	}
	double middle = side / 2.0, inner = middle * 0.8;
	for (int y = 0; y < side; y++) {
		for (int x = 0; x < side; x++) {
			double from = hypot(x + 0.5 - middle, y + 0.5 - middle);
			double shown = fmax(0, fmin(1, middle - from)), lit = fmax(0, fmin(1, inner - from));
			uint32_t pixel = (uint32_t)lround(shown * 255) << 24;
			for (int shift = 0; shift < 24; shift += 8) {
				pixel |= (uint32_t)lround((color >> shift & 0xff) * lit) << shift;
			}
			pixels[y * side + x] = pixel;
		}
	}
	munmap(pixels, size);
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, side, side, side * 4,
		WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	return buffer;
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *from, uint32_t serial,
		uint32_t width, uint32_t height) {
	zwlr_layer_surface_v1_ack_configure(from, serial);
	wl_surface_attach(surface, dot, 0, 0);
	wp_viewport_set_destination(viewport, dot_across, dot_across);
	wl_surface_damage_buffer(surface, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_commit(surface);
}

/* Its screen went; the recording, of another one, goes on. */
static void layer_closed(void *data, struct zwlr_layer_surface_v1 *from) {
	mark_hide();
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
	.configure = layer_configure,
	.closed = layer_closed,
};

void mark_show(struct wl_output *output, int corner, int size, int margin, uint32_t color) {
	mark_hide();
	if (size <= 0 || compositor == NULL || shm == NULL || viewporter == NULL || layers == NULL) {
		return;
	}
	dot = dot_draw(size, color);
	if (dot == NULL) {
		return;
	}
	dot_across = size;
	surface = wl_compositor_create_surface(compositor);
	viewport = wp_viewporter_get_viewport(viewporter, surface);
	struct wl_region *none = wl_compositor_create_region(compositor);
	wl_surface_set_input_region(surface, none);
	wl_region_destroy(none);
	layer = zwlr_layer_shell_v1_get_layer_surface(layers, surface, output,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "tw-clip");
	zwlr_layer_surface_v1_set_size(layer, (uint32_t)size, (uint32_t)size);
	if (corner >= 0) {
		zwlr_layer_surface_v1_set_anchor(layer,
			(corner < 2 ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM) |
			(corner % 2 == 0 ? ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT :
				ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT));
		zwlr_layer_surface_v1_set_margin(layer, margin, margin, margin, margin);
	}
	zwlr_layer_surface_v1_set_exclusive_zone(layer, -1);
	zwlr_layer_surface_v1_add_listener(layer, &layer_listener, NULL);
	wl_surface_commit(surface);
	say("dot: %s", corner < 0 ? "in the middle" : corner == 0 ? "top right" :
		corner == 1 ? "top left" : corner == 2 ? "bottom right" : "bottom left");
}

void mark_hide(void) {
	if (surface == NULL) {
		return;
	}
	zwlr_layer_surface_v1_destroy(layer);
	wp_viewport_destroy(viewport);
	wl_surface_destroy(surface);
	wl_buffer_destroy(dot);
	surface = NULL;
}

/* --- Awake --------------------------------------------------------------------------- */

static struct wl_surface *pixel;
static struct zwlr_layer_surface_v1 *pixel_layer;
static struct wl_buffer *clear;
static struct zwp_idle_inhibitor_v1 *inhibitor;

static void pixel_configure(void *data, struct zwlr_layer_surface_v1 *from, uint32_t serial,
		uint32_t width, uint32_t height) {
	zwlr_layer_surface_v1_ack_configure(from, serial);
	wl_surface_attach(pixel, clear, 0, 0);
	wl_surface_damage_buffer(pixel, 0, 0, 1, 1);
	wl_surface_commit(pixel);
}

static void pixel_closed(void *data, struct zwlr_layer_surface_v1 *from) {
	zwp_idle_inhibitor_v1_destroy(inhibitor);
	zwlr_layer_surface_v1_destroy(pixel_layer);
	wl_surface_destroy(pixel);
	wl_buffer_destroy(clear);
}

static const struct zwlr_layer_surface_v1_listener pixel_listener = {
	.configure = pixel_configure,
	.closed = pixel_closed,
};

void mark_awake(struct wl_output *output) {
	int fd = -1;
	if (inhibitors == NULL || compositor == NULL || shm == NULL || layers == NULL ||
			(fd = memfd_create("tw-clip-pixel", MFD_CLOEXEC)) < 0 || ftruncate(fd, 4) != 0) {
		if (fd >= 0) {
			close(fd);
		}
		return;
	}
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, 4);
	clear = wl_shm_pool_create_buffer(pool, 0, 1, 1, 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	pixel = wl_compositor_create_surface(compositor);
	struct wl_region *none = wl_compositor_create_region(compositor);
	wl_surface_set_input_region(pixel, none);
	wl_region_destroy(none);
	inhibitor = zwp_idle_inhibit_manager_v1_create_inhibitor(inhibitors, pixel);
	pixel_layer = zwlr_layer_shell_v1_get_layer_surface(layers, pixel, output,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "tw-clip");
	zwlr_layer_surface_v1_set_size(pixel_layer, 1, 1);
	zwlr_layer_surface_v1_set_anchor(pixel_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
	zwlr_layer_surface_v1_set_exclusive_zone(pixel_layer, -1);
	zwlr_layer_surface_v1_add_listener(pixel_layer, &pixel_listener, NULL);
	wl_surface_commit(pixel);
}

/* --- The light ----------------------------------------------------------------------- */

static size_t answers;

static void answered(const struct bus_message *reply, void *data) {
	answers++;
}

void mark_light(bool on) {
	const char *sys = getenv("TW_SYS");
	char pattern[256];
	glob_t found;
	snprintf(pattern, sizeof(pattern), "%s/class/leds/*::scrolllock", sys != NULL ? sys : "/sys");
	if (glob(pattern, 0, NULL, &found) != 0) {
		return;
	}
	if (dbus_open(DBUS_SYSTEM, NULL, NULL)) {
		answers = 0;
		for (size_t i = 0; i < found.gl_pathc; i++) {
			struct light light = {.subsystem = "leds", .most = 1};
			snprintf(light.name, sizeof(light.name), "%s", path_base(found.gl_pathv[i]));
			light_set(&light, on, answered, NULL);
		}
		while (answers < found.gl_pathc && dbus_fd() >= 0) {
			struct pollfd bus = {.fd = dbus_fd(), .events = POLLIN};
			if (poll(&bus, 1, answer_ms) <= 0 || !dbus_read()) {
				break;
			}
		}
		dbus_close();
		say("light: %s", on ? "on" : "off");
	}
	globfree(&found);
}

#define _GNU_SOURCE
#include <string.h>
#include <wayland-client.h>

#include "capture.h"
#include "say.h"
#include "proxies.h"
#include "fractional-scale-v1-client-protocol.h"
#include "surface.h"
#include "viewporter-client-protocol.h"

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wp_viewporter *viewporter;
static struct wp_fractional_scale_manager_v1 *scales;

bool surface_global(struct wl_registry *registry, uint32_t name, const char *interface,
		uint32_t version) {
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		/* 4: damage in the picture's pixels. */
		if (version >= 4) {
			compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
		}
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
		viewporter = wl_registry_bind(registry, name, &wp_viewporter_interface, 1);
	} else if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0) {
		scales = wl_registry_bind(registry, name,
			&wp_fractional_scale_manager_v1_interface, 1);
	} else {
		return false;
	}
	return true;
}

bool surface_globals(void) {
	return compositor != NULL && shm != NULL;
}

uint32_t surface_scale(const struct surface *surface) {
	return surface->scale != 0 ? surface->scale : 120;
}

int surface_px(const struct surface *surface, int logical) {
	return scaled_px(logical, (int)surface_scale(surface));
}

static void scale_preferred(void *data, struct wp_fractional_scale_v1 *object, uint32_t value) {
	struct surface *surface = data;
	if (value != 0 && value != surface_scale(surface)) {
		surface->scale = value;
		surface->rescaled(surface->data);
	}
}

static const struct wp_fractional_scale_v1_listener scale_listener = {
	.preferred_scale = scale_preferred,
};

void surface_open(struct surface *surface, void (*rescaled)(void *data), void *data) {
	surface->wl = wl_compositor_create_surface(compositor);
	surface->rescaled = rescaled;
	surface->data = data;
	/* The two that make text sharp on a screen at a scale like 1.25: one says
	 * what the scale is, the other lets a picture in the screen's own pixels
	 * stand for a size in logical ones. Without either the scale stays 120. */
	if (viewporter != NULL && scales != NULL) {
		surface->viewport = wp_viewporter_get_viewport(viewporter, surface->wl);
		surface->fractional = wp_fractional_scale_manager_v1_get_fractional_scale(scales,
			surface->wl);
		wp_fractional_scale_v1_add_listener(surface->fractional, &scale_listener, surface);
	}
}

static void present(struct surface *surface, struct wl_buffer *drawn, int width, int height,
		int top, int bottom) {
	wl_surface_attach(surface->wl, drawn, 0, 0);
	if (surface->viewport != NULL) {
		wp_viewport_set_destination(surface->viewport, width, height);
	}
	wl_surface_damage_buffer(surface->wl, 0, top, INT32_MAX, bottom - top);
	wl_surface_commit(surface->wl);
	if (surface->buffer != NULL) {
		wl_buffer_destroy(surface->buffer);
	}
	surface->buffer = NULL;
}

void surface_show(struct surface *surface, struct picture *picture, int width, int height) {
	struct wl_buffer *drawn = picture_finish(picture, shm, WL_SHM_FORMAT_XRGB8888);
	present(surface, drawn, width, height, 0, INT32_MAX);
	surface->buffer = drawn;
}

static void released(void *data, struct wl_buffer *buffer) {
	struct frame *frame = data;
	frame->busy = false;
}

static const struct wl_buffer_listener frame_listener = {.release = released};

void frame_drop(struct frame *frame) {
	if (frame->buffer) {
		wl_buffer_destroy(frame->buffer);
		picture_drop(&frame->picture);
		*frame = (struct frame){0};
	}
}

struct picture *frame_get(struct frame *frame, int width, int height, bool *fresh) {
	struct picture *picture = &frame->picture;
	if (frame->buffer && (picture->width != width || picture->height != height)) {
		frame_drop(frame);
	}
	if (frame->busy) {
		return NULL;
	}
	*fresh = !frame->buffer;
	if (frame->buffer) {
		say("reuse released frame");
		return picture;
	}
	if (!picture_open(picture, width, height)) {
		return NULL;
	}
	frame->buffer = shm_buffer(shm, picture->fd, (int32_t)picture->size, width, height,
		width * 4, WL_SHM_FORMAT_XRGB8888);
	if (!frame->buffer) {
		picture_drop(picture);
		return NULL;
	}
	wl_buffer_add_listener(frame->buffer, &frame_listener, frame);
	return picture;
}

void frame_show(struct frame *frame, struct surface *surface, int width, int height,
		int top, int bottom) {
	frame->busy = true;
	present(surface, frame->buffer, width, height, top, bottom);
}

void surface_close(struct surface *surface) {
	if (surface->fractional != NULL) {
		wp_fractional_scale_v1_destroy(surface->fractional);
	}
	if (surface->viewport != NULL) {
		wp_viewport_destroy(surface->viewport);
	}
	if (surface->wl != NULL) {
		wl_surface_destroy(surface->wl);
	}
	if (surface->buffer != NULL) {
		wl_buffer_destroy(surface->buffer);
	}
	*surface = (struct surface){.scale = surface->scale};
}

void surfaces_finish(void) {
	struct wl_proxy *proxies[] = {
		(struct wl_proxy *)compositor, (struct wl_proxy *)shm,
		(struct wl_proxy *)viewporter, (struct wl_proxy *)scales,
	};
	proxies_drop(proxies, LENGTH(proxies));
	compositor = NULL;
	shm = NULL;
	viewporter = NULL;
	scales = NULL;
}

#define _GNU_SOURCE
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "grab.h"

static struct ext_output_image_capture_source_manager_v1 *sources;
static struct ext_image_copy_capture_manager_v1 *copier;
static struct wl_shm *memory;

bool grab_global(struct wl_registry *registry, uint32_t name, const char *interface,
		uint32_t version) {
	if (strcmp(interface, ext_output_image_capture_source_manager_v1_interface.name) == 0) {
		sources = wl_registry_bind(registry, name,
			&ext_output_image_capture_source_manager_v1_interface, 1);
	} else if (strcmp(interface, ext_image_copy_capture_manager_v1_interface.name) == 0) {
		copier = wl_registry_bind(registry, name,
			&ext_image_copy_capture_manager_v1_interface, 1);
	} else {
		return false;
	}
	return true;
}

bool grab_globals(void) {
	return sources != NULL && copier != NULL;
}

/* How the pixels of a shared-memory format lie. False for one not known. */
static bool format_of(uint32_t shm_format, enum pick_format *format) {
	switch (shm_format) {
	case WL_SHM_FORMAT_XRGB8888:
	case WL_SHM_FORMAT_ARGB8888:
		*format = PICK_XRGB8888;
		return true;
	case WL_SHM_FORMAT_XBGR8888:
	case WL_SHM_FORMAT_ABGR8888:
		*format = PICK_XBGR8888;
		return true;
	case WL_SHM_FORMAT_XRGB2101010:
	case WL_SHM_FORMAT_ARGB2101010:
		*format = PICK_XRGB2101010;
		return true;
	case WL_SHM_FORMAT_XBGR2101010:
	case WL_SHM_FORMAT_ABGR2101010:
		*format = PICK_XBGR2101010;
		return true;
	case WL_SHM_FORMAT_RGB888:
		*format = PICK_RGB888;
		return true;
	case WL_SHM_FORMAT_BGR888:
		*format = PICK_BGR888;
		return true;
	}
	return false;
}

static void frame_transform(void *data, struct ext_image_copy_capture_frame_v1 *frame,
		uint32_t transform) {
}

static void frame_damage(void *data, struct ext_image_copy_capture_frame_v1 *frame,
		int32_t x, int32_t y, int32_t width, int32_t height) {
}

static void frame_time(void *data, struct ext_image_copy_capture_frame_v1 *frame,
		uint32_t high, uint32_t low, uint32_t nanoseconds) {
}

/* Unless more are to come, one picture is all: the session ends, so that the
 * screen is drawn as if nobody were looking again. */
static void grab_end(struct grab *grab, bool ready) {
	if (grab->frame != NULL) {
		ext_image_copy_capture_frame_v1_destroy(grab->frame);
		grab->frame = NULL;
	}
	if (grab->session != NULL && !(grab->going_on && ready)) {
		ext_image_copy_capture_session_v1_destroy(grab->session);
		ext_image_capture_source_v1_destroy(grab->source);
		grab->session = NULL;
		grab->source = NULL;
	}
	grab->ready = ready;
	grab->failed = !ready;
}

static void frame_ready(void *data, struct ext_image_copy_capture_frame_v1 *frame) {
	grab_end(data, true);
}

static void frame_failed(void *data, struct ext_image_copy_capture_frame_v1 *frame,
		uint32_t reason) {
	grab_end(data, false);
}

static const struct ext_image_copy_capture_frame_v1_listener frame_listener = {
	.transform = frame_transform,
	.damage = frame_damage,
	.presentation_time = frame_time,
	.ready = frame_ready,
	.failed = frame_failed,
};

static void session_size(void *data, struct ext_image_copy_capture_session_v1 *session,
		uint32_t width, uint32_t height) {
	struct grab *grab = data;
	if (grab->buffer == NULL) {
		grab->width = (int)width;
		grab->height = (int)height;
	}
}

static void session_format(void *data, struct ext_image_copy_capture_session_v1 *session,
		uint32_t shm_format) {
	struct grab *grab = data;
	enum pick_format format;
	if (grab->buffer == NULL && !grab->format_known && format_of(shm_format, &format)) {
		grab->format_known = true;
		grab->format = grab->white > 0 ? pick_format_pq(format) : format;
		grab->shm_format = shm_format;
	}
}

static void session_device(void *data, struct ext_image_copy_capture_session_v1 *session,
		struct wl_array *device) {
}

static void session_modifiers(void *data, struct ext_image_copy_capture_session_v1 *session,
		uint32_t format, struct wl_array *modifiers) {
}

void grab_next(struct grab *grab) {
	if (grab->session == NULL || grab->frame != NULL) {
		return;
	}
	grab->ready = false;
	grab->frame = ext_image_copy_capture_session_v1_create_frame(grab->session);
	ext_image_copy_capture_frame_v1_add_listener(grab->frame, &frame_listener, grab);
	ext_image_copy_capture_frame_v1_attach_buffer(grab->frame, grab->buffer);
	ext_image_copy_capture_frame_v1_damage_buffer(grab->frame, 0, 0, grab->width, grab->height);
	ext_image_copy_capture_frame_v1_capture(grab->frame);
}

/* What the picture is to be like is known: the memory for it, and the picture.
 * Said again if the screen's mode changes meanwhile, when the frame fails. */
static void session_done(void *data, struct ext_image_copy_capture_session_v1 *session) {
	struct grab *grab = data;
	if (grab->buffer != NULL) {
		return;
	}
	int64_t stride = grab->format_known ? (int64_t)grab->width *
		(int64_t)pick_format_bytes(grab->format) : 0;
	int64_t size = stride * grab->height;
	int fd = size > 0 && size <= INT32_MAX ? memfd_create("tw-shot", MFD_CLOEXEC) : -1;
	void *map = fd >= 0 && ftruncate(fd, (off_t)size) == 0 ?
		mmap(NULL, (size_t)size, PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED;
	if (map == MAP_FAILED) {
		if (fd >= 0) {
			close(fd);
		}
		grab_end(grab, false);
		return;
	}
	grab->pixels = map;
	struct wl_shm_pool *pool = wl_shm_create_pool(memory, fd, (int32_t)size);
	grab->buffer = wl_shm_pool_create_buffer(pool, 0, grab->width, grab->height,
		(int32_t)stride, grab->shm_format);
	wl_shm_pool_destroy(pool);
	grab->fd = fd;
	grab_next(grab);
}

/* The screen went away. A frame that was asked for fails by itself. */
static void session_stopped(void *data, struct ext_image_copy_capture_session_v1 *session) {
	struct grab *grab = data;
	if (grab->buffer == NULL) {
		grab_end(grab, false);
	}
}

static const struct ext_image_copy_capture_session_v1_listener session_listener = {
	.buffer_size = session_size,
	.shm_format = session_format,
	.dmabuf_device = session_device,
	.dmabuf_format = session_modifiers,
	.done = session_done,
	.stopped = session_stopped,
};

void grab_begin(struct grab *grab, struct wl_output *output, struct wl_shm *shm) {
	memory = shm;
	grab->source = ext_output_image_capture_source_manager_v1_create_source(sources, output);
	grab->session = ext_image_copy_capture_manager_v1_create_session(copier, grab->source, 0);
	ext_image_copy_capture_session_v1_add_listener(grab->session, &session_listener, grab);
}

void grab_drop(struct grab *grab) {
	grab->going_on = false;
	grab_end(grab, false);
	if (grab->buffer != NULL) {
		wl_buffer_destroy(grab->buffer);
		munmap((void *)grab->pixels, (size_t)grab->width * (size_t)grab->height *
			pick_format_bytes(grab->format));
		close(grab->fd);
	}
	*grab = (struct grab){.white = grab->white};
}

#define _GNU_SOURCE
#include <drm_fourcc.h>
#include <fcntl.h>
#include <gbm.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xf86drm.h>

#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"
#include "say.h"
#include "take.h"

enum {
	/* One being taken, the last one kept for the end, and those the card is
	 * not done with. */
	places = 5,
	kinds_most = 16,
	failures_most = 20,
};

static struct ext_output_image_capture_source_manager_v1 *screens;
static struct ext_foreign_toplevel_image_capture_source_manager_v1 *windows;
static struct ext_foreign_toplevel_list_v1 *list;
static struct ext_image_copy_capture_manager_v1 *copier;
static struct zwp_linux_dmabuf_v1 *dmabufs;
static struct wl_shm *shm;

static const struct take_app *app;
static struct ext_image_capture_source_v1 *source;
static struct ext_image_copy_capture_session_v1 *session;
static struct ext_image_copy_capture_frame_v1 *frame;
static bool stopped;
static int white;

/* What the pictures are to be like. A new one is said whole, and holds from
 * the `done` after it. */
struct kind {
	uint32_t format;
	uint64_t *modifiers; /* one plane each */
	size_t count;
};
static struct wants {
	int width, height;
	uint32_t shm_format; /* DRM_FORMAT_...; 0: none that is known */
	dev_t device;
	struct kind kinds[kinds_most];
	size_t kind_count;
} coming, wants;
static bool known, coming_begun;

static bool on_card, plain;
static char device_path[64];
static int device = -1;
static struct gbm_device *gbm;

/* Where a picture goes. It outlives a change of size for as long as the
 * encoder reads it. */
struct place {
	struct wl_buffer *buffer;
	struct gbm_bo *bo;
	void *map;
	size_t size;
	struct film_picture picture;
	int lent; /* how many times over the encoder reads it */
	bool dropped;
};
static struct place *spots[places];
static struct place *taking, *latest;
static bool renew; /* the places are not what is wanted now */
static int failures;
static int64_t frame_time;

/* --- The globals and the windows ---------------------------------------------------- */

struct entry {
	struct ext_foreign_toplevel_handle_v1 *handle;
	char identifier[64];
	bool closed;
	struct entry *next;
};
static struct entry *entries, *recorded;

static void entry_closed(void *data, struct ext_foreign_toplevel_handle_v1 *handle) {
	((struct entry *)data)->closed = true;
}

static void entry_done(void *data, struct ext_foreign_toplevel_handle_v1 *handle) {
}

static void entry_text(void *data, struct ext_foreign_toplevel_handle_v1 *handle, const char *text) {
}

static void entry_identifier(void *data, struct ext_foreign_toplevel_handle_v1 *handle,
		const char *identifier) {
	struct entry *entry = data;
	strncpy(entry->identifier, identifier, sizeof(entry->identifier) - 1);
}

static const struct ext_foreign_toplevel_handle_v1_listener entry_listener = {
	.closed = entry_closed,
	.done = entry_done,
	.title = entry_text,
	.app_id = entry_text,
	.identifier = entry_identifier,
};

static void list_window(void *data, struct ext_foreign_toplevel_list_v1 *from,
		struct ext_foreign_toplevel_handle_v1 *handle) {
	struct entry *entry = calloc(1, sizeof(*entry));
	if (entry == NULL) {
		ext_foreign_toplevel_handle_v1_destroy(handle);
		return;
	}
	entry->handle = handle;
	entry->next = entries;
	entries = entry;
	ext_foreign_toplevel_handle_v1_add_listener(handle, &entry_listener, entry);
}

static void list_finished(void *data, struct ext_foreign_toplevel_list_v1 *from) {
}

static const struct ext_foreign_toplevel_list_v1_listener list_listener = {
	.toplevel = list_window,
	.finished = list_finished,
};

bool take_global(struct wl_registry *registry, uint32_t name, const char *interface,
		uint32_t version) {
	if (strcmp(interface, ext_output_image_capture_source_manager_v1_interface.name) == 0) {
		screens = wl_registry_bind(registry, name,
			&ext_output_image_capture_source_manager_v1_interface, 1);
	} else if (strcmp(interface,
			ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) == 0) {
		windows = wl_registry_bind(registry, name,
			&ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
	} else if (strcmp(interface, ext_foreign_toplevel_list_v1_interface.name) == 0) {
		list = wl_registry_bind(registry, name, &ext_foreign_toplevel_list_v1_interface, 1);
		ext_foreign_toplevel_list_v1_add_listener(list, &list_listener, NULL);
	} else if (strcmp(interface, ext_image_copy_capture_manager_v1_interface.name) == 0) {
		copier = wl_registry_bind(registry, name, &ext_image_copy_capture_manager_v1_interface, 1);
	} else if (strcmp(interface, zwp_linux_dmabuf_v1_interface.name) == 0 && version >= 4) {
		dmabufs = wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else {
		return false;
	}
	return true;
}

bool take_globals(void) {
	return screens != NULL && copier != NULL && shm != NULL;
}

/* --- The places pictures go to --------------------------------------------------------- */

static void place_free(struct place *place) {
	wl_buffer_destroy(place->buffer);
	if (place->bo != NULL) {
		close(place->picture.fd);
		gbm_bo_destroy(place->bo);
	}
	if (place->map != NULL) {
		munmap(place->map, place->size);
	}
	free(place);
}

/* The encoder is done with it. */
static void place_done(void *data) {
	struct place *place = data;
	if (--place->lent == 0 && place->dropped) {
		place_free(place);
	}
}

static void places_drop(void) {
	for (size_t i = 0; i < places; i++) {
		if (spots[i] != NULL) {
			spots[i]->dropped = true;
			if (spots[i]->lent == 0) {
				place_free(spots[i]);
			}
			spots[i] = NULL;
		}
	}
	taking = latest = NULL;
}

static bool shm_place(struct place *place) {
	int each = wants.shm_format == DRM_FORMAT_RGB888 || wants.shm_format == DRM_FORMAT_BGR888 ? 3 : 4;
	int64_t stride = (int64_t)wants.width * each, size = stride * wants.height;
	int fd = size > 0 && size <= INT32_MAX ? memfd_create("tw-clip", MFD_CLOEXEC) : -1;
	void *map = fd >= 0 && ftruncate(fd, (off_t)size) == 0 ?
		mmap(NULL, (size_t)size, PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED;
	if (map == MAP_FAILED) {
		if (fd >= 0) {
			close(fd);
		}
		return false;
	}
	place->map = map;
	place->size = (size_t)size;
	place->picture = (struct film_picture){.format = wants.shm_format, .stride = (uint32_t)stride,
		.pixels = map, .fd = -1};
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
	/* Wayland has names of its own for two of the formats. */
	uint32_t format = wants.shm_format == DRM_FORMAT_XRGB8888 ? WL_SHM_FORMAT_XRGB8888 :
		wants.shm_format == DRM_FORMAT_ARGB8888 ? WL_SHM_FORMAT_ARGB8888 : wants.shm_format;
	place->buffer = wl_shm_pool_create_buffer(pool, 0, wants.width, wants.height, (int32_t)stride,
		format);
	wl_shm_pool_destroy(pool);
	close(fd);
	return true;
}

/* The kind of picture to ask for: ten bits a colour of a screen in HDR, whose
 * steps would show in eight, else eight, or ten where a screen has only those. */
static const struct kind *kind_best(void) {
	static const uint32_t order[] = {DRM_FORMAT_XRGB2101010, DRM_FORMAT_XBGR2101010,
		DRM_FORMAT_ARGB2101010, DRM_FORMAT_ABGR2101010, DRM_FORMAT_XRGB8888, DRM_FORMAT_XBGR8888,
		DRM_FORMAT_ARGB8888, DRM_FORMAT_ABGR8888};
	for (size_t i = 0; i < 8; i++) {
		uint32_t format = order[white > 0 ? i : (i + 4) % 8];
		for (size_t j = 0; j < wants.kind_count; j++) {
			if (wants.kinds[j].format == format && wants.kinds[j].count > 0) {
				return &wants.kinds[j];
			}
		}
	}
	return NULL;
}

/* Whether an encoder reads pictures laid out so. One plane: the others are an
 * extra for compression. NVIDIA's own compression (bits 23 to 25, see
 * drm_fourcc.h) has none, and its Vulkan driver refuses it. */
static bool readable(uint32_t format, uint64_t modifier) {
	return modifier != DRM_FORMAT_MOD_INVALID && (!plain || modifier == DRM_FORMAT_MOD_LINEAR) &&
		(modifier >> 56 != DRM_FORMAT_MOD_VENDOR_NVIDIA || (modifier >> 23 & 7) == 0) &&
		gbm_device_get_format_modifier_plane_count(gbm, format, modifier) == 1;
}

static bool card_place(struct place *place) {
	const struct kind *kind = kind_best();
	if (kind == NULL || dmabufs == NULL) {
		return false;
	}
	uint64_t modifiers[128];
	unsigned count = 0;
	for (size_t i = 0; i < kind->count && count < 128; i++) {
		if (readable(kind->format, kind->modifiers[i])) {
			modifiers[count++] = kind->modifiers[i];
		}
	}
	uint32_t width = (uint32_t)wants.width, height = (uint32_t)wants.height;
	struct gbm_bo *bo = count > 0 ? gbm_bo_create_with_modifiers2(gbm, width, height,
		kind->format, modifiers, count, GBM_BO_USE_RENDERING) :
		gbm_bo_create(gbm, width, height, kind->format,
			GBM_BO_USE_RENDERING | (plain ? GBM_BO_USE_LINEAR : 0));
	int fd = bo != NULL ? gbm_bo_get_fd(bo) : -1;
	if (fd < 0) {
		if (bo != NULL) {
			gbm_bo_destroy(bo);
		}
		return false;
	}
	place->bo = bo;
	place->picture = (struct film_picture){
		.format = kind->format,
		.stride = gbm_bo_get_stride(bo),
		.offset = gbm_bo_get_offset(bo, 0),
		.fd = fd,
		.modifier = gbm_bo_get_modifier(bo),
		.white = white,
		.done = place_done,
		.data = place,
	};
	struct zwp_linux_buffer_params_v1 *params = zwp_linux_dmabuf_v1_create_params(dmabufs);
	uint64_t modifier = place->picture.modifier;
	zwp_linux_buffer_params_v1_add(params, fd, 0, place->picture.offset, place->picture.stride,
		(uint32_t)(modifier >> 32), (uint32_t)modifier);
	place->buffer = zwp_linux_buffer_params_v1_create_immed(params, wants.width, wants.height,
		kind->format, 0);
	zwp_linux_buffer_params_v1_destroy(params);
	return true;
}

static struct place *place_new(void) {
	struct place *place = calloc(1, sizeof(*place));
	if (place == NULL || !(on_card ? card_place(place) : shm_place(place))) {
		free(place);
		return NULL;
	}
	place->picture.width = wants.width;
	place->picture.height = wants.height;
	return place;
}

/* A place nobody reads, made if there is room for another. */
static struct place *place_get(void) {
	for (size_t i = 0; i < places; i++) {
		if (spots[i] == NULL) {
			spots[i] = place_new();
			say("take: place %zu%s", i + 1, spots[i] == NULL ? " cannot be had" : "");
			return spots[i];
		}
		if (spots[i]->lent == 0 && spots[i] != latest && spots[i] != taking) {
			return spots[i];
		}
	}
	return NULL;
}

/* --- One picture --------------------------------------------------------------------------- */

static void frame_end(void) {
	ext_image_copy_capture_frame_v1_destroy(frame);
	frame = NULL;
}

static void stop(void) {
	if (!stopped) {
		stopped = true;
		app->stopped();
	}
}

static void frame_transform(void *data, struct ext_image_copy_capture_frame_v1 *from,
		uint32_t transform) {
}

static void frame_damage(void *data, struct ext_image_copy_capture_frame_v1 *from,
		int32_t x, int32_t y, int32_t width, int32_t height) {
}

static void frame_presented(void *data, struct ext_image_copy_capture_frame_v1 *from,
		uint32_t high, uint32_t low, uint32_t nanoseconds) {
	frame_time = (int64_t)(((uint64_t)high << 32) | low) * 1000000 + nanoseconds / 1000;
}

static void frame_ready(void *data, struct ext_image_copy_capture_frame_v1 *from) {
	frame_end();
	failures = 0;
	latest = taking;
	taking = NULL;
	latest->lent += on_card;
	app->picture(&latest->picture, frame_time);
}

static void frame_failed(void *data, struct ext_image_copy_capture_frame_v1 *from, uint32_t reason) {
	frame_end();
	taking = NULL;
	if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED) {
		stop();
		return;
	}
	/* Of another size, which was said before; anything else is tried again,
	 * though not for ever. */
	renew = true;
	if (++failures > failures_most) {
		say("take: no picture after %d tries", failures);
		stop();
		return;
	}
	take_next();
}

static const struct ext_image_copy_capture_frame_v1_listener frame_listener = {
	.transform = frame_transform,
	.damage = frame_damage,
	.presentation_time = frame_presented,
	.ready = frame_ready,
	.failed = frame_failed,
};

void take_next(void) {
	if (stopped || frame != NULL) {
		return;
	}
	if (renew) {
		places_drop();
		renew = false;
	}
	taking = place_get();
	if (taking == NULL) {
		/* The card is behind with every one: this picture is left out, and the
		 * caller asks again when the next is due. */
		say("take: no place for a picture");
		return;
	}
	frame = ext_image_copy_capture_session_v1_create_frame(session);
	ext_image_copy_capture_frame_v1_add_listener(frame, &frame_listener, NULL);
	ext_image_copy_capture_frame_v1_attach_buffer(frame, taking->buffer);
	ext_image_copy_capture_frame_v1_damage_buffer(frame, 0, 0, wants.width, wants.height);
	ext_image_copy_capture_frame_v1_capture(frame);
}

bool take_waiting(void) {
	return frame != NULL;
}

const struct film_picture *take_latest(void) {
	if (latest != NULL) {
		latest->lent += on_card;
	}
	return latest != NULL ? &latest->picture : NULL;
}

bool take_blank(struct film_picture *picture) {
	struct place *place = place_get();
	if (place == NULL) {
		return false;
	}
	place->lent += on_card;
	*picture = place->picture;
	return true;
}

/* --- The session ------------------------------------------------------------------------------ */

static void wants_free(struct wants *of) {
	for (size_t i = 0; i < of->kind_count; i++) {
		free(of->kinds[i].modifiers);
	}
	*of = (struct wants){0};
}

static struct wants *next_wants(void) {
	if (!coming_begun) {
		wants_free(&coming);
		coming_begun = true;
	}
	return &coming;
}

static void session_size(void *data, struct ext_image_copy_capture_session_v1 *from,
		uint32_t width, uint32_t height) {
	struct wants *next = next_wants();
	next->width = (int)width;
	next->height = (int)height;
}

static void session_format(void *data, struct ext_image_copy_capture_session_v1 *from,
		uint32_t format) {
	struct wants *next = next_wants();
	format = format == WL_SHM_FORMAT_XRGB8888 ? DRM_FORMAT_XRGB8888 :
		format == WL_SHM_FORMAT_ARGB8888 ? DRM_FORMAT_ARGB8888 : format;
	static const uint32_t formats[] = {DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888,
		DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888, DRM_FORMAT_XRGB2101010, DRM_FORMAT_ARGB2101010,
		DRM_FORMAT_XBGR2101010, DRM_FORMAT_ABGR2101010, DRM_FORMAT_RGB888, DRM_FORMAT_BGR888};
	for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]) && next->shm_format == 0; i++) {
		if (formats[i] == format) {
			next->shm_format = format;
		}
	}
}

static void session_device(void *data, struct ext_image_copy_capture_session_v1 *from,
		struct wl_array *id) {
	struct wants *next = next_wants();
	if (id->size == sizeof(next->device)) {
		memcpy(&next->device, id->data, sizeof(next->device));
	}
}

static void session_kind(void *data, struct ext_image_copy_capture_session_v1 *from,
		uint32_t format, struct wl_array *modifiers) {
	struct wants *next = next_wants();
	uint64_t *copy = next->kind_count < kinds_most ? malloc(modifiers->size + 1) : NULL;
	if (copy != NULL) {
		memcpy(copy, modifiers->data, modifiers->size);
		next->kinds[next->kind_count++] = (struct kind){format, copy,
			modifiers->size / sizeof(uint64_t)};
	}
}

static void session_done(void *data, struct ext_image_copy_capture_session_v1 *from) {
	if (!coming_begun) {
		return;
	}
	coming_begun = false;
	wants_free(&wants);
	wants = coming;
	coming = (struct wants){0};
	known = wants.width > 0 && wants.height > 0;
	renew = true;
	say("take: %dx%d", wants.width, wants.height);
}

static void session_stopped(void *data, struct ext_image_copy_capture_session_v1 *from) {
	stop();
}

static const struct ext_image_copy_capture_session_v1_listener session_listener = {
	.buffer_size = session_size,
	.shm_format = session_format,
	.dmabuf_device = session_device,
	.dmabuf_format = session_kind,
	.done = session_done,
	.stopped = session_stopped,
};

static void begin(const struct take_app *of, uint32_t options) {
	app = of;
	session = ext_image_copy_capture_manager_v1_create_session(copier, source, options);
	ext_image_copy_capture_session_v1_add_listener(session, &session_listener, NULL);
}

bool take_screen(const struct take_app *of, struct wl_output *output, int brightness) {
	white = brightness;
	source = ext_output_image_capture_source_manager_v1_create_source(screens, output);
	begin(of, EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS);
	return true;
}

bool take_window(const struct take_app *of, const char *identifier) {
	for (struct entry *entry = entries; entry != NULL && windows != NULL; entry = entry->next) {
		if (strcmp(entry->identifier, identifier) == 0) {
			source = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(windows,
				entry->handle);
			recorded = entry;
			begin(of, 0);
			return true;
		}
	}
	return false;
}

bool take_closed(void) {
	return recorded != NULL && recorded->closed;
}

bool take_known(int *width, int *height) {
	*width = wants.width;
	*height = wants.height;
	return known;
}

const char *take_device(void) {
	drmDevice *found = NULL;
	if (wants.device == 0 || kind_best() == NULL || dmabufs == NULL ||
			drmGetDeviceFromDevId(wants.device, 0, &found) != 0) {
		return NULL;
	}
	bool renders = (found->available_nodes & 1 << DRM_NODE_RENDER) != 0;
	if (renders) {
		strncpy(device_path, found->nodes[DRM_NODE_RENDER], sizeof(device_path) - 1);
	}
	drmFreeDevice(&found);
	return renders ? device_path : NULL;
}

bool take_into(bool card, bool linear) {
	on_card = card;
	plain = linear;
	renew = false;
	places_drop();
	if (!card) {
		return wants.shm_format != 0;
	}
	if (gbm == NULL) {
		device = open(device_path, O_RDWR | O_CLOEXEC);
		gbm = device >= 0 ? gbm_create_device(device) : NULL;
	}
	return gbm != NULL;
}

void take_end(void) {
	if (frame != NULL) {
		frame_end();
	}
	if (session != NULL) {
		ext_image_copy_capture_session_v1_destroy(session);
		ext_image_capture_source_v1_destroy(source);
		session = NULL;
		source = NULL;
	}
	places_drop();
	wants_free(&wants);
	wants_free(&coming);
	if (gbm != NULL) {
		gbm_device_destroy(gbm);
		gbm = NULL;
	}
	if (device >= 0) {
		close(device);
		device = -1;
	}
	while (entries != NULL) {
		struct entry *entry = entries;
		entries = entry->next;
		ext_foreign_toplevel_handle_v1_destroy(entry->handle);
		free(entry);
	}
}

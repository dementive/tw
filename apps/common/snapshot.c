#include <stdio.h>
#include <wayland-client.h>

#include "snapshot.h"
#include "tw-windows-v1-client-protocol.h"

static void output_geometry(void *data, struct wl_output *output, int32_t x, int32_t y,
		int32_t width, int32_t height, int32_t subpixel, const char *make, const char *model,
		int32_t transform) {
}

static void output_mode(void *data, struct wl_output *output, uint32_t flags,
		int32_t width, int32_t height, int32_t refresh) {
	struct capture_output *of = data;
	if ((flags & WL_OUTPUT_MODE_CURRENT) != 0) {
		of->width = width;
		of->height = height;
	}
}

static void output_done(void *data, struct wl_output *output) {
}

static void output_scale(void *data, struct wl_output *output, int32_t factor) {
}

static void output_name(void *data, struct wl_output *output, const char *name) {
	struct capture_output *of = data;
	snprintf(of->name, sizeof(of->name), "%s", name);
}

static void output_description(void *data, struct wl_output *output, const char *text) {
}

static const struct wl_output_listener output_listener = {
	.geometry = output_geometry,
	.mode = output_mode,
	.done = output_done,
	.scale = output_scale,
	.name = output_name,
	.description = output_description,
};

void capture_bind(struct capture_output *of, struct wl_registry *registry, uint32_t name) {
	of->output = wl_registry_bind(registry, name, &wl_output_interface, 4);
	wl_output_add_listener(of->output, &output_listener, of);
}

static void windows_monitor(void *data, struct tw_windows_v1 *proxy, const char *name,
		uint32_t shown) {
}

static void windows_window(void *data, struct tw_windows_v1 *proxy, uint32_t id,
		const char *monitor, uint32_t workspace, uint32_t flags, const char *app_id,
		const char *title) {
	struct capture_snapshot *snapshot = data;
	snapshot->id = id;
	snapshot->flags = flags;
	snprintf(snapshot->monitor, sizeof(snapshot->monitor), "%s", monitor);
}

static void windows_place(void *data, struct tw_windows_v1 *proxy, uint32_t id,
		int32_t x, int32_t y, int32_t width, int32_t height) {
	struct capture_snapshot *snapshot = data;
	if (id != 0 && id == snapshot->id) {
		snapshot->place(snapshot, (struct plan_box){x, y, width, height});
	}
}

static void windows_identifier(void *data, struct tw_windows_v1 *proxy, uint32_t id, const char *text) {
	struct capture_snapshot *snapshot = data;
	if (id != 0 && id == snapshot->id && snapshot->identifier != NULL) {
		snapshot->identifier(snapshot, text);
	}
}

static void windows_active(void *data, struct tw_windows_v1 *proxy, const char *monitor) {
	struct capture_snapshot *snapshot = data;
	snprintf(snapshot->active, sizeof(snapshot->active), "%s", monitor);
}

static void windows_done(void *data, struct tw_windows_v1 *proxy) {
	struct capture_snapshot *snapshot = data;
	snapshot->done = true;
}

static void windows_levels(void *data, struct tw_windows_v1 *proxy) {
}

struct tw_windows_v1 *snapshot_bind(struct capture_snapshot *snapshot, struct wl_registry *registry,
		uint32_t name, uint32_t version, struct tw_windows_v1_listener *events) {
	events->monitor = windows_monitor;
	events->window = windows_window;
	events->place = windows_place;
	events->identifier = windows_identifier;
	events->done = windows_done;
	events->levels_changed = windows_levels;
	events->active = windows_active;
	struct tw_windows_v1 *windows = wl_registry_bind(registry, name, &tw_windows_v1_interface, version);
	tw_windows_v1_add_listener(windows, events, snapshot);
	return windows;
}

bool snapshot_read(struct capture_snapshot *snapshot, struct wl_display *display, struct tw_windows_v1 *windows) {
	snapshot->id = 0;
	snapshot->active[0] = '\0';
	snapshot->done = false;
	tw_windows_v1_list(windows);
	while (!snapshot->done) {
		if (wl_display_dispatch(display) < 0) {
			return false;
		}
	}
	return true;
}

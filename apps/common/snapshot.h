#ifndef TW_SNAPSHOT_H
#define TW_SNAPSHOT_H

#include <stdbool.h>
#include <stdint.h>
#include "choice.h"

enum { screens_most = 16 };

struct capture_output {
	struct wl_output *output;
	char name[OUTPUT_NAME_MAX + 1];
	int width, height;
};

/* The identifier and placement that follow a window refer to that window. */
struct capture_snapshot {
	uint32_t id, flags;
	char monitor[OUTPUT_NAME_MAX + 1], active[OUTPUT_NAME_MAX + 1];
	bool done;
	void (*place)(const struct capture_snapshot *, struct plan_box);
	void (*identifier)(const struct capture_snapshot *, const char *);
};

struct wl_registry;
struct wl_display;
struct tw_windows_v1;
struct tw_windows_v1_listener;
void capture_bind(struct capture_output *output, struct wl_registry *registry, uint32_t name);
/* Fills the common callbacks in the caller's persistent listener. */
struct tw_windows_v1 *snapshot_bind(struct capture_snapshot *snapshot, struct wl_registry *registry,
	uint32_t name, uint32_t version, struct tw_windows_v1_listener *events);
bool snapshot_read(struct capture_snapshot *snapshot, struct wl_display *display, struct tw_windows_v1 *windows);

#endif

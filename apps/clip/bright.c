#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "bright.h"
#include "color-management-v1-client-protocol.h"

static struct wp_color_manager_v1 *manager;

/* What the manager says it can do is for programs that set colours. */
static void manager_says(void *data, struct wp_color_manager_v1 *from, uint32_t what) {
}

static void manager_done(void *data, struct wp_color_manager_v1 *from) {
}

static const struct wp_color_manager_v1_listener manager_listener = {
	.supported_intent = manager_says,
	.supported_feature = manager_says,
	.supported_tf_named = manager_says,
	.supported_primaries_named = manager_says,
	.done = manager_done,
};

static int white = -1; /* cd/m2; 0: not in HDR; -1: not said yet */
static bool pq;
static int reference;

static void info_done(void *data, struct wp_image_description_info_v1 *from) {
	wp_image_description_info_v1_destroy(from);
	/* 203 is what the standards take white for (ITU-R BT.2408). */
	white = !pq ? 0 : reference > 0 ? reference : 203;
}

static void info_transfer(void *data, struct wp_image_description_info_v1 *from, uint32_t function) {
	pq = function == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ;
}

static void info_icc(void *data, struct wp_image_description_info_v1 *from, int32_t fd,
		uint32_t size) {
	close(fd);
}

static void info_primaries(void *data, struct wp_image_description_info_v1 *from, int32_t rx,
		int32_t ry, int32_t gx, int32_t gy, int32_t bx, int32_t by, int32_t wx, int32_t wy) {
}

static void info_number(void *data, struct wp_image_description_info_v1 *from, uint32_t number) {
}

static void info_luminances(void *data, struct wp_image_description_info_v1 *from, uint32_t least,
		uint32_t most, uint32_t of_white) {
	reference = (int)of_white;
}

static void info_range(void *data, struct wp_image_description_info_v1 *from, uint32_t least,
		uint32_t most) {
}

static const struct wp_image_description_info_v1_listener info_listener = {
	.done = info_done,
	.icc_file = info_icc,
	.primaries = info_primaries,
	.primaries_named = info_number,
	.tf_power = info_number,
	.tf_named = info_transfer,
	.luminances = info_luminances,
	.target_primaries = info_primaries,
	.target_luminance = info_range,
	.target_max_cll = info_number,
	.target_max_fall = info_number,
};

static void description_failed(void *data, struct wp_image_description_v1 *from, uint32_t cause,
		const char *text) {
	wp_image_description_v1_destroy(from);
	white = 0;
}

static void description_ready(void *data, struct wp_image_description_v1 *from, uint32_t identity) {
	pq = false;
	reference = 0;
	wp_image_description_info_v1_add_listener(wp_image_description_v1_get_information(from),
		&info_listener, NULL);
	wp_image_description_v1_destroy(from);
}

static const struct wp_image_description_v1_listener description_listener = {
	.failed = description_failed,
	.ready = description_ready,
};

bool bright_global(struct wl_registry *registry, uint32_t name, const char *interface,
		uint32_t version) {
	if (strcmp(interface, wp_color_manager_v1_interface.name) != 0) {
		return false;
	}
	if (manager != NULL) {
		return true; /* one that appears while it records */
	}
	manager = wl_registry_bind(registry, name, &wp_color_manager_v1_interface, 1);
	wp_color_manager_v1_add_listener(manager, &manager_listener, NULL);
	return true;
}

int bright_screen(struct wl_display *display, struct wl_output *output) {
	if (manager == NULL) {
		return 0;
	}
	struct wp_color_management_output_v1 *colors = wp_color_manager_v1_get_output(manager, output);
	wp_image_description_v1_add_listener(
		wp_color_management_output_v1_get_image_description(colors), &description_listener, NULL);
	while (white < 0 && wl_display_dispatch(display) >= 0) {
	}
	wp_color_management_output_v1_destroy(colors);
	return white > 0 ? white : 0;
}

#include <unistd.h>

#include "white.h"

/* What the manager says it can do is for programs that set colours. */
static void manager_says(void *data, struct wp_color_manager_v1 *from, uint32_t what) {
}

static void manager_done(void *data, struct wp_color_manager_v1 *from) {
}

const struct wp_color_manager_v1_listener white_manager = {
	.supported_intent = manager_says,
	.supported_feature = manager_says,
	.supported_tf_named = manager_says,
	.supported_primaries_named = manager_says,
	.done = manager_done,
};

static void info_done(void *data, struct wp_image_description_info_v1 *from) {
	wp_image_description_info_v1_destroy(from);
	/* 203 is what the standards take white for (ITU-R BT.2408). */
	struct white *white = data;
	white->done(white->data, !white->pq ? 0 : white->reference > 0 ? white->reference : 203);
}

static void info_transfer(void *data, struct wp_image_description_info_v1 *from, uint32_t function) {
	struct white *white = data;
	white->pq = function == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ;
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
	struct white *white = data;
	white->reference = (int)of_white;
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

static void description_failed(void *data, struct wp_image_description_v1 *description,
		uint32_t cause, const char *text) {
	struct white *white = data;
	white->done(white->data, 0);
}

static void description_ready(void *data, struct wp_image_description_v1 *description, uint32_t id) {
	wp_image_description_info_v1_add_listener(wp_image_description_v1_get_information(description),
		&info_listener, data);
}

static void description_ready2(void *data, struct wp_image_description_v1 *description,
		uint32_t high, uint32_t low) {
	description_ready(data, description, low);
}

static const struct wp_image_description_v1_listener description_listener = {
	.failed = description_failed,
	.ready = description_ready,
	.ready2 = description_ready2,
};

struct wp_image_description_v1 *white_read(struct white *white, struct wp_color_manager_v1 *manager,
		struct wl_output *screen, void (*done)(void *, int), void *data) {
	*white = (struct white){.done = done, .data = data};
	struct wp_color_management_output_v1 *output = wp_color_manager_v1_get_output(manager, screen);
	struct wp_image_description_v1 *description = wp_color_management_output_v1_get_image_description(output);
	wp_image_description_v1_add_listener(description, &description_listener, white);
	wp_color_management_output_v1_destroy(output);
	return description;
}

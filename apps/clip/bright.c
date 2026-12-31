#include <string.h>
#include <wayland-client.h>

#include "bright.h"
#include "white.h"

static struct wp_color_manager_v1 *manager;

static int white = -1; /* cd/m2; 0: SDR; -1: not said yet */
static struct white reading;

static void read_done(void *data, int value) {
	white = value;
}

static void description_failed(void *data, struct wp_image_description_v1 *from, uint32_t cause,
		const char *text) {
	wp_image_description_v1_destroy(from);
	white = 0;
}

static void description_ready(void *data, struct wp_image_description_v1 *from, uint32_t identity) {
	white_read(&reading, from, read_done, NULL);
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
	wp_color_manager_v1_add_listener(manager, &white_manager, NULL);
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

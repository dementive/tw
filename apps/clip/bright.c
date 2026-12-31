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
	white = -1;
	struct wp_image_description_v1 *description = white_read(&reading, manager, output, read_done, NULL);
	while (white < 0 && wl_display_dispatch(display) >= 0) {
	}
	wp_image_description_v1_destroy(description);
	return white > 0 ? white : 0;
}

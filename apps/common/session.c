#include <string.h>
#include "session.h"

static struct ext_output_image_capture_source_manager_v1 *sources;
static struct ext_image_copy_capture_manager_v1 *copier;

bool capture_global(struct wl_registry *registry, uint32_t name, const char *interface) {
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

bool capture_globals(void) {
	return sources != NULL && copier != NULL;
}

void capture_begin(struct capture *capture, struct wl_output *output, uint32_t options,
		const struct ext_image_copy_capture_session_v1_listener *listener, void *data) {
	if (output != NULL) {
		capture->source = ext_output_image_capture_source_manager_v1_create_source(sources, output);
	}
	capture->session = ext_image_copy_capture_manager_v1_create_session(copier, capture->source, options);
	ext_image_copy_capture_session_v1_add_listener(capture->session, listener, data);
}

void capture_frame(struct capture *capture, struct wl_buffer *buffer, int width, int height,
		const struct ext_image_copy_capture_frame_v1_listener *listener, void *data) {
	capture->frame = ext_image_copy_capture_session_v1_create_frame(capture->session);
	ext_image_copy_capture_frame_v1_add_listener(capture->frame, listener, data);
	ext_image_copy_capture_frame_v1_attach_buffer(capture->frame, buffer);
	ext_image_copy_capture_frame_v1_damage_buffer(capture->frame, 0, 0, width, height);
	ext_image_copy_capture_frame_v1_capture(capture->frame);
}

void capture_end(struct capture *capture, bool keep_session) {
	if (capture->frame != NULL) {
		ext_image_copy_capture_frame_v1_destroy(capture->frame);
		capture->frame = NULL;
	}
	if (capture->session != NULL && !keep_session) {
		ext_image_copy_capture_session_v1_destroy(capture->session);
		ext_image_capture_source_v1_destroy(capture->source);
		capture->session = NULL;
		capture->source = NULL;
	}
}

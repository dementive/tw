/* The Wayland objects for one capture. The caller owns the buffers. */
#ifndef TW_CAPTURE_SESSION_H
#define TW_CAPTURE_SESSION_H

#include <stdbool.h>
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

struct capture {
	struct ext_image_capture_source_v1 *source;
	struct ext_image_copy_capture_session_v1 *session;
	struct ext_image_copy_capture_frame_v1 *frame;
};

bool capture_global(struct wl_registry *registry, uint32_t name, const char *interface);
bool capture_globals(void);
/* For a window the caller supplies capture->source and passes NULL for output. */
void capture_begin(struct capture *capture, struct wl_output *output, uint32_t options,
	const struct ext_image_copy_capture_session_v1_listener *listener, void *data);
void capture_frame(struct capture *capture, struct wl_buffer *buffer, int width, int height,
	const struct ext_image_copy_capture_frame_v1_listener *listener, void *data);
void capture_end(struct capture *capture, bool keep_session);

#endif

/* The screens' pictures, through ext-image-copy-capture: a screen's own pixels
 * in shared memory, without the pointer. */
#ifndef TW_SHOT_GRAB_H
#define TW_SHOT_GRAB_H

#include <stdbool.h>
#include <stdint.h>

#include "pick.h"

struct ext_image_capture_source_v1;
struct ext_image_copy_capture_session_v1;
struct wl_buffer;
struct wl_output;
struct wl_registry;
struct wl_shm;

/* All zero is one not begun. */
struct grab {
	struct wl_buffer *buffer; /* the picture, which may be shown as it is */
	const unsigned char *pixels;
	int width, height;
	enum pick_format format;
	uint32_t shm_format;
	bool ready, failed;

	bool format_known;
	struct ext_image_capture_source_v1 *source;
	struct ext_image_copy_capture_session_v1 *session;
};

/* To be called with every global. True if it was one of these. */
bool grab_global(struct wl_registry *registry, uint32_t name, const char *interface,
	uint32_t version);
bool grab_globals(void);
/* Asks for the picture of a screen: `ready` or `failed` is set once it is
 * there. */
void grab_begin(struct grab *grab, struct wl_output *output, struct wl_shm *shm);

#endif

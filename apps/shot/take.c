#include <stdio.h>
#include <stdlib.h>
#include <wayland-client.h>

#include "config.h"
#include "copy.h"
#include "encode.h"
#include "save.h"
#include "say.h"
#include "seat.h"
#include "take.h"

struct part {
	const struct grab *grab;
	struct pick_box box;
};

static void part_row(uint32_t *out, int y, void *data) {
	const struct part *part = data;
	const struct grab *grab = part->grab;
	size_t each = pick_format_bytes(grab->format);
	pick_row(out, grab->pixels + ((size_t)(part->box.y + y) * (size_t)grab->width +
		(size_t)part->box.x) * each, grab->format, part->box.width);
}

bool take(const struct screen *screen, struct pick_box box) {
	struct part part = {&screen->grab, box};
	size_t size = 0;
	unsigned char *png = png_encode(part_row, &part, box.width, box.height, compression, &size);
	if (png == NULL) {
		fail("out of memory");
	}
	say("%dx%d at %d,%d of %s, %zu bytes", box.width, box.height, box.x, box.y, screen->monitor.name, size);
	/* On the clipboard first: writing to the disk may take longer. */
	bool copied = copy_offer(seat_get(), "image/png", png, size);
	wl_display_flush(display);
	char *path = save_picture(png, size, ".png");
	if (path != NULL) {
		printf("%s\n", path);
		fflush(stdout);
	}
	copied = copied && copy_leave(display, copy_ms);
	if (!copied) {
		fprintf(stderr, "tw-shot: it could not be left on the clipboard\n");
	}
	bool both = path != NULL && copied;
	free(png);
	free(path);
	return both;
}

/*
 * tw-shot: a picture of the screen, saved and on the clipboard.
 *
 *   tw-shot screen   the screen that has the focus
 *   tw-shot window   the window that has the focus, as the screen shows it
 *   tw-shot region   a part of a screen drawn with the mouse, or the window
 *                    that is clicked; Return takes the whole screen, Escape
 *                    or a right click none. Started again, it closes.
 *   tw-shot choose   the same choice, and no picture: says on stdout what it
 *                    was, for another program (tw-clip):
 *                      region <output> <x> <y> <width> <height>
 *                      window <id> <output> <x> <y> <width> <height>
 *                    in the output's own pixels, the id being tw_windows_v1's.
 *
 * and with the editor, which is a program of its own (tw-shot-edit, edit.c)
 * so that these four load no font:
 *
 *   tw-shot pick     choose, change what was chosen, and edit it, save it or
 *                    scroll through it
 *   tw-shot scroll   all of the window that has the focus, scrolled through
 *   tw-shot edit <file.png>
 *
 * -d says what it does on stderr. It saves a PNG in the pictures folder,
 * says its name on stdout, and ends with 0 only if a picture was taken and
 * saved, so that tw's key says so (src/config.h).
 *
 * For a region the screens are taken first and shown on top of themselves:
 * what is chosen is what was there when the key was pressed, and a menu that
 * closes meanwhile is in the picture. Nothing is drawn: each screen's picture
 * is the very memory it was captured in, and what covers the rest of it are
 * single pixels the compositor stretches.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "choose.h"
#include "config.h"
#include "copy.h"
#include "encode.h"
#include "once.h"
#include "save.h"
#include "say.h"
#include "screens.h"
#include "seat.h"

enum {
	copy_ms = 5000,
};

static const struct seat_app no_input = {0}; /* the seat for its clipboard only */

static void part_row(uint32_t *out, int y, void *data) {
	const struct choice *part = data;
	const struct grab *grab = &part->screen->grab;
	size_t each = pick_format_bytes(grab->format);
	pick_row(out, grab->pixels + ((size_t)(part->box.y + y) * (size_t)grab->width +
		(size_t)part->box.x) * each, grab->format, part->box.width);
}

/* The editor beside this program, or where the PATH has it. */
static int editor_run(char *argv[]) {
	char path[4096];
	ssize_t length = readlink("/proc/self/exe", path, sizeof(path) - 16);
	if (length > 0) {
		path[length] = '\0';
		strcat(path, "-edit");
		execv(path, argv);
	}
	execvp("tw-shot-edit", argv);
	fprintf(stderr, "tw-shot: cannot start tw-shot-edit: %s\n", strerror(errno));
	return 1;
}

int main(int argc, char *argv[]) {
	int first = argc > 1 && strcmp(argv[1], "-d") == 0 ? 2 : 1;
	verbose = first == 2;
	const char *what = argc > first ? argv[first] : "";
	if (strcmp(what, "pick") == 0 || strcmp(what, "scroll") == 0 || strcmp(what, "edit") == 0) {
		return editor_run(argv);
	}
	bool region = strcmp(what, "region") == 0, window = strcmp(what, "window") == 0;
	bool only_say = strcmp(what, "choose") == 0;
	if (argc != first + 1 || (!region && !window && !only_say && strcmp(what, "screen") != 0)) {
		fprintf(stderr, "usage: tw-shot [-d] screen|window|region|choose|pick|scroll\n"
			"       tw-shot [-d] edit <file.png>\n");
		return 1;
	}
	region = region || only_say;
	if (region && !only_one("tw-shot")) {
		return 1;
	}
	signal(SIGPIPE, SIG_IGN); /* a program that stops reading what is pasted */
	screens_connect(region ? &choose_seat : &no_input, region ? &choose_keys : NULL);
	screens_windows();

	struct choice part = {.end = CHOOSE_TAKE, .screen = screens_active()};
	if (window) {
		struct screen *screen;
		const struct pick_window *focused = screens_focused(&screen);
		if (focused == NULL) {
			fail("no window has the focus");
		}
		part.screen = screen;
		part.box = focused->box;
	}
	screens_capture(region ? NULL : part.screen);
	if (region) {
		part = choose(false);
		if (part.end == CHOOSE_NONE) {
			say("cancelled");
			return 1;
		}
		only_one_done(); /* the next may be chosen while this one is written */
	} else if (!window) {
		part.box = (struct pick_box){0, 0, part.screen->grab.width, part.screen->grab.height};
	}
	part.box = pick_clip(part.box, part.screen->grab.width, part.screen->grab.height);
	if (part.box.width == 0) {
		fail("the window is not on the screen");
	}
	if (only_say) {
		wl_display_roundtrip(display); /* the screen is itself again by the time it is said */
		if (part.window != 0) {
			printf("window %u ", part.window);
		} else {
			printf("region ");
		}
		printf("%s %d %d %d %d\n", part.screen->name, part.box.x, part.box.y, part.box.width,
			part.box.height);
		return fflush(stdout) == 0 ? 0 : 1;
	}
	wl_display_flush(display);

	size_t size = 0;
	unsigned char *png = png_encode(part_row, &part, part.box.width, part.box.height, compression,
		&size);
	if (png == NULL) {
		fail("out of memory");
	}
	say("%dx%d at %d,%d of %s, %zu bytes", part.box.width, part.box.height, part.box.x, part.box.y,
		part.screen->name, size);
	/* On the clipboard first: writing to the disk may take longer. */
	bool copied = copy_offer(seat_get(), "image/png", png, size);
	wl_display_flush(display);
	char *path = save_picture(png, size, ".png");
	if (path != NULL) {
		printf("%s\n", path);
		fflush(stdout);
	}
	if (!copied || !copy_leave(display, copy_ms)) {
		fprintf(stderr, "tw-shot: it could not be left on the clipboard\n");
	}
	free(png);
	int status = path != NULL ? 0 : 1;
	free(path);
	return status;
}

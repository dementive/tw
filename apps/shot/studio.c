/*
 * tw-shot-edit: the part of tw-shot that has words in it, started by it.
 *
 *   tw-shot-edit pick     every screen is shown as it was; a part of one is
 *                         drawn, or a window clicked, and can still be changed.
 *                         Then Return edits it, Space saves and copies it, S
 *                         scrolls through it.
 *   tw-shot-edit scroll   scrolls through the window that has the focus
 *   tw-shot-edit edit <file.png>
 *
 * Ends with 0 only if a picture was saved and copied and the window is gone, so
 * that tw's key says so (src/config.h).
 *
 * Choosing holds the pictures of all the screens, and the editor only the one
 * that was chosen: it is this program started again, handed its picture's
 * memory (--picture), and all the rest is gone.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>
#include <wayland-client.h>

#include "choose.h"
#include "config.h"
#include "edit.h"
#include "hud.h"
#include "image.h"
#include "once.h"
#include "say.h"
#include "screens.h"
#include "scroll.h"
#include "take.h"

/* A picture in memory that can be handed on. */
struct held {
	int fd, stride, height; /* pixels of `format`, `stride` to a row */
	int white;              /* of a screen in HDR (pick_white()) */
	enum pick_format format;
	struct pick_box part;
	bool only_here;
	const char *said;
};

/* This program again, with the picture and nothing else. */
static _Noreturn void editor_start(const struct held *held) {
	char fd[16], stride[16], height[16], format[16], x[16], y[16], width[16], rows[16];
	char white[16];
	snprintf(fd, sizeof(fd), "%d", held->fd);
	snprintf(stride, sizeof(stride), "%d", held->stride);
	snprintf(height, sizeof(height), "%d", held->height);
	snprintf(format, sizeof(format), "%d", (int)held->format);
	snprintf(x, sizeof(x), "%d", held->part.x);
	snprintf(y, sizeof(y), "%d", held->part.y);
	snprintf(width, sizeof(width), "%d", held->part.width);
	snprintf(rows, sizeof(rows), "%d", held->part.height);
	snprintf(white, sizeof(white), "%d", held->white);
	fcntl(held->fd, F_SETFD, 0);
	const char *argv[] = {"tw-shot-edit", verbose ? "-d" : "-q", "--picture", fd, stride, height,
		format, x, y, width, rows, white, held->only_here ? "only" : "again", held->said, NULL};
	execv("/proc/self/exe", (char *const *)argv);
	fprintf(stderr, "tw-shot: cannot start the editor: %s\n", strerror(errno));
	exit(1);
}

/* Opens what editor_start() handed over. */
static int editor_open(int count, char *argv[]) {
	if (count < 10) {
		return 1;
	}
	int numbers[9];
	for (int i = 0; i < 9; i++) {
		numbers[i] = (int)strtol(argv[i], NULL, 10);
	}
	int fd = numbers[0], stride = numbers[1], height = numbers[2];
	enum pick_format from = (enum pick_format)numbers[3];
	struct pick_box part = {numbers[4], numbers[5], numbers[6], numbers[7]};
	pick_white(numbers[8]);
	size_t each = pick_format_bytes(from), size = (size_t)stride * (size_t)height * each;
	unsigned char *whole = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
	close(fd);
	if (whole == MAP_FAILED) {
		fprintf(stderr, "tw-shot: the picture is not there\n");
		return 1;
	}
	unsigned char *first = whole + ((size_t)part.y * (size_t)stride + (size_t)part.x) * each;
	struct edit_picture picture = {
		.pixels = (const uint32_t *)(void *)first,
		.stride = stride,
		.width = part.width,
		.height = part.height,
		.only_here = strcmp(argv[9], "only") == 0,
		.said = count > 10 ? argv[10] : NULL,
	};
	uint32_t *copy = NULL;
	/* A small part of a screen is not worth holding all of it for. */
	if (from != PICK_XRGB8888 || (size_t)part.width * (size_t)part.height * 2 <
			(size_t)stride * (size_t)height) {
		copy = malloc((size_t)part.width * (size_t)part.height * sizeof(*copy));
		if (copy == NULL) {
			fprintf(stderr, "tw-shot: out of memory\n");
			return 1;
		}
		for (int y = 0; y < part.height; y++) {
			pick_row(copy + (size_t)y * (size_t)part.width, first + (size_t)y * (size_t)stride * each,
				from, part.width);
		}
		munmap(whole, size);
		whole = NULL;
		picture.pixels = copy;
		picture.stride = part.width;
	}
	bool done = edit_run(&picture);
	free(copy);
	if (whole != NULL) {
		munmap(whole, size);
	}
	return done ? 0 : 1;
}

static int file_open(const char *path) {
	struct image *image = image_load_within(path, scroll_pixels);
	if (image == NULL) {
		fprintf(stderr, "tw-shot: %s is no PNG that can be read\n", path);
		return 1;
	}
	/* What was clear is white, as on paper. */
	for (size_t i = 0; i < (size_t)image->width * (size_t)image->height; i++) {
		uint32_t pixel = image->pixels[i], alpha = pixel >> 24, out = 0;
		for (int shift = 0; shift < 24 && alpha < 255; shift += 8) {
			out |= ((pixel >> shift & 0xff) * alpha + 255 * (255 - alpha)) / 255 << shift;
		}
		image->pixels[i] = alpha < 255 ? out : pixel;
	}
	const struct edit_picture picture = {.pixels = image->pixels, .stride = image->width,
		.width = image->width, .height = image->height};
	bool done = edit_run(&picture);
	image_free(image);
	return done ? 0 : 1;
}

static _Noreturn void scroll_on(struct screen *screen, uint32_t window, struct pick_box box, int x,
		int y, bool from_here) {
	struct scrolled scrolled;
	if (!scroll_take(screen, window, box, x, y, from_here, &scrolled)) {
		fail("the window went before there was a picture of it");
	}
	only_one_done();
	editor_start(&(struct held){.fd = scrolled.fd, .stride = scrolled.stride,
		.height = scrolled.height, .format = PICK_XRGB8888,
		.part = {0, 0, scrolled.width, scrolled.height}, .only_here = true,
		.said = scrolled.said});
}

int main(int argc, char *argv[]) {
	int first = argc > 1 && (strcmp(argv[1], "-d") == 0 || strcmp(argv[1], "-q") == 0) ? 2 : 1;
	verbose = first == 2 && strcmp(argv[1], "-d") == 0;
	const char *what = argc > first ? argv[first] : "";
	prctl(PR_SET_NAME, "tw-shot-edit"); /* started as /proc/self/exe it is called "exe" */
	signal(SIGPIPE, SIG_IGN); /* a program that stops reading what is pasted */
	if (strcmp(what, "--picture") == 0) {
		return editor_open(argc - first - 1, argv + first + 1);
	}
	if (strcmp(what, "edit") == 0 && argc == first + 2) {
		return file_open(argv[first + 1]);
	}
	bool pick = strcmp(what, "pick") == 0;
	if ((!pick && strcmp(what, "scroll") != 0) || argc != first + 1) {
		fprintf(stderr, "usage: tw-shot pick|scroll\n       tw-shot edit <file.png>\n");
		return 1;
	}
	if (!only_one("tw-shot")) {
		return 1;
	}
	hud_open();
	screens_connect(&choose_seat, &choose_keys);
	screens_windows();
	if (!pick) {
		struct screen *screen;
		const struct pick_window *focused = screens_focused(&screen);
		if (focused == NULL) {
			fail("no window has the focus");
		}
		scroll_on(screen, focused->id, focused->box, -1, -1, false);
	}
	screens_capture(NULL);
	struct choice choice = choose(true);
	if (choice.end == CHOOSE_NONE) {
		wl_display_flush(display);
		only_one_done(); /* the key chooses again as soon as this is said */
		say("cancelled");
		return 1;
	}
	if (choice.end == CHOOSE_SCROLL) {
		scroll_on(choice.screen, choice.window, choice.box, choice.x, choice.y, choice.from_here);
	}
	only_one_done(); /* the next may be chosen while this one is written */
	wl_display_flush(display);
	if (choice.end == CHOOSE_TAKE) {
		return take(choice.screen, choice.box) ? 0 : 1;
	}
	wl_display_roundtrip(display);
	const struct grab *grab = &choice.screen->grab;
	editor_start(&(struct held){.fd = grab->fd, .stride = grab->width, .height = grab->height,
		.format = grab->format, .white = grab->white, .part = choice.box});
}

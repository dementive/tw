#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "choose.h"
#include "config.h"
#include "say.h"
#include "scroll.h"
#include "seat.h"
#include "stitch.h"
#include "veil.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

enum {
	quiet_ms = 100,     /* nothing moved for so long: it has come to rest */
	start_ms = 350,     /* a program may take this long to begin */
	longest_ms = 1500,  /* and a video never comes to rest */
	still = 2,          /* thousandths of the picture that may change at rest: a caret */
	few = 60,           /* and with something small playing in it */
	rewind_seconds = 20,
	tries = 3,          /* to begin, with a page that was still moving */
	notches_most = 24,
	notch = 15,         /* of a wheel, in the pointer's own pixels */
	finer = 8,          /* parts of a logical pixel the pointer is placed to */
};

static struct screen *on;
static struct pick_box region;  /* in the screen's pixels */
static struct veil *cover;
static struct zwlr_virtual_pointer_v1 *mouse;
static int mouse_x, mouse_y;    /* where on the screen, logical */
static uint32_t *now;           /* the region, as last seen */
static struct sight seen, before;
static volatile sig_atomic_t stopped;
static bool failed;
static char word[96];
static double fine; /* a touchpad's way in place of a notch, in logical pixels; 0: the wheel */

static void stop(void) {
	stopped = 1;
}

static void stop_signal(int number) {
	stopped = 1;
}

static int64_t now_ms(void) {
	struct timespec at;
	clock_gettime(CLOCK_MONOTONIC, &at);
	return (int64_t)at.tv_sec * 1000 + at.tv_nsec / 1000000;
}

/* The shade is a pixel away from what is taken: at a scale of 1.25 its edge is
 * between two. */
static void look(struct veil *veil, struct veil_look *look) {
	if (veil != cover) {
		look->box = (struct pick_box){0, 0, veil_width(veil), veil_height(veil)};
		return;
	}
	struct pick_box box = veil_to_logical(veil, region);
	look->box = pick_clip((struct pick_box){box.x - 1, box.y - 1, box.width + 2, box.height + 2},
		veil_width(veil), veil_height(veil));
	look->line = true;
	snprintf(look->word, sizeof(look->word), "%s", word);
}

/* --- The mouse ---------------------------------------------------------------- */

/* Places are among all the screens together. */
static void mouse_put(int x, int y) {
	int left = INT32_MAX, top = INT32_MAX, right = INT32_MIN, bottom = INT32_MIN;
	for (size_t i = 0; i < screen_count; i++) {
		struct pick_box place = screens[i]->place;
		left = place.x < left ? place.x : left;
		top = place.y < top ? place.y : top;
		right = place.x + place.width > right ? place.x + place.width : right;
		bottom = place.y + place.height > bottom ? place.y + place.height : bottom;
	}
	if (right <= left || bottom <= top) {
		return;
	}
	zwlr_virtual_pointer_v1_motion_absolute(mouse, (uint32_t)now_ms(),
		(uint32_t)((on->place.x + x - left) * finer + finer / 2),
		(uint32_t)((on->place.y + y - top) * finer + finer / 2),
		(uint32_t)(right - left) * finer, (uint32_t)(bottom - top) * finer);
	zwlr_virtual_pointer_v1_frame(mouse);
}

/* Out of the window: what lights up under it would be in every picture. */
static void mouse_aside(void) {
	mouse_put(veil_width(cover) - 1, veil_height(cover) - 1);
}

/* Turns the wheel, down for more than 0. */
static void wheel(int notches) {
	mouse_put(mouse_x, mouse_y);
	int way = notches < 0 ? -1 : 1;
	if (fine > 0) {
		zwlr_virtual_pointer_v1_axis_source(mouse, WL_POINTER_AXIS_SOURCE_FINGER);
		zwlr_virtual_pointer_v1_axis(mouse, (uint32_t)now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL,
			wl_fixed_from_double(fine * notches));
		zwlr_virtual_pointer_v1_frame(mouse);
		/* And nothing of the fingers lifting: the page would glide on. */
		mouse_aside();
		return;
	}
	for (int i = 0; i != notches; i += way) {
		zwlr_virtual_pointer_v1_axis_source(mouse, WL_POINTER_AXIS_SOURCE_WHEEL);
		zwlr_virtual_pointer_v1_axis_discrete(mouse, (uint32_t)now_ms(),
			WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(notch * way), way);
		zwlr_virtual_pointer_v1_frame(mouse);
	}
	mouse_aside();
}

/* --- What is seen ------------------------------------------------------------- */

/* Takes in the screen's picture, if there is a new one, and asks for the next.
 * How much of the region changed, in thousandths; -1 if nothing new came. */
static int look_at(void) {
	struct grab *grab = &on->grab;
	if (grab->failed || screen_lost || veil_closed) {
		failed = true;
		return -1;
	}
	if (!grab->ready) {
		return -1;
	}
	size_t each = pick_format_bytes(grab->format);
	for (int y = 0; y < region.height; y++) {
		pick_row(now + (size_t)y * (size_t)region.width, grab->pixels + ((size_t)(region.y + y) *
			(size_t)grab->width + (size_t)region.x) * each, grab->format, region.width);
	}
	grab_next(grab);
	struct sight last = seen;
	seen = before;
	before = last;
	bool first = before.cells == NULL;
	if (!sight_take(&seen, now, region.width, region.height)) {
		fail("out of memory");
	}
	return first ? 1000 : sight_changed(&before, &seen, region.width, region.height);
}

/* Waits until what the wheel did has come to rest. */
static void settle(int begin_ms) {
	int64_t begin = now_ms(), moved_at = 0;
	for (;;) {
		int64_t at = now_ms();
		int64_t until = moved_at != 0 ? moved_at + quiet_ms : begin + begin_ms;
		if (at >= until || at >= begin + longest_ms || failed) {
			return;
		}
		screens_wait((int)(until - at));
		if (look_at() > still) {
			moved_at = now_ms();
		}
	}
}

/* The window is where it was, and nothing has been locked. */
static bool still_there(uint32_t window) {
	screens_windows();
	if (screens_locked()) {
		return false;
	}
	for (size_t i = 0; window != 0 && i < on->window_count; i++) {
		if (on->windows[i].id == window) {
			struct pick_box box = pick_clip(on->windows[i].box, on->grab.width, on->grab.height);
			return box.x <= region.x && box.y <= region.y &&
				box.x + box.width >= region.x + region.width &&
				box.y + box.height >= region.y + region.height;
		}
	}
	return window == 0;
}

/* Where a notch of the wheel is most of the window or more, a touchpad goes a
 * part of that. By fours it is whole pixels at a scale of quarters too. */
static void go_fine(void) {
	int by = (int)(region.height * (double)veil_height(cover) / on->grab.height * 0.23) / 4 * 4;
	fine = by > 4 ? by : 4;
	say("in steps of %.0f", fine);
}

/* --- The way through ----------------------------------------------------------- */

/* Up to the top. A key ends that, and not the capture. True if it was reached. */
static bool rewind_all(uint32_t window) {
	int64_t end = now_ms() + rewind_seconds * 1000;
	size_t cells = (size_t)((region.width + 7) / 8) * (size_t)region.height;
	struct sight was = {malloc(cells * sizeof(uint32_t))};
	if (was.cells == NULL) {
		return false;
	}
	bool reached = false;
	snprintf(word, sizeof(word), "Going to the top. A key starts from here.");
	veil_update(cover);
	int nearly = 0, unmoved = 0;
	for (int notches = 30; now_ms() < end && !stopped && !failed && still_there(window);) {
		memcpy(was.cells, seen.cells, cells * sizeof(uint32_t));
		wheel(-notches);
		/* Nothing once may be a program busy with the last: it is asked again,
		 * and given longer. */
		settle(unmoved == 0 ? start_ms : start_ms * 2);
		int changed = sight_changed(&was, &seen, region.width, region.height);
		say("up %d, %d/1000 changed", notches, changed);
		nearly = changed <= few ? nearly + 1 : 0;
		unmoved = changed <= still ? unmoved + 1 : 0;
		if (unmoved == 2 || nearly == 3) {
			reached = true;
			break;
		}
		notches = notches < 300 ? notches * 2 : notches;
	}
	sight_free(&was);
	stopped = 0;
	return reached;
}

static const char not_together[] = "The pictures did not fit together: this is the first";

static const char *go_through(struct stitch *stitch, uint32_t window) {
	int64_t begin = now_ms();
	int moved = 0, turned = 1, full = 1, steps = 0, same = 0, lost = 0, back = 0;
	double each = 0; /* pixels to a notch */
	if (stitch_add(stitch, now, 0, &moved) != STITCH_MOVED) {
		return "There was not enough memory";
	}
	while (!stopped) {
		snprintf(word, sizeof(word), "Scrolling: %d px. Any key stops.", stitch_rows(stitch));
		veil_update(cover);
		if (now_ms() - begin > scroll_seconds * 1000L) {
			return "It took too long, and was stopped here";
		}
		if (lost == 0) {
			wheel(turned);
		}
		settle(lost != 0 ? quiet_ms * 2 : same != 0 ? start_ms * 2 : start_ms);
		if (failed || !still_there(window)) {
			return "The window went or moved, and it was stopped there";
		}
		enum stitch_result result = stitch_add(stitch, now, (int)(each * turned + 0.5), &moved);
		say("down %d: %s, %d", turned, result == STITCH_MOVED ? "moved" : result == STITCH_SAME ?
			"same" : result == STITCH_LOST ? "lost" : "full", moved);
		if (result == STITCH_FULL) {
			return "It is longer than a picture may be, and was stopped here";
		}
		if (result == STITCH_SAME) {
			lost = 0;
			if (++same == 2) {
				return stitch_rows(stitch) == region.height ? "This did not scroll" : NULL;
			}
			continue;
		}
		same = 0;
		if (result == STITCH_MOVED) {
			lost = back = 0;
			if (fine == 0 && turned == 1 && moved * 2 > region.height) {
				go_fine();
				each = 0;
				continue;
			}
			/* The last stretch of a page says nothing of the wheel. */
			if (each == 0 || moved * 5 >= each * turned * 4) {
				each = (double)moved / turned;
				/* Less than half of it: each place is then to be seen with
				 * another part of the page, and what stands still is told. */
				double most = region.height * 0.48 / each;
				full = most < 1 ? 1 : most > notches_most ? notches_most : (int)most;
			}
			/* Not always as far: two places always compared with each other
			 * do not tell which of them stands still. */
			turned = ++steps % 3 == 0 && full > 1 ? full - 1 : full;
			continue;
		}
		/* It may be moving still, or have something on it that is loading. Else
		 * it went too far to be placed: back, and a shorter way. */
		if (++lost < 3) {
			continue;
		}
		if (++back == 3 || (turned == 1 && fine > 0)) {
			break;
		}
		wheel(-turned);
		settle(start_ms);
		enum stitch_result home = stitch_add(stitch, now, 0, &moved);
		say("back %d: %d", turned, home);
		if (home != STITCH_SAME && home != STITCH_MOVED) {
			break;
		}
		if (turned == 1) {
			go_fine();
			each = 0;
		}
		turned = turned / 2 > 1 ? turned / 2 : 1;
		lost = 0;
	}
	return stopped ? "Stopped here" : stitch_rows(stitch) == region.height ? not_together :
		"From here on the pictures did not fit together";
}

bool scroll_take(struct screen *screen, uint32_t window, struct pick_box box, int x, int y,
		bool from_here, struct scrolled *out) {
	on = screen;
	region = box;
	if (virtual_pointers == NULL || screen->place.width == 0) {
		fail("the compositor has no wheel to turn");
	}
	/* The pictures there were are of no more use. */
	for (size_t i = 0; i < screen_count; i++) {
		grab_drop(&screens[i]->grab);
	}
	screen->grab.going_on = true;
	screens_capture(screen);
	region = pick_clip(region, screen->grab.width, screen->grab.height);
	now = malloc((size_t)region.width * (size_t)region.height * sizeof(*now));
	if (region.width == 0 || now == NULL) {
		fail(now == NULL ? "out of memory" : "the window is not on the screen");
	}
	choose_pressed = stop;
	signal(SIGTERM, stop_signal); /* the key that started it, once more */

	/* Every screen is covered with nothing for a moment: whichever has the
	 * mouse says where it is, for it to be put back there. */
	veil_closed = false;
	struct veil *veils[screens_most];
	struct screen *had = screen;
	int had_x = x, had_y = y;
	for (size_t i = 0; i < screen_count; i++) {
		veils[i] = x < 0 || screens[i] == screen ? veil_open(screens[i], true, look) : NULL;
		cover = screens[i] == screen ? veils[i] : cover;
	}
	if (cover == NULL) {
		fail("the compositor lacks something needed to scroll through a window");
	}
	int64_t limit = now_ms() + 1000;
	while (!veil_shown(cover) && !veil_closed && now_ms() < limit) {
		screens_wait(100);
	}
	mouse = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(virtual_pointers, seat_get());
	if (x < 0) {
		/* tw looks for what is under the mouse when it moves: by nothing. */
		zwlr_virtual_pointer_v1_motion(mouse, (uint32_t)now_ms(), 0, 0);
		zwlr_virtual_pointer_v1_frame(mouse);
	}
	wl_display_roundtrip(display);
	wl_display_roundtrip(display);
	for (size_t i = 0; i < screen_count; i++) {
		if (x < 0 && veils[i] != NULL &&
				choose_pointer(veil_surface(veils[i]), &had_x, &had_y)) {
			had = screens[i];
			say("the mouse is at %d,%d of %s", had_x, had_y, had->name);
		}
		if (veils[i] != cover) {
			veil_close(veils[i]);
		}
	}
	veil_through(cover);
	struct pick_box inside = veil_to_logical(cover, region);
	bool within = had == screen && had_x >= inside.x && had_y >= inside.y &&
		had_x < inside.x + inside.width && had_y < inside.y + inside.height;
	mouse_x = within ? had_x : inside.x + inside.width / 2;
	mouse_y = within ? had_y : inside.y + inside.height / 2;
	mouse_aside();

	failed = false;
	settle(start_ms); /* the shade, the pointer's coming, the keyboard's going */
	while (seen.cells == NULL && !failed) {
		screens_wait(-1);
		look_at();
	}
	long rows = scroll_pixels / region.width;
	bool taken = false;
	for (int i = 0; i < tries; i++) {
		fine = 0;
		if (!from_here && !failed) {
			/* Where it was given up is where it begins, also the next time. */
			from_here = !rewind_all(window);
		}
		struct stitch *stitch = failed || !still_there(window) ? NULL :
			stitch_new(region.width, region.height, rows < scroll_rows ? (int)rows : scroll_rows);
		if (stitch == NULL) {
			break;
		}
		if (taken) {
			close(out->fd);
		}
		out->said = go_through(stitch, window);
		out->stride = region.width;
		out->fd = stitch_finish(stitch, &out->width, &out->height);
		taken = out->fd >= 0;
		say("scrolled through %dx%d%s%s", out->width, out->height, out->said != NULL ? ": " : "",
			out->said != NULL ? out->said : "");
		if (out->said != not_together) {
			break;
		}
	}

	if (had_x >= 0) {
		on = had;
		mouse_put(had_x, had_y);
	}
	zwlr_virtual_pointer_v1_destroy(mouse);
	veil_close(cover);
	cover = NULL;
	wl_display_roundtrip(display);
	grab_drop(&screen->grab);
	sight_free(&seen);
	sight_free(&before);
	free(now);
	now = NULL;
	choose_pressed = NULL;
	signal(SIGTERM, SIG_DFL);
	return taken;
}

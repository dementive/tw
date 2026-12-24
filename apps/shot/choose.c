#define _GNU_SOURCE
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "choose.h"
#include "config.h"
#include "keys.h"
#include "say.h"
#include "seat.h"
#include "veil.h"

enum {
	grip_reach = 8,
	double_ms = 400,
	step_large = 10, /* of an arrow key with Ctrl */
};

void (*choose_pressed)(void);
int (*choose_button)(int bar, int x, int y, enum choose_do *what);

static struct veil *veils[screens_most];
static size_t veil_count;
static bool holding;        /* what is chosen stays, to be changed */
static struct choice chosen;

static struct veil *over;   /* the screen with the mouse, or the one drawn on */
static int at_x, at_y;      /* the mouse there, in logical pixels */
static bool pressed, dragging;
static int from_x, from_y;

/* What has been chosen and is still to be changed: in logical pixels, so that
 * the smallest step is one that shows. */
static struct veil *held_on; /* NULL: nothing is */
static struct pick_box held;
static struct pick_box held_pixels; /* a window's or a screen's own; 0 wide once changed */
static uint32_t held_window;
static int grip;             /* what of it the button has hold of */
static struct pick_box gripped;
static int hover;            /* the bar's button under the mouse */
static enum choose_do hover_does;
static int64_t clicked_ms;

static int64_t now_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static const struct pick_window *window_under(const struct veil *veil) {
	const struct screen *screen = veil_screen(veil);
	struct pick_box at = veil_to_pixels(veil, (struct pick_box){at_x, at_y, 0, 0});
	return pick_at(screen->windows, screen->window_count, at.x, at.y);
}

/* What would be taken now, in logical pixels: 0 wide if nothing. */
static struct pick_box choice(const struct veil *veil) {
	if (held_on != NULL) {
		return veil == held_on ? held : (struct pick_box){0};
	}
	if (veil != over) {
		return (struct pick_box){0};
	}
	if (dragging) {
		return pick_between(from_x, from_y, at_x, at_y, veil_width(veil), veil_height(veil));
	}
	const struct pick_window *window = hover == 0 ? window_under(veil) : NULL;
	return window != NULL ? veil_to_logical(veil, window->box) : (struct pick_box){0};
}

/* The same in the screen's pixels. */
static struct pick_box choice_pixels(const struct veil *veil) {
	if (held_on != NULL && held_pixels.width > 0) {
		return held_pixels;
	}
	const struct pick_window *window = held_on == NULL && !dragging ? window_under(veil) : NULL;
	struct pick_box box = window != NULL ? window->box : veil_to_pixels(veil, choice(veil));
	return pick_clip(box, veil_screen(veil)->grab.width, veil_screen(veil)->grab.height);
}

static struct veil *veil_of(const struct screen *screen) {
	for (size_t i = 0; i < veil_count; i++) {
		if (veil_screen(veils[i]) == screen) {
			return veils[i];
		}
	}
	return veils[0];
}

/* The screen meant by a key: the one with the choice, or the mouse, or in use. */
static struct veil *veil_meant(void) {
	return held_on != NULL ? held_on : over != NULL ? over : veil_of(screens_active());
}

static int bar_of(const struct veil *veil) {
	if (!holding || dragging || grip != 0 || veil != veil_meant()) {
		return 0;
	}
	return held_on != NULL ? BAR_HELD : BAR_START;
}

static void look(struct veil *veil, struct veil_look *look) {
	look->box = choice(veil);
	look->line = true;
	look->handles = veil == held_on;
	/* The words wait for the pictures: the font is read after they are up. */
	if (!holding || !veil_shown(veil)) {
		return;
	}
	if (look->box.width > 0) {
		struct pick_box box = choice_pixels(veil);
		snprintf(look->word, sizeof(look->word), "%d × %d", box.width, box.height);
	}
	look->bar = bar_of(veil);
	look->hover = look->bar != 0 ? hover : 0;
}

static bool from_here;

static void finish(enum choose_end end, struct veil *veil, struct pick_box box, uint32_t window) {
	const struct grab *grab = &veil_screen(veil)->grab;
	box = pick_clip(box, grab->width, grab->height);
	if (end != CHOOSE_NONE && box.width == 0) {
		return;
	}
	chosen = (struct choice){.end = end, .screen = veil_screen(veil), .box = box, .window = window,
		.x = veil == over ? at_x : -1, .y = veil == over ? at_y : -1, .from_here = from_here};
	if (end == CHOOSE_NONE) {
		chosen.screen = NULL;
	}
}

static bool done, cancelled;

static void cancel(void) {
	cancelled = true;
}

/* Does what a button or its key says with what is chosen: the window under the
 * mouse, or the screen, where nothing is. */
static void act(enum choose_do what) {
	struct veil *veil = veil_meant();
	const struct grab *grab = &veil_screen(veil)->grab;
	const struct pick_window *window = held_on == NULL && over != NULL ? window_under(over) : NULL;
	struct pick_box box = {0, 0, grab->width, grab->height};
	uint32_t id = 0;
	if (what == DO_NOTHING) {
		return;
	}
	if (what == DO_CANCEL) {
		cancel();
		return;
	}
	if (dragging) {
		return; /* what is under the hand is finished first */
	}
	if (held_on != NULL) {
		box = choice_pixels(veil);
		id = held_window;
	} else if (what == DO_SCROLL) {
		if (window == NULL) {
			struct screen *screen;
			window = screens_focused(&screen);
			if (window == NULL) {
				return;
			}
			veil = veil_of(screen);
		}
		box = window->box;
		id = window->id;
	}
	finish(what == DO_EDIT ? CHOOSE_EDIT : what == DO_SCROLL ? CHOOSE_SCROLL : CHOOSE_TAKE,
		veil, box, id);
	done = chosen.screen != NULL;
}

/* --- The mouse and the keys ------------------------------------------------------ */

static enum seat_cursor grip_cursor(int of) {
	switch (of) {
	case PICK_LEFT:
	case PICK_RIGHT:
		return SEAT_CURSOR_RESIZE_COLUMN;
	case PICK_TOP:
	case PICK_BOTTOM:
		return SEAT_CURSOR_RESIZE_ROW;
	case PICK_LEFT | PICK_TOP:
	case PICK_RIGHT | PICK_BOTTOM:
		return SEAT_CURSOR_RESIZE_FALLING;
	case PICK_RIGHT | PICK_TOP:
	case PICK_LEFT | PICK_BOTTOM:
		return SEAT_CURSOR_RESIZE_RISING;
	case PICK_MOVE:
		return SEAT_CURSOR_MOVE;
	}
	return SEAT_CURSOR_CROSSHAIR;
}

static void hover_find(void) {
	struct pick_box bar = over != NULL ? veil_bar(over) : (struct pick_box){0};
	hover = 0;
	hover_does = DO_NOTHING;
	if (over != NULL && bar_of(over) != 0 && choose_button != NULL && at_x >= bar.x &&
			at_y >= bar.y && at_x < bar.x + bar.width && at_y < bar.y + bar.height) {
		hover = choose_button(bar_of(over), at_x - bar.x, at_y - bar.y, &hover_does);
	}
}

static bool on_bar(void) {
	struct pick_box bar = over != NULL ? veil_bar(over) : (struct pick_box){0};
	return over != NULL && bar_of(over) != 0 && at_x >= bar.x && at_y >= bar.y &&
		at_x < bar.x + bar.width && at_y < bar.y + bar.height;
}

static void cursor_set(void) {
	int of = grip != 0 ? grip : held_on != NULL && over == held_on && !on_bar() ?
		pick_grip(held, at_x, at_y, grip_reach) : 0;
	seat_cursor(hover != 0 ? SEAT_CURSOR_POINTER : on_bar() ? SEAT_CURSOR_DEFAULT :
		grip_cursor(of));
}

static void show_all(void) {
	for (size_t i = 0; i < veil_count; i++) {
		veil_update(veils[i]);
	}
}

static void pointer_motion(int x, int y) {
	struct veil *before = over;
	/* With the button down the mouse stays with the screen it went down on,
	 * also past its edges. */
	for (size_t i = 0; i < veil_count && !pressed; i++) {
		if (veil_surface(veils[i]) == seat_surface()) {
			over = veils[i];
		}
	}
	at_x = x;
	at_y = y;
	if (grip != 0) {
		struct pick_box pulled = pick_pull(gripped, grip, x - from_x, y - from_y,
			veil_width(held_on), veil_height(held_on));
		if (memcmp(&pulled, &held, sizeof(held)) != 0) {
			held = pulled;
			held_pixels.width = 0;
			held_window = 0;
		}
	} else if (pressed && !dragging && (abs(x - from_x) >= drag_threshold ||
			abs(y - from_y) >= drag_threshold)) {
		dragging = true;
		held_on = NULL;
	}
	hover_find();
	cursor_set();
	if (before != NULL && before != over) {
		veil_update(before);
	}
	if (over != NULL) {
		veil_update(over);
	}
}

/* What was drawn or clicked is the choice, or is held to be changed first. */
static void take(struct pick_box logical, struct pick_box of_pixels, uint32_t window) {
	if (!holding) {
		finish(CHOOSE_TAKE, over, of_pixels, window);
		done = chosen.screen != NULL;
		return;
	}
	held_on = over;
	held = logical;
	held_pixels = window != 0 ? pick_clip(of_pixels, veil_screen(over)->grab.width,
		veil_screen(over)->grab.height) : (struct pick_box){0};
	held_window = window;
	say("held %dx%d", choice_pixels(over).width, choice_pixels(over).height);
}

static void pointer_button(int x, int y, uint32_t button, bool down) {
	if (done || over == NULL || veil_width(over) == 0) {
		return;
	}
	if (button != BTN_LEFT) {
		if (button == BTN_RIGHT && down) {
			cancel();
		}
		return;
	}
	if (down) {
		int64_t now = now_ms();
		bool twice = now - clicked_ms < double_ms && abs(at_x - from_x) <= 4 &&
			abs(at_y - from_y) <= 4;
		clicked_ms = now;
		from_x = at_x;
		from_y = at_y;
		if (on_bar()) {
			clicked_ms = 0;
			act(hover_does);
			return;
		}
		if (held_on != NULL && over == held_on) {
			grip = pick_grip(held, at_x, at_y, grip_reach);
			gripped = held;
			if (grip == PICK_MOVE && twice) {
				grip = 0;
				act(DO_EDIT);
				return;
			}
		}
		pressed = grip == 0;
		cursor_set();
		show_all();
		return;
	}
	if (grip != 0) {
		grip = 0;
		say("held %dx%d", choice_pixels(held_on).width, choice_pixels(held_on).height);
	} else if (pressed && dragging) {
		struct pick_box drawn = choice(over);
		dragging = false;
		if (drawn.width > 0 && drawn.height > 0) {
			take(drawn, veil_to_pixels(over, drawn), 0);
		}
	} else if (pressed) {
		const struct pick_window *window = window_under(over);
		held_on = NULL;
		if (window != NULL) {
			say("window %u", window->id);
			take(veil_to_logical(over, window->box), window->box, window->id);
		}
	}
	pressed = dragging = false;
	hover_find();
	cursor_set();
	show_all();
}

/* An arrow moves what is held, with Shift its lower right corner. */
static void nudge(int dx, int dy, unsigned mods) {
	int step = (mods & KEYS_CTRL) != 0 ? step_large : 1;
	if (held_on == NULL || pressed || grip != 0) {
		return;
	}
	bool size = (mods & KEYS_SHIFT) != 0;
	struct pick_box moved = pick_pull(held, !size ? PICK_MOVE : dx != 0 ? PICK_RIGHT : PICK_BOTTOM,
		dx * step, dy * step, veil_width(held_on), veil_height(held_on));
	if (memcmp(&moved, &held, sizeof(held)) == 0) {
		return;
	}
	held = moved;
	held_pixels.width = 0;
	held_window = 0;
	say("held %dx%d", choice_pixels(held_on).width, choice_pixels(held_on).height);
	veil_update(held_on);
}

static void key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (choose_pressed != NULL) {
		if (!keys_repeated()) {
			choose_pressed();
		}
		return;
	}
	if (done) {
		return;
	}
	switch (sym) {
	case XKB_KEY_Escape:
		/* What is held is let go of first. */
		if (held_on != NULL) {
			held_on = NULL;
			grip = 0;
			hover_find();
			cursor_set();
			show_all();
			return;
		}
		cancel();
		break;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		act(holding ? DO_EDIT : DO_TAKE);
		break;
	case XKB_KEY_space:
		act(DO_TAKE);
		break;
	case XKB_KEY_c:
	case XKB_KEY_s:
	case XKB_KEY_S:
		if ((mods & KEYS_CTRL) != 0) {
			act(DO_TAKE);
		} else if (sym != XKB_KEY_c && holding) {
			from_here = (mods & KEYS_SHIFT) != 0;
			act(DO_SCROLL);
		}
		break;
	case XKB_KEY_Left:
		nudge(-1, 0, mods);
		break;
	case XKB_KEY_Right:
		nudge(1, 0, mods);
		break;
	case XKB_KEY_Up:
		nudge(0, -1, mods);
		break;
	case XKB_KEY_Down:
		nudge(0, 1, mods);
		break;
	}
}

bool choose_pointer(const struct wl_surface *surface, int *x, int *y) {
	if (seat_surface() != surface) {
		return false;
	}
	*x = at_x;
	*y = at_y;
	return true;
}

const struct keys_app choose_keys = {.key = key};
const struct seat_app choose_seat = {
	.keyboard = keys_listen,
	.motion = pointer_motion,
	.button = pointer_button,
};

struct choice choose(bool stay) {
	holding = stay;
	done = cancelled = veil_closed = false;
	veil_count = 0;
	seat_cursor(SEAT_CURSOR_CROSSHAIR);
	for (size_t i = 0; i < screen_count; i++) {
		if (!screens[i]->grab.ready) {
			continue;
		}
		veils[veil_count] = veil_open(screens[i], false, look);
		if (veils[veil_count] == NULL) {
			fail("the compositor lacks something needed to choose a part of the screen");
		}
		veil_count++;
	}
	bool worded = !stay;
	while (!done && !cancelled && !veil_closed && !screen_lost) {
		screens_wait(-1);
		if (!worded && veil_shown(veil_meant())) {
			worded = true;
			hover_find();
			show_all();
			say("worded");
		}
	}
	if (!done) {
		chosen = (struct choice){0};
	}
	/* The screen is the user's again before the picture is written. */
	for (size_t i = 0; i < veil_count; i++) {
		veil_close(veils[i]);
	}
	veil_count = 0;
	over = held_on = NULL;
	return chosen;
}

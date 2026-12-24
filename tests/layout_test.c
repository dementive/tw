/* Unit tests for src/layout.c. Runs without a compositor. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "layout.h"

static int failures;

/* Not assert(): these must still run in release builds, where NDEBUG is set. */
#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

/* A reading on a machine that runs on battery and stays so. */
static int battery_at(struct tw_battery *battery, int charge, int warn_at) {
	bool on_battery = true;
	return tw_power_look(&on_battery, battery,
		(struct tw_supplies){.battery = true, .charge = charge}, warn_at);
}

int main(void) {
	const int view = 1280, gap = 8;
	const struct tw_fraction third = {1, 3}, half = {1, 2}, full = {1, 1};

	/* n columns of width 1/n, plus the gaps around them, fill the output. */
	CHECK(2 * tw_column_width(view, gap, half) + 3 * gap == view);
	CHECK(3 * tw_column_width(view, gap, third) + 4 * gap == view);
	CHECK(1 * tw_column_width(view, gap, full) + 2 * gap == view);
	/* Degenerate outputs never produce a zero or negative width. */
	CHECK(tw_column_width(0, gap, half) == 1);
	CHECK(tw_column_width(10, 20, half) == 1);
	CHECK(tw_column_width(-100, gap, full) == 1);

	int w = tw_column_width(view, gap, half);
	int col0 = gap, col1 = col0 + w + gap, col2 = col1 + w + gap;

	/* Columns already in view do not move the view. */
	CHECK(tw_view_fit(0, view, col0, w, gap) == 0);
	CHECK(tw_view_fit(0, view, col1, w, gap) == 0);
	/* The third column scrolls in by exactly one column. */
	int view_x = tw_view_fit(0, view, col2, w, gap);
	CHECK(view_x == w + gap);
	CHECK(tw_view_fit(view_x, view, col1, w, gap) == view_x);
	/* Going back left aligns the column with the left edge. */
	CHECK(tw_view_fit(view_x, view, col0, w, gap) == 0);
	/* A column wider than the output is shown from its left edge. */
	CHECK(tw_view_fit(0, view, col2, 2 * view, gap) == col2 - gap);
	/* So is one exactly as wide, such as a fullscreen column with no margin. */
	CHECK(tw_view_fit(0, view, col1, view, 0) == col1);

	CHECK(tw_column_visible(0, view, col0, w));
	CHECK(tw_column_visible(0, view, col1, w));
	CHECK(!tw_column_visible(0, view, col2, w));
	CHECK(!tw_column_visible(view_x, view, col0, w));
	/* One pixel on the output still counts as visible. */
	CHECK(tw_column_visible(col0 + w - 1, view, col0, w));
	CHECK(!tw_column_visible(col0 + w, view, col0, w));

	/* The view stays on the strip. Three half columns are wider than the
	 * output, so the view can scroll by exactly one column and no further. */
	int strip = 3 * w + 4 * gap;
	CHECK(tw_view_clamp(0, view, strip) == 0);
	CHECK(tw_view_clamp(-50, view, strip) == 0);
	CHECK(tw_view_clamp(view_x, view, strip) == view_x);
	CHECK(tw_view_clamp(view_x + 1, view, strip) == view_x);
	/* A strip that fits on the output never scrolls. */
	CHECK(tw_view_clamp(view_x, view, 2 * w + 3 * gap) == 0);
	CHECK(tw_view_clamp(view_x, view, 0) == 0);
	/* ... but it may sit anywhere on the output, as far as its own width
	 * leaves room: a lone column that was centred stays centred. */
	int lone = w + 2 * gap;
	int centred = tw_view_center(view, gap, w);
	CHECK(centred == gap + w / 2 - view / 2);
	CHECK(centred < 0);
	CHECK(tw_view_clamp(centred, view, lone) == centred);
	CHECK(tw_view_clamp(lone - view - 1, view, lone) == lone - view);
	CHECK(tw_view_clamp(-view, view, 0) == -view);
	CHECK(tw_view_fit(centred, view, gap, w, gap) == centred);
	/* Centring a column in the middle of a long strip needs no clamp. */
	CHECK(tw_view_center(view, col1, w) == col1 + w / 2 - view / 2);

	/* A column is made wider or narrower by a step, between one step and the
	 * whole output. */
	CHECK(tw_width_step(500, 100, +1) == 600);
	CHECK(tw_width_step(500, 100, -1) == 400);
	CHECK(tw_width_step(950, 100, +1) == 1000);
	CHECK(tw_width_step(1000, 100, +1) == 1000);
	CHECK(tw_width_step(150, 100, -1) == 100);
	CHECK(tw_width_step(100, 100, -1) == 100);
	CHECK(tw_width_step(500, 0, +1) == 501);

	/* A column fills what the others fully in view leave free. Alone it takes
	 * the whole output; beside one half column, the other half; the one
	 * scrolled out of view is not counted. */
	int widths[3] = {w, w, w};
	CHECK(tw_width_fill(view, gap, 0, widths, 1, 0) == 1000);
	CHECK(tw_width_fill(view, gap, 0, widths, 2, 1) == 500);
	CHECK(tw_width_fill(view, gap, 0, widths, 2, 0) == 500);
	CHECK(tw_width_fill(view, gap, 0, widths, 3, 1) == 500); /* the third is out of view */
	CHECK(tw_width_fill(view, gap, w + gap, widths, 3, 1) == 500);
	/* Rounded down: the others stay in view, never pushed out by a pixel. */
	int third_w = tw_column_width(view, 0, third);
	int uneven[2] = {third_w, 100};
	int filled = tw_width_fill(view, 0, 0, uneven, 2, 1);
	CHECK(filled == 667);
	CHECK(third_w + tw_column_width(view, 0, (struct tw_fraction){filled, 1000}) <= view);
	/* Never zero, never more than the output, even for odd outputs. */
	int wide[2] = {2 * view, 100};
	CHECK(tw_width_fill(view, gap, 0, wide, 2, 1) == 1000);
	CHECK(tw_width_fill(view, gap, 0, widths, 0, 0) == 1000);
	CHECK(tw_width_fill(0, gap, 0, widths, 2, 1) == 1000);
	CHECK(tw_width_fill(view, gap, 0, (int[2]){view - 2 * gap, 5}, 2, 1) >= 1);

	/* Stacked windows share a column and always fill it exactly. */
	CHECK(tw_stack_height(560, gap, 1, 0) == 560);
	CHECK(tw_stack_height(560, gap, 2, 0) == 276);
	CHECK(tw_stack_height(560, gap, 2, 1) == 276);
	for (int count = 1; count <= 6; count++) {
		int sum = 0;
		for (int i = 0; i < count; i++) {
			sum += tw_stack_height(563, gap, count, i);
		}
		CHECK(sum + (count - 1) * gap == 563);
	}
	/* Too many windows for the height still get a positive size. */
	CHECK(tw_stack_height(10, gap, 4, 0) >= 1);
	for (int i = 0; i < 1000; i++) {
		CHECK(tw_stack_height(10, gap, 1000, i) >= 1);
		CHECK(tw_stack_height(-50, gap, 1000, i) >= 1);
	}

	/* The overview packs the cards that have windows. Zoom is clamped as
	 * niri does. */
	struct tw_box screen = {0, 0, 1280, 720};
	struct tw_box cells[9];
	CHECK(tw_overview_zoom((struct tw_fraction){1, 2}) == 0.5);
	CHECK(tw_overview_zoom((struct tw_fraction){4, 3}) == 0.75);
	CHECK(tw_overview_zoom((struct tw_fraction){0, 1}) > 0);
	/* One card that fits at the largest zoom is drawn at it, centred. */
	struct tw_box one[9] = {[3] = {0, 0, 1000, 600}};
	double zoom = tw_overview_pack(screen, one, 9, 40, 0.5, cells);
	CHECK(zoom == 0.5);
	CHECK(cells[3].width == 500 && cells[3].height == 300);
	CHECK(cells[3].x == 390 && cells[3].y == 210);
	/* The others, with no windows, are left out. */
	for (int i = 0; i < 9; i++) {
		CHECK(i == 3 || (cells[i].width == 0 && cells[i].height == 0));
	}
	/* Two whole screens go one under the other, never side by side, and the
	 * zoom shrinks until both fit the height. */
	struct tw_box two[9] = {[0] = {0, 0, 1280, 720}, [5] = {0, 0, 1280, 720}};
	zoom = tw_overview_pack(screen, two, 9, 40, 0.5, cells);
	CHECK(zoom < 0.49 && zoom > 0.48);
	CHECK(cells[0].x == cells[5].x && cells[0].y == 0);
	CHECK(abs(cells[5].y - (cells[0].y + cells[0].height) - (int)lround(40 * zoom)) <= 1);
	CHECK(cells[5].y + cells[5].height == 720);
	/* So do narrow ones that would fit beside each other. The rows share
	 * their left edge, and the widest of them is centred. */
	struct tw_box rows[9] = {[1] = {0, 0, 400, 300}, [2] = {0, 0, 800, 300},
		[4] = {0, 0, 200, 300}};
	zoom = tw_overview_pack(screen, rows, 9, 40, 0.5, cells);
	CHECK(zoom == 0.5);
	CHECK(cells[1].x == 440 && cells[2].x == 440 && cells[4].x == 440);
	CHECK(cells[1].y == 115 && cells[2].y == 285 && cells[4].y == 455);
	CHECK(cells[1].width == 200 && cells[2].width == 400 && cells[4].width == 100);
	/* Nine rows of a whole screen each still all fit, in order. */
	struct tw_box nine[9];
	for (int i = 0; i < 9; i++) {
		nine[i] = (struct tw_box){0, 0, 1280, 720};
	}
	zoom = tw_overview_pack(screen, nine, 9, 40, 0.5, cells);
	CHECK(zoom > 0.1 && zoom < 0.11);
	for (int i = 0; i < 9; i++) {
		CHECK(cells[i].x >= 0 && cells[i].y >= 0);
		CHECK(cells[i].x + cells[i].width <= 1281 && cells[i].y + cells[i].height <= 721);
		CHECK(i == 0 || cells[i].y >= cells[i - 1].y + cells[i - 1].height);
	}
	/* A card wider than the output makes the zoom smaller, not the card
	 * leave it. */
	struct tw_box long_card[9] = {[2] = {0, 0, 6000, 700}};
	zoom = tw_overview_pack(screen, long_card, 9, 40, 0.5, cells);
	CHECK(zoom < 0.22 && cells[2].width <= 1280 && cells[2].x >= 0);
	/* Nothing to show is not an error. */
	struct tw_box empty[9] = {{0}};
	zoom = tw_overview_pack(screen, empty, 9, 40, 0.5, cells);
	CHECK(zoom == 0.5 && cells[0].width == 0);

	/* Mapping a card's space into its cell rounds edges, never sizes:
	 * windows that touch in the card still touch in the overview. */
	struct tw_box card = {320, 180, 640, 360};
	struct tw_box mapped = tw_overview_map((struct tw_box){0, 0, 426, 720}, card, 0.5);
	CHECK(mapped.x == 320 && mapped.y == 180);
	CHECK(mapped.width == 213 && mapped.height == 360);
	struct tw_box top = tw_overview_map((struct tw_box){0, 0, 1280, 361}, card, 0.5);
	struct tw_box bottom = tw_overview_map((struct tw_box){0, 361, 1280, 359}, card, 0.5);
	CHECK(top.y + top.height == bottom.y);
	CHECK(top.x == card.x);
	struct tw_box left = tw_overview_map((struct tw_box){0, 0, 641, 720}, card, 0.5);
	struct tw_box right = tw_overview_map((struct tw_box){641, 0, 639, 720}, card, 0.5);
	CHECK(left.x + left.width == right.x);

	/* A point is in the card that holds it, and the cards left out hold
	 * nothing. */
	CHECK(tw_overview_card_at(cells, 9, 100, 100) == -1);
	tw_overview_pack(screen, rows, 9, 40, 0.5, cells);
	CHECK(tw_overview_card_at(cells, 9, cells[2].x, cells[2].y) == 2);
	CHECK(tw_overview_card_at(cells, 9, cells[2].x + cells[2].width - 1,
		cells[2].y + cells[2].height - 1) == 2);
	CHECK(tw_overview_card_at(cells, 9, cells[2].x + cells[2].width,
		cells[2].y) != 2);
	CHECK(tw_overview_card_at(cells, 9, 0, 0) == -1);
	CHECK(tw_overview_card_at(cells, 9, 10000, 10000) == -1);

	/* The scroll spring. From rest it approaches the target monotonically
	 * and never passes it. */
	const double omega = sqrt(800.0), target = 500.0;
	double pos = 0, vel = 0;
	CHECK(!tw_spring_settled(pos, vel, target));
	for (int frame = 0; frame < 60; frame++) {
		double before = pos;
		tw_spring_step(&pos, &vel, target, omega, 1.0, 1.0 / 60.0);
		CHECK(pos >= before);
		CHECK(pos <= target);
	}
	CHECK(tw_spring_settled(pos, vel, target));
	/* The step is exact, so the frame rate does not change the motion. */
	double coarse_pos = 0, coarse_vel = 0, fine_pos = 0, fine_vel = 0;
	tw_spring_step(&coarse_pos, &coarse_vel, target, omega, 1.0, 0.1);
	for (int i = 0; i < 10; i++) {
		tw_spring_step(&fine_pos, &fine_vel, target, omega, 1.0, 0.01);
	}
	CHECK(fabs(coarse_pos - fine_pos) < 1e-6);
	CHECK(fabs(coarse_vel - fine_vel) < 1e-6);
	/* A swipe that ends moving toward the target gets there sooner. */
	double flung_pos = 0, flung_vel = 2000, rest_pos = 0, rest_vel = 0;
	tw_spring_step(&flung_pos, &flung_vel, target, omega, 1.0, 0.05);
	tw_spring_step(&rest_pos, &rest_vel, target, omega, 1.0, 0.05);
	CHECK(flung_pos > rest_pos);
	/* However it starts, far away, flung either way, at any frame rate up
	 * to the 0.1 s a step is capped at, it settles within two seconds, so
	 * the animation always ends. */
	const double starts[][2] = {{-20000, 0}, {0, 50000}, {0, -50000}, {499, 0}};
	const double steps[] = {1.0 / 300.0, 1.0 / 60.0, 0.1};
	for (size_t s = 0; s < sizeof(starts) / sizeof(starts[0]); s++) {
		for (size_t d = 0; d < sizeof(steps) / sizeof(steps[0]); d++) {
			pos = starts[s][0];
			vel = starts[s][1];
			double t = 0;
			while (!tw_spring_settled(pos, vel, target) && t < 2.0) {
				tw_spring_step(&pos, &vel, target, omega, 1.0, steps[d]);
				t += steps[d];
			}
			CHECK(tw_spring_settled(pos, vel, target));
		}
	}
	/* A spring damped below critical passes its target once, comes back and
	 * settles, at any frame rate, and moves the same whether the step is one
	 * or ten; more damping overshoots less. */
	double over_max[2] = {0, 0};
	const double zetas[2] = {0.8, 0.5};
	for (int z = 0; z < 2; z++) {
		pos = 0;
		vel = 0;
		double t = 0;
		while (!tw_spring_settled(pos, vel, target) && t < 2.0) {
			tw_spring_step(&pos, &vel, target, omega, zetas[z], 1.0 / 60.0);
			t += 1.0 / 60.0;
			if (pos - target > over_max[z]) {
				over_max[z] = pos - target;
			}
		}
		CHECK(tw_spring_settled(pos, vel, target));
		CHECK(over_max[z] > 0);
	}
	CHECK(over_max[1] > over_max[0]);
	CHECK(over_max[0] < 0.03 * target); /* 0.8: about 1.5% */
	tw_spring_step(&coarse_pos, &coarse_vel, target, omega, 0.8, 0.1);
	coarse_pos = 0;
	coarse_vel = 0;
	fine_pos = 0;
	fine_vel = 0;
	tw_spring_step(&coarse_pos, &coarse_vel, target, omega, 0.8, 0.1);
	for (int i = 0; i < 10; i++) {
		tw_spring_step(&fine_pos, &fine_vel, target, omega, 0.8, 0.01);
	}
	CHECK(fabs(coarse_pos - fine_pos) < 1e-6);
	CHECK(fabs(coarse_vel - fine_vel) < 1e-6);
	/* The rubber band: nothing in the way inside or coming back; the further
	 * out, the less of a pull is taken, to half at one span. */
	CHECK(tw_rubber(0, 10, 100) == 10);
	CHECK(tw_rubber(50, -10, 100) == -10);
	CHECK(tw_rubber(-50, 10, 100) == 10);
	CHECK(fabs(tw_rubber(100, 10, 100) - 5) < 1e-9);
	CHECK(fabs(tw_rubber(-100, -10, 100) + 5) < 1e-9);
	CHECK(tw_rubber(100, 10, 0) == 10);
	CHECK(tw_rubber(300, 10, 100) < tw_rubber(100, 10, 100));
	/* A column slide: all to go at its start, none at its end or when it
	 * takes no time, and ease-out, so more than the straight line is done
	 * by halfway. It only ever decreases. */
	CHECK(tw_slide_left(0, 75) == 1);
	CHECK(tw_slide_left(-5, 75) == 1);
	CHECK(tw_slide_left(75, 75) == 0);
	CHECK(tw_slide_left(1000, 75) == 0);
	CHECK(tw_slide_left(10, 0) == 0);
	CHECK(tw_slide_left(37, 75) < 0.5);
	double slide_prev = 1;
	for (int ms = 1; ms <= 75; ms++) {
		CHECK(tw_slide_left(ms, 75) <= slide_prev);
		slide_prev = tw_slide_left(ms, 75);
	}
	/* On its way: where it set off with all of the way to go, at its place
	 * with none, and taken over half way it carries on from where it was. */
	struct tw_spot small = {200, 100, 0.25}, place = {0, 720, 1};
	struct tw_spot away = tw_spot_away(place, small);
	struct tw_spot spot = tw_spot_at(small, away, 1);
	CHECK(spot.x == 0 && spot.y == 720 && spot.zoom == 1);
	spot = tw_spot_at(small, away, 0);
	CHECK(spot.x == 200 && spot.y == 100 && spot.zoom == 0.25);
	struct tw_spot midway = tw_spot_at(small, away, 0.5);
	CHECK(midway.x == 100 && midway.y == 410 && midway.zoom == 0.625);
	spot = tw_spot_at(place, tw_spot_away(midway, place), 1);
	CHECK(spot.x == midway.x && spot.y == midway.y && spot.zoom == midway.zoom);
	/* What of it is on the monitor, in its own pixels: all, the part below
	 * the top edge, at half size, never a pixel that reaches past, nothing. */
	struct tw_box monitor = {1280, 0, 1280, 720};
	struct tw_box part = tw_spot_trim(monitor, 1280, 0, 1);
	CHECK(part.x == 0 && part.y == 0 && part.width == 1280 && part.height == 720);
	part = tw_spot_trim(monitor, 1280, -300, 1);
	CHECK(part.y == 300 && part.height == 720);
	part = tw_spot_trim(monitor, 1180, -100, 0.5);
	CHECK(part.x == 200 && part.y == 200 && part.width == 2560 && part.height == 1440);
	part = tw_spot_trim(monitor, 1279, 0, 0.3);
	CHECK(part.x == 4 && 1279 + (part.x + part.width) * 0.3 <= 2560);
	/* The stack of sliding workspaces: the next one below or above, past one
	 * that is still on its way out there, wherever the list has it. */
	CHECK(tw_stack_join((int[]){0}, 1, 0, 720) == 720);
	CHECK(tw_stack_join((int[]){100}, 1, 100, -720) == -620);
	CHECK(tw_stack_join((int[]){300, -420}, 2, 300, 720) == 1020);
	CHECK(tw_stack_join((int[]){300, 1020}, 2, 300, 720) == 1740);
	CHECK(tw_stack_join((int[]){1740, 300, 1020}, 3, 300, 720) == 2460);
	CHECK(tw_stack_join((int[]){0}, 1, 0, 0) == 0);
	/* Swipe speed: events 10 ms apart moving 20 px each build up toward
	 * 2000 px/s; a second half of one event (same time) changes nothing. */
	double speed = 0;
	for (int i = 0; i < 10; i++) {
		speed = tw_swipe_speed(speed, 20, 0.01);
	}
	CHECK(fabs(speed - 2000) < 5);
	CHECK(tw_swipe_speed(speed, 5, 0) == speed);
	/* Fingers that rested between two events start the estimate afresh. */
	CHECK(tw_swipe_speed(speed, 20, 0.1) == 0);
	CHECK(tw_swipe_speed(speed, 20, 1.0) == 0);
	/* Lifting right after moving keeps the fling; lifting after holding
	 * still sets the strip down where it is. */
	CHECK(tw_swipe_release(speed, 0.008) == speed);
	CHECK(tw_swipe_release(speed, 1.0) == 0);
	/* A timestamp that wrapped or went backwards reads as a long rest. */
	CHECK(tw_swipe_release(speed, (double)(uint32_t)(5u - 10u) / 1000.0) == 0);
	/* A zero-length step changes nothing. */
	double still_pos = 123, still_vel = 45;
	tw_spring_step(&still_pos, &still_vel, target, omega, 1.0, 0);
	CHECK(still_pos == 123 && still_vel == 45);

	/* On battery an output takes a slower mode, down to the floor. The panel
	 * this was written for has 300 Hz and 59.999 Hz, which counts as 60. */
	CHECK(tw_refresh_saves(59999, 300000, 60));
	CHECK(tw_refresh_saves(59940, 144000, 60));
	CHECK(tw_refresh_saves(120000, 300000, 60));
	CHECK(tw_refresh_saves(60000, 120000, 60));
	/* Never a faster one or the same again, and none below the floor. */
	CHECK(!tw_refresh_saves(300000, 59999, 60));
	CHECK(!tw_refresh_saves(60000, 60000, 60));
	CHECK(!tw_refresh_saves(48000, 300000, 60));
	CHECK(!tw_refresh_saves(59499, 300000, 60));
	CHECK(tw_refresh_saves(48000, 300000, 48));
	/* 59.94 Hz is no saving over 60: the screen would blink for nothing. */
	CHECK(!tw_refresh_saves(59940, 60000, 60));
	CHECK(!tw_refresh_saves(59940, 60000, 30));
	CHECK(!tw_refresh_saves(143856, 144000, 60));
	/* A mode whose rate is not known (0) is never taken. */
	CHECK(!tw_refresh_saves(0, 60000, 1));

	/* A battery running down from 12%, warning at 10: once, however long
	 * the charge stays low. */
	struct tw_battery battery = {0};
	CHECK(battery_at(&battery, 12, 10) == 0);
	CHECK(battery_at(&battery, 11, 10) == 0);
	CHECK(battery_at(&battery, 10, 10) == TW_BATTERY_WARN);
	CHECK(battery_at(&battery, 10, 10) == 0);
	CHECK(battery_at(&battery, 3, 10) == 0);
	/* A threshold of 0 never warns, down to an empty battery. */
	struct tw_battery off = {0};
	CHECK(battery_at(&off, 0, 0) == 0);

	/* The cable moving. On mains a low battery calls for nothing. */
	bool on_battery = false;
	struct tw_battery machine = {0};
	struct tw_supplies plugged = {.battery = true, .mains = true, .charge = 3};
	struct tw_supplies pulled_at = {.battery = true, .charge = 3};
	CHECK(tw_power_look(&on_battery, &machine, plugged, 10) == 0);
	CHECK(!on_battery);
	/* Pulled at 3%: on battery and warned at once. */
	CHECK(tw_power_look(&on_battery, &machine, pulled_at, 10) ==
		(TW_BATTERY_SWITCH | TW_BATTERY_WARN));
	CHECK(on_battery);
	CHECK(tw_power_look(&on_battery, &machine, pulled_at, 10) == 0);
	/* Back on mains, and pulled again: a new warning. */
	CHECK(tw_power_look(&on_battery, &machine, plugged, 10) == TW_BATTERY_SWITCH);
	CHECK(!on_battery);
	CHECK(tw_power_look(&on_battery, &machine, pulled_at, 10) ==
		(TW_BATTERY_SWITCH | TW_BATTERY_WARN));
	/* A charger that comes and goes without the battery saying anything:
	 * the switch is due at once, the warning waits for a charge to read. */
	struct tw_supplies silent = {.battery = true, .charge = -1};
	on_battery = false;
	machine = (struct tw_battery){0};
	CHECK(tw_power_look(&on_battery, &machine, silent, 10) == TW_BATTERY_SWITCH);
	CHECK(tw_power_look(&on_battery, &machine, silent, 10) == 0);
	silent.charge = 3;
	CHECK(tw_power_look(&on_battery, &machine, silent, 10) == TW_BATTERY_WARN);
	/* The battery gone, on battery: that is mains now. */
	struct tw_supplies none = {.charge = -1};
	CHECK(tw_power_look(&on_battery, &machine, none, 10) == TW_BATTERY_SWITCH);
	CHECK(!on_battery);

	/* A laptop's own screen, by its connector's name. */
	CHECK(tw_connector_builtin("eDP-1"));
	CHECK(tw_connector_builtin("LVDS-1"));
	CHECK(tw_connector_builtin("DSI-1"));
	CHECK(!tw_connector_builtin("HDMI-A-1"));
	CHECK(!tw_connector_builtin("DP-1"));
	CHECK(!tw_connector_builtin("eDP"));
	CHECK(!tw_connector_builtin("HEADLESS-1"));

	/* An output rule names a connector, or a monitor wherever it is plugged
	 * in: by make and model, or with its serial number too. */
	CHECK(tw_output_named("HDMI-A-1", "HDMI-A-1", "LG Electronics", "LG ULTRAGEAR", "123"));
	CHECK(tw_output_named("LG Electronics LG ULTRAGEAR", "HDMI-A-1",
		"LG Electronics", "LG ULTRAGEAR", "123"));
	CHECK(tw_output_named("LG Electronics LG ULTRAGEAR 123", "DP-2",
		"LG Electronics", "LG ULTRAGEAR", "123"));
	CHECK(!tw_output_named("LG Electronics LG ULTRAGEAR 456", "DP-2",
		"LG Electronics", "LG ULTRAGEAR", "123"));
	CHECK(!tw_output_named("LG Electronics LG ULTRAGEAR", "DP-2",
		"LG Electronics", "LG ULTRAGEAR 27", NULL));
	CHECK(!tw_output_named("LG Electronics LG", "DP-2", "LG Electronics", "LG ULTRAGEAR", NULL));
	CHECK(!tw_output_named("LG Electronics", "DP-2", "LG Electronics", "LG ULTRAGEAR", NULL));
	CHECK(!tw_output_named("LG Electronics LG ULTRAGEAR 123", "DP-2",
		"LG Electronics", "LG ULTRAGEAR", NULL));
	CHECK(!tw_output_named("HDMI-A-1", "HEADLESS-1", NULL, NULL, NULL));
	CHECK(!tw_output_named(" ", "HEADLESS-1", "", "", NULL));

	/* The lid on a laptop with nothing plugged in: closing it locks and
	 * leaves the screen on, so that there is one; opening it does nothing
	 * more. */
	struct tw_lid lid = {0};
	CHECK(tw_lid_look(&lid, false, 1, 0, false) == TW_LID_PANEL);
	CHECK(tw_lid_look(&lid, true, 1, 0, false) == (TW_LID_PANEL | TW_LID_LOCK));
	CHECK(tw_lid_look(&lid, true, 1, 0, false) == TW_LID_PANEL);
	CHECK(tw_lid_look(&lid, false, 1, 0, false) == TW_LID_PANEL);
	/* Docked: closing it takes the screen out, without locking. */
	CHECK(tw_lid_look(&lid, false, 1, 1, false) == TW_LID_PANEL);
	CHECK(tw_lid_look(&lid, true, 1, 1, false) == 0);
	CHECK(tw_lid_look(&lid, true, 1, 2, false) == 0);
	CHECK(tw_lid_look(&lid, true, 1, 1, false) == 0);
	/* Opened again: the screen comes back. */
	CHECK(tw_lid_look(&lid, false, 1, 1, false) == TW_LID_PANEL);
	/* Closed, then the last monitor unplugged: the screen comes back behind
	 * the lid, and the session locks: nobody is at the machine. */
	CHECK(tw_lid_look(&lid, true, 1, 1, false) == 0);
	CHECK(tw_lid_look(&lid, true, 1, 0, false) == (TW_LID_PANEL | TW_LID_LOCK));
	/* A monitor plugged in behind the closed lid takes over from the screen. */
	CHECK(tw_lid_look(&lid, true, 1, 1, false) == 0);
	/* One that goes while the screens are off, as in standby, does not
	 * lock then, but the lock is owed: the lid opening with it still gone,
	 * as on a laptop carried off, locks, once. */
	CHECK(tw_lid_look(&lid, true, 1, 0, true) == TW_LID_PANEL);
	CHECK(tw_lid_look(&lid, true, 1, 0, false) == TW_LID_PANEL);
	CHECK(tw_lid_look(&lid, false, 1, 0, true) == (TW_LID_PANEL | TW_LID_LOCK));
	CHECK(tw_lid_look(&lid, false, 1, 0, false) == TW_LID_PANEL);
	/* One that comes back cancels it. */
	CHECK(tw_lid_look(&lid, false, 1, 1, false) == TW_LID_PANEL);
	CHECK(tw_lid_look(&lid, true, 1, 1, false) == 0);
	CHECK(tw_lid_look(&lid, true, 1, 0, true) == TW_LID_PANEL);
	CHECK(tw_lid_look(&lid, true, 1, 1, false) == 0);
	CHECK(tw_lid_look(&lid, false, 1, 1, false) == TW_LID_PANEL);
	CHECK(tw_lid_look(&lid, false, 1, 0, false) == TW_LID_PANEL);
	/* The lid closing on no other screen locks, dark or not. */
	CHECK(tw_lid_look(&lid, true, 1, 0, true) == (TW_LID_PANEL | TW_LID_LOCK));
	/* Started with the lid closed: the lid is known before any output, and
	 * nothing locks while the outputs appear, the laptop's own first. */
	struct tw_lid docked = {0};
	CHECK(tw_lid_look(&docked, true, 0, 0, false) == TW_LID_PANEL);
	CHECK(tw_lid_look(&docked, true, 1, 0, false) == TW_LID_PANEL);
	CHECK(tw_lid_look(&docked, true, 1, 1, false) == 0);
	/* With no screen of its own among the outputs, nothing ever locks. */
	struct tw_lid unknown = {0};
	CHECK(tw_lid_look(&unknown, true, 0, 1, false) == 0);
	CHECK(tw_lid_look(&unknown, true, 0, 0, false) == TW_LID_PANEL);

	if (failures > 0) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	return 0;
}

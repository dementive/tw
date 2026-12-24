/*
 * Scrolling-strip maths, and the decisions about refresh rate, battery and
 * lid that follow from a few numbers.
 *
 * Pure functions: no wlroots, no allocation, no global state, so they can be
 * unit tested without a compositor (tests/layout_test.c).
 *
 * Columns sit side by side on an infinite horizontal strip, separated by
 * `gap`, with the first column starting at x = gap. The output shows the part
 * of the strip starting at `view_x`. All values are logical pixels.
 */
#ifndef TW_LAYOUT_H
#define TW_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

struct tw_fraction {
	int num, den;
};

/*
 * Outer width of a column that takes fraction `f` of the output. Chosen so
 * that 1/f columns plus the gaps around them fill the output exactly.
 */
int tw_column_width(int view_width, int gap, struct tw_fraction f);

/*
 * Outer height of window `index` (from the top) of `count` windows stacked in
 * a column `avail` pixels tall with `gap` between them. The windows share the
 * height equally; the last one absorbs the rounding remainder, so the stack
 * always fills the column exactly.
 */
int tw_stack_height(int avail, int gap, int count, int index);

/*
 * New view_x after the smallest scroll that brings the column, plus a gap on
 * each side, fully into view. Returns view_x unchanged if it already is.
 */
int tw_view_fit(int view_x, int view_width, int col_x, int col_width, int gap);

/*
 * Keeps the view on the strip: never before its start, and never so far that
 * blank space shows past the last column while columns are hidden on the
 * left. A strip that fits on the output is the exception: it may sit
 * anywhere on it, so a lone column can be centred. `strip_width` is the whole
 * strip including the gaps at both ends.
 */
int tw_view_clamp(int view_x, int view_width, int strip_width);

/* The view_x that puts a column in the middle of the output. */
int tw_view_center(int view_width, int col_x, int col_width);

/*
 * A column width, in thousandths of the output, made one `step` wider
 * (direction > 0) or narrower (< 0), and kept between one step and the whole
 * output.
 */
int tw_width_step(int permille, int step, int direction);

/*
 * The width, in thousandths of the output, that makes column `index` take
 * what the other columns fully in view leave free. `widths` are the outer
 * widths of the `count` columns, left to right, and `view_x` is where the
 * strip is seen from. With nothing else in view it is the whole output.
 * Rounded down, so that what was in view stays in view.
 */
int tw_width_fill(int view_width, int gap, int view_x, const int *widths, size_t count,
	size_t index);

/* Whether any part of the column is on the output. */
bool tw_column_visible(int view_x, int view_width, int col_x, int col_width);

/*
 * The overview, exploded: each monitor's workspaces that have windows, each a
 * card holding all of its windows at once, side by side with gaps, one card
 * under another and all in view together. All boxes are in layout
 * coordinates.
 */
struct tw_box {
	int x, y, width, height;
};

/* The configured zoom, clamped to what the overview can draw. */
double tw_overview_zoom(struct tw_fraction zoom);

/*
 * Packs the cards into `full`. `sizes` are the cards' natural sizes (what
 * they would measure unscaled); a card with no width or no height is left
 * out and gets an empty cell. Each card is a row of its own, in order from
 * the top, `spacing` natural pixels apart, all at one zoom: the largest not
 * above `max_zoom` at which every card fits in `full`. The rows share their
 * left edge, and together they are centred. Fills `cells[0..count)` and
 * returns the zoom.
 */
double tw_overview_pack(struct tw_box full, const struct tw_box *sizes, size_t count,
	int spacing, double max_zoom, struct tw_box *cells);

/*
 * Maps a box of a card's natural space into its `cell`, at `zoom`. Edges are
 * rounded, never sizes, so two windows that share an edge in the card still
 * share it in the overview.
 */
struct tw_box tw_overview_map(struct tw_box box, struct tw_box cell, double zoom);

/* The card holding the point, or -1. Cards left out hold nothing. */
int tw_overview_card_at(const struct tw_box *cells, size_t count, int x, int y);

/*
 * Advances a critically damped spring by `dt` seconds: *pos moves toward
 * `target`, carrying on from whatever *vel (units per second) it had. From
 * rest it gets there as fast as it can without overshooting; flung toward
 * the target it may pass it once and come back. `omega` is sqrt(stiffness).
 * The step is the exact solution, so it is correct for any frame time, and a
 * retarget or a touchpad swipe that ends with some speed just continues from
 * that state. `zeta` is the damping, 1 for critical (as above) and less for
 * a spring that overshoots the target and comes back, the lower the more.
 */
void tw_spring_step(double *pos, double *vel, double target, double omega, double zeta,
		double dt);

/*
 * How much of a movement of `move` pixels a view takes when it is `over` pixels
 * past the end of the strip (negative past the start): all of it moving back
 * or inside, less and less the further it is pulled out, over `span` pixels
 * to half. The view then springs back. No resistance for a span of 0.
 */
double tw_rubber(double over, double move, double span);

/* Whether a spring is close enough to its target to stop animating. */
bool tw_spring_settled(double pos, double vel, double target);

/*
 * How much of a slide is still to go, from 1 as it starts to 0 as it ends,
 * `elapsed_ms` into one that takes `duration_ms`. Ease-out: it is quickest at
 * first, so a short slide reads as quick and ends early. 0 for a slide that
 * has ended, or one that takes no time.
 */
double tw_slide_left(int64_t elapsed_ms, int duration_ms);

/* Where something is drawn, and how large: its top left corner, and 1 for its
 * own size. */
struct tw_spot {
	double x, y, zoom;
};

/* How far `from` is from `to`. */
struct tw_spot tw_spot_away(struct tw_spot from, struct tw_spot to);

/* Where something is on its way to `to` that set off `away` from it, with
 * `left` (tw_slide_left()) of the way still to go. */
struct tw_spot tw_spot_at(struct tw_spot to, struct tw_spot away, double left);

/*
 * The part of something drawn at x,y at `zoom` that is on `monitor`, in its own
 * pixels, from its own corner. Never more than is there: a pixel that is only
 * partly on it is left out. Width or height 0 for nothing.
 */
struct tw_box tw_spot_trim(struct tw_box monitor, int x, int y, double zoom);

/*
 * Workspaces slide as one stack, each at an offset from where it is when it is
 * shown. Where the one coming in joins it: `step` (the monitor's height, below;
 * negative above) past the one it takes the place of, at `from`, and past any
 * of the `count` others at `offsets` still sliding out there.
 */
int tw_stack_join(const int *offsets, size_t count, int from, int step);

/*
 * How fast a touchpad swipe moves, in pixels per second. `speed` was the
 * estimate at the last event; the fingers have since moved `moved` pixels in
 * `dt` seconds. Each event's own speed is averaged into the estimate to
 * smooth out jitter. A gap of 0.1 s or more between events means the fingers
 * rested, so the estimate starts again from 0.
 */
double tw_swipe_speed(double speed, double moved, double dt);

/* The speed to glide on with when the fingers lift `dt` seconds after the
 * last movement: 0 if they had come to rest before lifting. */
double tw_swipe_release(double speed, double dt);

/*
 * Whether an output on battery should use a mode that refreshes `candidate`
 * mHz in place of one that refreshes `current` mHz: only a slower one, and
 * none slower than `floor_hz`. Rates count in whole Hz, because what a
 * monitor calls 60 Hz is 59.94 or 59.999, and trading one for the other
 * would blink the screen for no saving.
 */
bool tw_refresh_saves(int candidate, int current, int floor_hz);

/* What the power supplies say at one look. */
struct tw_supplies {
	bool battery; /* the machine has a battery of its own */
	bool mains;   /* something else supplies it: the charger, a USB-C port */
	int charge;   /* how full the fullest battery is, in percent; -1 if none says */
};

/* What tw remembers about a battery that is running down. */
struct tw_battery {
	bool warned; /* the warning has been given since the machine went on battery */
};

#define TW_BATTERY_WARN 1
#define TW_BATTERY_SWITCH 2 /* the machine went on battery or came off it */

/*
 * What a look at the power supplies calls for, as a set of the flags above.
 * Call with each look; `*on_battery` follows what the supplies say: on
 * battery when the machine has one and nothing else supplies it. Start from
 * a zeroed struct and `*on_battery` as the machine was found.
 *
 * On battery, with a charge to read, the warning is due once, at `warn_at`
 * or below; 0 never warns.
 */
int tw_power_look(bool *on_battery, struct tw_battery *battery,
	struct tw_supplies now, int warn_at);

/* Whether an output with this connector name is a laptop's own screen
 * (eDP, LVDS or DSI): the one its lid covers. */
bool tw_connector_builtin(const char *name);

/*
 * Whether an output rule's name is for this output: its connector ("eDP-1",
 * "HDMI-A-1"), or the monitor's own name as it gives it, "<make> <model>",
 * or "<make> <model> <serial>" to tell two alike apart. make, model and
 * serial may be NULL: a monitor that gives none has only its connector.
 */
bool tw_output_named(const char *rule, const char *connector,
	const char *make, const char *model, const char *serial);

/* What tw remembers about a laptop's lid. */
struct tw_lid {
	bool closed;
	int others; /* outputs other than the laptop's own screens, at the last look */
	bool owed;  /* a lock held back while the screens were off */
};

#define TW_LID_PANEL 1 /* the laptop's own screen is in use */
#define TW_LID_LOCK 2  /* lock the session */

/*
 * What a laptop's lid calls for, as a set of the flags above. Call whenever
 * the lid moves or an output comes or goes, with the lid's state and how
 * many of the laptop's own screens (`panels`) and other outputs (`others`)
 * there are now.
 *
 * The laptop's own screen is in use while the lid is open, and while it is
 * closed only if there is no other output, so that there is always a screen.
 * Locking is due when that screen becomes the only one behind a closed lid:
 * the lid closes with no other output, or the last other output goes away
 * while it is closed: nobody is at the machine. With another output the
 * user works on there. But while the screens are off (`dark`) an output
 * going away says nothing of who is there, as a monitor may disconnect by
 * itself in standby: the lock is then owed, and due once the lid opens with
 * still no other output, as on a laptop unplugged and carried off; an output
 * that comes back cancels it. Before any output has appeared nothing is due:
 * tw is starting, and which outputs are about to come is not known yet.
 */
int tw_lid_look(struct tw_lid *lid, bool closed, int panels, int others, bool dark);

#endif

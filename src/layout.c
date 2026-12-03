#include <math.h>
#include <string.h>

#include "layout.h"

int tw_column_width(int view_width, int gap, struct tw_fraction f) {
	int width = (view_width - gap) * f.num / f.den - gap;
	return width > 1 ? width : 1;
}

int tw_stack_height(int avail, int gap, int count, int index) {
	int each = (avail - (count - 1) * gap) / count;
	int height = index == count - 1 ? avail - (count - 1) * (each + gap) : each;
	return height > 1 ? height : 1;
}

int tw_view_fit(int view_x, int view_width, int col_x, int col_width, int gap) {
	int left = col_x - gap;
	int right = col_x + col_width + gap;

	/* A column wider than the output is shown from its left edge. */
	if (right - left >= view_width || left < view_x) {
		return left;
	}
	if (right > view_x + view_width) {
		return right - view_width;
	}
	return view_x;
}

int tw_view_clamp(int view_x, int view_width, int strip_width) {
	/* A strip that fits on the output may sit anywhere on it, so that its
	 * columns can be centred; a longer one never shows blank space past
	 * either end. */
	int min = strip_width < view_width ? strip_width - view_width : 0;
	int max = strip_width > view_width ? strip_width - view_width : 0;
	if (view_x > max) {
		view_x = max;
	}
	return view_x > min ? view_x : min;
}

int tw_view_center(int view_width, int col_x, int col_width) {
	return col_x + col_width / 2 - view_width / 2;
}

int tw_width_step(int permille, int step, int direction) {
	if (step < 1) {
		step = 1;
	}
	permille += direction < 0 ? -step : direction > 0 ? step : 0;
	if (permille < step) {
		permille = step;
	}
	return permille < 1000 ? permille : 1000;
}

int tw_width_fill(int view_width, int gap, int view_x, const int *widths, size_t count,
		size_t index) {
	int free = view_width - 2 * gap;
	int x = gap;
	for (size_t i = 0; i < count; i++) {
		if (i != index && x >= view_x && x + widths[i] <= view_x + view_width) {
			free -= widths[i] + gap;
		}
		x += widths[i] + gap;
	}
	int span = view_width - gap;
	if (span < 1) {
		return 1000;
	}
	int permille = (int)((long)(free + gap) * 1000 / span);
	return permille < 1 ? 1 : permille < 1000 ? permille : 1000;
}

bool tw_column_visible(int view_x, int view_width, int col_x, int col_width) {
	return col_x + col_width > view_x && col_x < view_x + view_width;
}

double tw_overview_zoom(struct tw_fraction zoom) {
	double z = zoom.den > 0 ? (double)zoom.num / zoom.den : 0.5;
	/* The same ceiling niri puts on it, so the shown workspace never
	 * covers the output. */
	if (z > 0.75) {
		z = 0.75;
	}
	return z > 0.0001 ? z : 0.0001;
}

/* Lays the cards out in rows for a block `avail` natural pixels wide: where
 * each card's top-left goes, with its row starting at x 0, and the height of
 * the whole. False if a card is wider than the block. */
static bool overview_rows(const struct tw_box *sizes, size_t count, int spacing,
		double avail, struct tw_box *at, int *height) {
	int x = 0, y = 0, row = 0;
	for (size_t i = 0; i < count; i++) {
		if (sizes[i].width <= 0 || sizes[i].height <= 0) {
			at[i] = (struct tw_box){0};
			continue;
		}
		if (sizes[i].width > avail) {
			return false;
		}
		if (x > 0 && x + sizes[i].width > avail) {
			y += row + spacing;
			x = 0;
			row = 0;
		}
		at[i] = (struct tw_box){x, y, sizes[i].width, sizes[i].height};
		x += sizes[i].width + spacing;
		row = sizes[i].height > row ? sizes[i].height : row;
	}
	*height = y + row;
	return true;
}

static bool overview_fits(struct tw_box full, const struct tw_box *sizes, size_t count,
		int spacing, double zoom, struct tw_box *at, int *height) {
	return overview_rows(sizes, count, spacing, full.width / zoom, at, height) &&
		*height * zoom <= full.height;
}

double tw_overview_pack(struct tw_box full, const struct tw_box *sizes, size_t count,
		int spacing, double max_zoom, struct tw_box *cells) {
	int height = 0;
	double zoom = max_zoom;
	if (full.width < 1 || full.height < 1 || max_zoom <= 0) {
		memset(cells, 0, count * sizeof(*cells));
		return max_zoom;
	}
	if (!overview_fits(full, sizes, count, spacing, zoom, cells, &height)) {
		/* Smaller until it fits: a zoom that fits is kept, one that does
		 * not is ruled out. */
		double low = 0;
		for (int i = 0; i < 30; i++) {
			double mid = (low + zoom) / 2;
			if (overview_fits(full, sizes, count, spacing, mid, cells, &height)) {
				low = mid;
			} else {
				zoom = mid;
			}
		}
		zoom = low > 0.0001 ? low : 0.0001;
		overview_fits(full, sizes, count, spacing, zoom, cells, &height);
	}

	double top = full.y + (full.height - height * zoom) / 2;
	for (size_t start = 0; start < count;) {
		if (cells[start].width <= 0) {
			start++;
			continue;
		}
		/* One row: the cards from here that share this one's top. */
		int row_y = cells[start].y, right = 0;
		size_t end = start;
		for (; end < count && (cells[end].width <= 0 || cells[end].y == row_y); end++) {
			if (cells[end].width > 0) {
				right = cells[end].x + cells[end].width;
			}
		}
		double left = full.x + (full.width - right * zoom) / 2;
		for (size_t i = start; i < end; i++) {
			if (cells[i].width <= 0) {
				continue;
			}
			int width = (int)lround(cells[i].width * zoom);
			int cell_height = (int)lround(cells[i].height * zoom);
			cells[i] = (struct tw_box){
				(int)lround(left + cells[i].x * zoom),
				(int)lround(top + cells[i].y * zoom),
				width > 1 ? width : 1, cell_height > 1 ? cell_height : 1,
			};
		}
		start = end;
	}
	return zoom;
}

struct tw_box tw_overview_map(struct tw_box box, struct tw_box cell, double zoom) {
	int x0 = cell.x + (int)lround(box.x * zoom);
	int y0 = cell.y + (int)lround(box.y * zoom);
	int x1 = cell.x + (int)lround((box.x + box.width) * zoom);
	int y1 = cell.y + (int)lround((box.y + box.height) * zoom);
	struct tw_box out = {x0, y0, x1 - x0, y1 - y0};
	if (out.width < 1) {
		out.width = 1;
	}
	if (out.height < 1) {
		out.height = 1;
	}
	return out;
}

int tw_overview_card_at(const struct tw_box *cells, size_t count, int x, int y) {
	for (size_t i = 0; i < count; i++) {
		if (x >= cells[i].x && x < cells[i].x + cells[i].width &&
				y >= cells[i].y && y < cells[i].y + cells[i].height) {
			return (int)i;
		}
	}
	return -1;
}

double tw_rubber(double over, double move, double span) {
	if (span <= 0 || over == 0 || (over < 0) != (move < 0)) {
		return move;
	}
	return move / (1.0 + fabs(over) / span);
}

void tw_spring_step(double *pos, double *vel, double target, double omega, double zeta,
		double dt) {
	if (zeta < 1.0) {
		/* Underdamped: x(t) = target + e^(-s t) (a cos(wd t) + c sin(wd t)). */
		double a = *pos - target;
		double s = zeta * omega, wd = omega * sqrt(1.0 - zeta * zeta);
		double c = (*vel + s * a) / wd;
		double decay = exp(-s * dt), cs = cos(wd * dt), sn = sin(wd * dt);
		double wave = a * cs + c * sn;
		*pos = target + decay * wave;
		*vel = decay * (wd * (c * cs - a * sn) - s * wave);
		return;
	}
	/* x(t) = target + (a + b t) e^(-omega t), with a and b from the state. */
	double a = *pos - target;
	double b = *vel + omega * a;
	double decay = exp(-omega * dt);
	*pos = target + (a + b * dt) * decay;
	*vel = (b - omega * (a + b * dt)) * decay;
}

bool tw_spring_settled(double pos, double vel, double target) {
	return fabs(pos - target) < 0.5 && fabs(vel) < 10.0;
}

double tw_slide_left(int64_t elapsed_ms, int duration_ms) {
	if (duration_ms <= 0 || elapsed_ms >= duration_ms) {
		return 0;
	}
	if (elapsed_ms <= 0) {
		return 1;
	}
	double rest = 1.0 - (double)elapsed_ms / duration_ms;
	return rest * rest * rest;
}

/* Libinput sends gesture events only while the fingers move. */
#define SWIPE_REST_S 0.1

double tw_swipe_speed(double speed, double moved, double dt) {
	if (dt <= 0) {
		return speed; /* the same event, split in two */
	}
	if (dt >= SWIPE_REST_S) {
		return 0;
	}
	return 0.5 * speed + 0.5 * moved / dt;
}

double tw_swipe_release(double speed, double dt) {
	return dt < SWIPE_REST_S ? speed : 0;
}

static int whole_hz(int mhz) {
	return (mhz + 500) / 1000;
}

bool tw_refresh_saves(int candidate, int current, int floor_hz) {
	return whole_hz(candidate) < whole_hz(current) && whole_hz(candidate) >= floor_hz;
}

int tw_power_look(bool *on_battery, struct tw_battery *battery,
		struct tw_supplies now, int warn_at) {
	int due = 0;
	if ((now.battery && !now.mains) != *on_battery) {
		*on_battery = !*on_battery;
		*battery = (struct tw_battery){0};
		due |= TW_BATTERY_SWITCH;
	}
	if (*on_battery && now.charge >= 0 && warn_at > 0 && now.charge <= warn_at &&
			!battery->warned) {
		battery->warned = true;
		due |= TW_BATTERY_WARN;
	}
	return due;
}

bool tw_connector_builtin(const char *name) {
	static const char *const prefixes[] = {"eDP-", "LVDS-", "DSI-"};
	for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
		if (strncmp(name, prefixes[i], strlen(prefixes[i])) == 0) {
			return true;
		}
	}
	return false;
}

/* Whether `name` starts with `word` and a space, or is `word`; *rest is what follows. */
static bool starts_with_word(const char *name, const char *word, const char **rest) {
	size_t length = strlen(word);
	if (strncmp(name, word, length) != 0 || (name[length] != ' ' && name[length] != '\0')) {
		return false;
	}
	*rest = name[length] == ' ' ? name + length + 1 : name + length;
	return true;
}

bool tw_output_named(const char *rule, const char *connector,
		const char *make, const char *model, const char *serial) {
	if (strcmp(rule, connector) == 0) {
		return true;
	}
	const char *rest;
	if (make == NULL || model == NULL || make[0] == '\0' || model[0] == '\0' ||
			!starts_with_word(rule, make, &rest) || !starts_with_word(rest, model, &rest)) {
		return false;
	}
	return *rest == '\0' || (serial != NULL && strcmp(rest, serial) == 0);
}

int tw_lid_look(struct tw_lid *lid, bool closed, int panels, int others) {
	/* The laptop's own screen is the only one, behind a closed lid. */
	bool alone = closed && others == 0 && panels > 0;
	bool was_alone = lid->closed && lid->others == 0;
	lid->closed = closed;
	lid->others = others;
	return (!closed || others == 0 ? TW_LID_PANEL : 0) |
		(alone && !was_alone ? TW_LID_LOCK : 0);
}

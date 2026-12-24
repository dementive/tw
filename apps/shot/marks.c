#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "marks.h"

uint8_t *(*marks_text)(const char *text, int size, const struct pick_box *part, int *width,
	int *height);

enum {
	history_most = 200,
	hide_least = 6,  /* pixels: a square of what covers something, at the least */
	hide_across = 5, /* and as many of them as fit in its shorter side */
};

/* --- One mark ---------------------------------------------------------------- */

struct mark *mark_new(enum mark_kind kind) {
	struct mark *mark = calloc(1, sizeof(*mark));
	if (mark != NULL) {
		mark->users = 1;
		mark->kind = kind;
	}
	return mark;
}

struct mark *mark_again(const struct mark *mark) {
	struct mark *again = mark_new(mark->kind);
	if (again == NULL) {
		return NULL;
	}
	*again = *mark;
	again->users = 1;
	again->points = NULL;
	again->text = mark->text != NULL ? strdup(mark->text) : NULL;
	bool short_of = mark->text != NULL && again->text == NULL;
	if (mark->count > 0) {
		/* Room as mark_point() counts it: to the next power of two. */
		size_t room = 32;
		while (room < mark->count) {
			room *= 2;
		}
		again->points = malloc(room * sizeof(*again->points));
		if (again->points != NULL) {
			memcpy(again->points, mark->points, mark->count * sizeof(*again->points));
		}
		short_of = short_of || again->points == NULL;
	}
	if (short_of) {
		mark_drop(again);
		return NULL;
	}
	return again;
}

struct mark *mark_use(struct mark *mark) {
	mark->users++;
	return mark;
}

void mark_drop(struct mark *mark) {
	if (mark != NULL && --mark->users == 0) {
		free(mark->points);
		free(mark->text);
		free(mark);
	}
}

bool mark_point(struct mark *mark, float x, float y) {
	if (mark->count == 0 || (mark->count >= 32 && (mark->count & (mark->count - 1)) == 0)) {
		size_t room = mark->count == 0 ? 32 : mark->count * 2;
		struct point *grown = realloc(mark->points, room * sizeof(*grown));
		if (grown == NULL) {
			return false;
		}
		mark->points = grown;
	}
	mark->points[mark->count++] = (struct point){x, y};
	return true;
}

void mark_move(struct mark *mark, float dx, float dy) {
	mark->from.x += dx;
	mark->from.y += dy;
	mark->to.x += dx;
	mark->to.y += dy;
	for (size_t i = 0; i < mark->count; i++) {
		mark->points[i].x += dx;
		mark->points[i].y += dy;
	}
}

/* An arrow's head, in widths of its line: how long, and how far to each side. */
static float head_length(const struct mark *mark) {
	float length = hypotf(mark->to.x - mark->from.x, mark->to.y - mark->from.y);
	float head = mark->width * 3.2f + 5;
	return head < length ? head : length;
}

static float number_radius(const struct mark *mark) {
	return mark->width * 0.78f;
}

/* With the ring around it. */
static float number_edge(const struct mark *mark) {
	return number_radius(mark) + mark->width * 0.08f;
}

struct pick_box mark_bounds(const struct mark *mark) {
	float left = fminf(mark->from.x, mark->to.x), right = fmaxf(mark->from.x, mark->to.x);
	float top = fminf(mark->from.y, mark->to.y), bottom = fmaxf(mark->from.y, mark->to.y);
	float over = mark->width / 2;
	int width = 0, height = 0;
	switch (mark->kind) {
	case MARK_PEN:
	case MARK_MARKER:
		for (size_t i = 0; i < mark->count; i++) {
			struct point at = mark->points[i];
			left = i == 0 || at.x < left ? at.x : left;
			right = i == 0 || at.x > right ? at.x : right;
			top = i == 0 || at.y < top ? at.y : top;
			bottom = i == 0 || at.y > bottom ? at.y : bottom;
		}
		break;
	case MARK_TEXT:
		if (marks_text != NULL && mark->text != NULL) {
			marks_text(mark->text, (int)mark->width, NULL, &width, &height);
		}
		left = mark->from.x;
		top = mark->from.y;
		right = left + (float)width;
		bottom = top + (float)height;
		over = 3;
		break;
	case MARK_NUMBER:
		left = right = mark->from.x;
		top = bottom = mark->from.y;
		over = number_edge(mark) + 2;
		break;
	case MARK_ARROW:
		over = head_length(mark);
		break;
	case MARK_HIDE:
		over = 0;
		break;
	case MARK_LINE:
	case MARK_BOX:
	case MARK_ELLIPSE:
		break;
	}
	int x = (int)floorf(left - over), y = (int)floorf(top - over);
	return (struct pick_box){x, y, (int)ceilf(right + over) - x, (int)ceilf(bottom + over) - y};
}

static float to_segment(float x, float y, struct point a, struct point b) {
	float dx = b.x - a.x, dy = b.y - a.y;
	float length = dx * dx + dy * dy;
	float along = length > 0 ? ((x - a.x) * dx + (y - a.y) * dy) / length : 0;
	along = along < 0 ? 0 : along > 1 ? 1 : along;
	return hypotf(x - a.x - along * dx, y - a.y - along * dy);
}

enum { ellipse_parts = 96 };

/* The outline of a box or an ellipse as a line, which ends where it began. */
static size_t outline(const struct mark *mark, struct point *points) {
	struct point a = mark->from, b = mark->to;
	if (mark->kind == MARK_BOX) {
		const struct point corners[] = {a, {b.x, a.y}, b, {a.x, b.y}, a};
		memcpy(points, corners, sizeof(corners));
		return 5;
	}
	for (int i = 0; i <= ellipse_parts; i++) {
		float turn = (float)(i % ellipse_parts) * 6.2831853f / ellipse_parts;
		points[i] = (struct point){(a.x + b.x) / 2 + (b.x - a.x) / 2 * cosf(turn),
			(a.y + b.y) / 2 + (b.y - a.y) / 2 * sinf(turn)};
	}
	return ellipse_parts + 1;
}

bool mark_hit(const struct mark *mark, float x, float y, float reach) {
	struct point points[ellipse_parts + 1];
	const struct point *line = points;
	size_t count = 0;
	switch (mark->kind) {
	case MARK_ARROW:
	case MARK_LINE:
		points[0] = mark->from;
		points[1] = mark->to;
		count = 2;
		break;
	case MARK_BOX:
	case MARK_ELLIPSE:
		count = outline(mark, points);
		break;
	case MARK_PEN:
	case MARK_MARKER:
		line = mark->points;
		count = mark->count;
		break;
	case MARK_TEXT:
	case MARK_NUMBER:
	case MARK_HIDE: {
		struct pick_box box = mark_bounds(mark);
		return x >= (float)box.x - reach && y >= (float)box.y - reach &&
			x < (float)(box.x + box.width) + reach && y < (float)(box.y + box.height) + reach;
	}
	}
	for (size_t i = 0; i < count; i++) {
		if (to_segment(x, y, line[i], line[i + 1 < count ? i + 1 : i]) <= mark->width / 2 + reach) {
			return true;
		}
	}
	return false;
}

static uint32_t light_of(uint32_t pixel) {
	return ((pixel >> 16 & 0xff) * 2 + (pixel >> 8 & 0xff) * 5 + (pixel & 0xff)) / 8;
}

/* Most of what is along its line and a little beside it. */
static void marker_look(struct mark *mark, const uint32_t *pixels, int stride, int width,
		int height) {
	long lights = 0, darks = 0;
	for (size_t i = 0; i + 1 < mark->count || i == 0; i++) {
		struct point a = mark->points[i], b = mark->points[i + 1 < mark->count ? i + 1 : i];
		for (int part = 0; part < 16 * 5; part++) {
			float along = (float)(part % 16) / 16;
			int x = (int)(a.x + (b.x - a.x) * along);
			int y = (int)(a.y + (b.y - a.y) * along + mark->width * ((float)(part / 16) / 5 - 0.4f));
			if (x >= 0 && y >= 0 && x < width && y < height) {
				bool light = light_of(pixels[(size_t)y * (size_t)stride + (size_t)x]) > 110;
				lights += light;
				darks += !light;
			}
		}
	}
	mark->on_dark = darks > lights;
}

static void hide_look(struct mark *mark, const uint32_t *pixels, int stride, int width, int height) {
	struct pick_box box = pick_clip(mark_bounds(mark), width, height);
	/* Counted roughly, four bits of each part of a colour; what is handed on
	 * is as rough. */
	uint32_t *counts = calloc(4096, sizeof(*counts));
	mark->hidden[0] = 0x808080;
	mark->hidden[1] = 0xa0a0a0;
	if (counts == NULL || box.width == 0) {
		free(counts);
		return;
	}
	for (int y = box.y; y < box.y + box.height; y++) {
		for (int x = box.x; x < box.x + box.width; x++) {
			uint32_t pixel = pixels[(size_t)y * (size_t)stride + (size_t)x];
			counts[(pixel >> 12 & 0xf00) | (pixel >> 8 & 0xf0) | (pixel >> 4 & 0xf)]++;
		}
	}
	for (int pass = 0; pass < 2; pass++) {
		uint32_t most = 0;
		for (uint32_t i = 1; i < 4096; i++) {
			most = counts[i] > counts[most] ? i : most;
		}
		uint32_t color = (most & 0xf00) << 12 | (most & 0xf0) << 8 | (most & 0xf) << 4;
		mark->hidden[pass] = counts[most] > 0 ? color | 0x080808 :
			(mark->hidden[0] ^ 0x303030);
		/* The next is to be another colour, and not a shade of this one. */
		for (uint32_t i = 0; i < 4096; i++) {
			int apart = abs((int)(i >> 8) - (int)(most >> 8)) +
				abs((int)(i >> 4 & 15) - (int)(most >> 4 & 15)) +
				abs((int)(i & 15) - (int)(most & 15));
			counts[i] = apart <= 6 ? 0 : counts[i];
		}
	}
	free(counts);
}

void mark_look(struct mark *mark, const uint32_t *pixels, int stride, int width, int height) {
	if (mark->kind == MARK_HIDE) {
		hide_look(mark, pixels, stride, width, height);
	} else if (mark->kind == MARK_MARKER && mark->count > 0) {
		marker_look(mark, pixels, stride, width, height);
	}
}

/* --- What was ------------------------------------------------------------------ */

static void marks_free(struct marks *marks) {
	for (size_t i = 0; i < marks->count; i++) {
		mark_drop(marks->all[i]);
	}
	free(marks->all);
	*marks = (struct marks){0};
}

bool history_begin(struct history *history, struct pick_box crop) {
	*history = (struct history){0};
	history->steps = calloc(16, sizeof(*history->steps));
	if (history->steps == NULL) {
		return false;
	}
	history->room = 16;
	history->count = 1;
	history->steps[0].crop = crop;
	return true;
}

void history_end(struct history *history) {
	for (size_t i = 0; i < history->count; i++) {
		marks_free(&history->steps[i]);
	}
	free(history->steps);
	*history = (struct history){0};
}

const struct marks *history_now(const struct history *history) {
	return &history->steps[history->at];
}

/* A step after the present one that is the same but for a place for one more
 * mark, or NULL. What had been undone is gone with it. */
static struct marks *history_step(struct history *history) {
	while (history->count > history->at + 1) {
		marks_free(&history->steps[--history->count]);
	}
	if (history->count == history_most) {
		marks_free(&history->steps[0]);
		memmove(history->steps, history->steps + 1, (--history->count) * sizeof(*history->steps));
		history->at--;
	}
	if (history->count == history->room) {
		struct marks *grown = realloc(history->steps, history->room * 2 * sizeof(*grown));
		if (grown == NULL) {
			return NULL;
		}
		history->steps = grown;
		history->room *= 2;
	}
	const struct marks *now = &history->steps[history->at];
	struct marks next = {.count = now->count, .crop = now->crop, .serial = ++history->made};
	next.all = malloc((now->count + 1) * sizeof(struct mark *));
	if (next.all == NULL) {
		return NULL;
	}
	for (size_t i = 0; i < now->count; i++) {
		next.all[i] = mark_use(now->all[i]);
	}
	history->steps[++history->at] = next;
	history->count++;
	return &history->steps[history->at];
}

bool history_add(struct history *history, struct mark *mark) {
	struct marks *next = mark != NULL ? history_step(history) : NULL;
	if (next == NULL) {
		mark_drop(mark);
		return false;
	}
	next->all[next->count++] = mark;
	return true;
}

bool history_replace(struct history *history, size_t at, struct mark *mark) {
	struct marks *next = mark != NULL ? history_step(history) : NULL;
	if (next == NULL) {
		mark_drop(mark);
		return false;
	}
	mark_drop(next->all[at]);
	next->all[at] = mark;
	return true;
}

bool history_amend(struct history *history, size_t at, struct mark *mark) {
	struct marks *now = &history->steps[history->at];
	if (mark == NULL) {
		return false;
	}
	mark_drop(now->all[at]);
	now->all[at] = mark;
	now->serial = ++history->made;
	return true;
}

bool history_remove(struct history *history, size_t at) {
	struct marks *next = history_step(history);
	if (next == NULL) {
		return false;
	}
	mark_drop(next->all[at]);
	next->count--;
	memmove(next->all + at, next->all + at + 1, (next->count - at) * sizeof(struct mark *));
	return true;
}

bool history_crop(struct history *history, struct pick_box crop) {
	struct marks *next = history_step(history);
	if (next == NULL) {
		return false;
	}
	next->crop = crop;
	return true;
}

bool history_undo(struct history *history) {
	if (history->at == 0) {
		return false;
	}
	history->at--;
	return true;
}

bool history_redo(struct history *history) {
	if (history->at + 1 >= history->count) {
		return false;
	}
	history->at++;
	return true;
}

/* --- Drawing -------------------------------------------------------------------- */

static uint32_t mixed(uint32_t under, uint32_t over, uint32_t alpha) {
	uint32_t out = 0;
	for (int shift = 0; shift < 24; shift += 8) {
		uint32_t a = under >> shift & 0xff, b = over >> shift & 0xff;
		out |= (a * (255 - alpha) + b * alpha + 127) / 255 << shift;
	}
	return out;
}

/* A part of a sheet, and how much of each of its pixels is covered. A line is
 * laid here whole before it is blended, so that it is not twice as dark where
 * it crosses itself. */
struct cover {
	struct pick_box box;
	uint8_t *amount;
};

static bool cover_begin(const struct sheet *sheet, struct cover *cover, float left, float top,
		float right, float bottom) {
	double scale = sheet->scale;
	int x = (int)floor(left * scale - sheet->x) - 1, y = (int)floor(top * scale - sheet->y) - 1;
	int x1 = (int)ceil(right * scale - sheet->x) + 1, y1 = (int)ceil(bottom * scale - sheet->y) + 1;
	cover->box = pick_clip((struct pick_box){x, y, x1 - x, y1 - y}, sheet->width, sheet->height);
	cover->amount = cover->box.width > 0 ?
		calloc((size_t)cover->box.width * (size_t)cover->box.height, 1) : NULL;
	return cover->amount != NULL;
}

static uint8_t *cover_row(const struct cover *cover, int y) {
	return cover->amount + (size_t)(y - cover->box.y) * (size_t)cover->box.width - cover->box.x;
}

static void cover_line(const struct sheet *sheet, struct cover *cover, struct point a,
		struct point b, float width) {
	/* In the sheet's pixels, whose middles are at the halves. */
	float scale = (float)sheet->scale;
	a = (struct point){(float)(a.x * scale - sheet->x), (float)(a.y * scale - sheet->y)};
	b = (struct point){(float)(b.x * scale - sheet->x), (float)(b.y * scale - sheet->y)};
	float half = fmaxf(width * scale / 2, 0.5f);
	struct pick_box part = {
		(int)floorf(fminf(a.x, b.x) - half) - 1, (int)floorf(fminf(a.y, b.y) - half) - 1, 0, 0,
	};
	int right = (int)ceilf(fmaxf(a.x, b.x) + half) + 1;
	int bottom = (int)ceilf(fmaxf(a.y, b.y) + half) + 1;
	int left = part.x > cover->box.x ? part.x : cover->box.x;
	int top = part.y > cover->box.y ? part.y : cover->box.y;
	right = right < cover->box.x + cover->box.width ? right : cover->box.x + cover->box.width;
	bottom = bottom < cover->box.y + cover->box.height ? bottom : cover->box.y + cover->box.height;
	for (int y = top; y < bottom; y++) {
		uint8_t *row = cover_row(cover, y);
		for (int x = left; x < right; x++) {
			float in = half + 0.5f - to_segment((float)x + 0.5f, (float)y + 0.5f, a, b);
			uint8_t amount = in >= 1 ? 255 : in <= 0 ? 0 : (uint8_t)(in * 255);
			row[x] = amount > row[x] ? amount : row[x];
		}
	}
}

/* Ink on paper leaves what is dark dark; on a dark page it lights the page up
 * and leaves what is light. */
static uint32_t inked(uint32_t under, uint32_t color, bool on_dark) {
	if (on_dark) {
		return mixed(under, color, 110 * (255 - light_of(under)) / 255);
	}
	uint32_t ink = mixed(color, 0xffffff, 90), out = 0;
	for (int shift = 0; shift < 24; shift += 8) {
		out |= ((under >> shift & 0xff) * (ink >> shift & 0xff) / 255) << shift;
	}
	return out;
}

enum paint { PLAIN_PAINT, INK, LIGHT };

static void cover_blend(const struct sheet *sheet, struct cover *cover, uint32_t color,
		enum paint paint) {
	for (int y = cover->box.y; y < cover->box.y + cover->box.height; y++) {
		const uint8_t *row = cover_row(cover, y);
		uint32_t *out = sheet->pixels + (size_t)y * (size_t)sheet->stride;
		for (int x = cover->box.x; x < cover->box.x + cover->box.width; x++) {
			if (row[x] != 0) {
				uint32_t over = paint == PLAIN_PAINT ? color :
					inked(out[x], color, paint == LIGHT);
				out[x] = 0xff000000 | mixed(out[x], over, row[x]);
			}
		}
	}
	free(cover->amount);
	cover->amount = NULL;
}

static void line_draw(const struct sheet *sheet, const struct point *points, size_t count,
		float width, uint32_t color, enum paint paint) {
	if (count == 0) {
		return;
	}
	float left = points[0].x, right = left, top = points[0].y, bottom = top;
	for (size_t i = 1; i < count; i++) {
		left = fminf(left, points[i].x);
		right = fmaxf(right, points[i].x);
		top = fminf(top, points[i].y);
		bottom = fmaxf(bottom, points[i].y);
	}
	float half = fmaxf(width / 2, 0.5f / (float)sheet->scale);
	struct cover cover;
	if (!cover_begin(sheet, &cover, left - half, top - half, right + half, bottom + half)) {
		return;
	}
	for (size_t i = 0; i + 1 < count || i == 0; i++) {
		cover_line(sheet, &cover, points[i], points[i + 1 < count ? i + 1 : i], width);
	}
	cover_blend(sheet, &cover, color, paint);
}

void sheet_line(const struct sheet *sheet, const struct point *points, size_t count, float width,
		uint32_t color) {
	line_draw(sheet, points, count, width, color, PLAIN_PAINT);
}

void sheet_disc(const struct sheet *sheet, struct point middle, float radius, uint32_t color) {
	line_draw(sheet, &middle, 1, radius * 2, color, PLAIN_PAINT);
}

void sheet_shape(const struct sheet *sheet, const struct point *corners, size_t count,
		uint32_t color) {
	float left = corners[0].x, right = left, top = corners[0].y, bottom = top;
	for (size_t i = 1; i < count; i++) {
		left = fminf(left, corners[i].x);
		right = fmaxf(right, corners[i].x);
		top = fminf(top, corners[i].y);
		bottom = fmaxf(bottom, corners[i].y);
	}
	struct cover cover;
	if (!cover_begin(sheet, &cover, left, top, right, bottom)) {
		return;
	}
	for (int y = cover.box.y; y < cover.box.y + cover.box.height; y++) {
		uint8_t *row = cover_row(&cover, y);
		for (int x = cover.box.x; x < cover.box.x + cover.box.width; x++) {
			/* Sixteen points of the pixel, each inside or not. */
			int in = 0;
			for (int i = 0; i < 16; i++) {
				float px = (float)((x + 0.125 + i % 4 * 0.25 + sheet->x) / sheet->scale);
				float py = (float)((y + 0.125 + i / 4 * 0.25 + sheet->y) / sheet->scale);
				bool inside = false;
				for (size_t a = 0, b = count - 1; a < count; b = a++) {
					if ((corners[a].y > py) != (corners[b].y > py) &&
							px < (corners[b].x - corners[a].x) * (py - corners[a].y) /
							(corners[b].y - corners[a].y) + corners[a].x) {
						inside = !inside;
					}
				}
				in += inside;
			}
			row[x] = (uint8_t)(in * 255 / 16);
		}
	}
	cover_blend(sheet, &cover, color, PLAIN_PAINT);
}

static bool dark(uint32_t color) {
	return (color >> 16 & 0xff) * 299 + (color >> 8 & 0xff) * 587 + (color & 0xff) * 114 < 150000;
}

/* Text, with an edge of the opposite around it, `edge` pixels of the sheet wide:
 * it is read on anything. */
static void text_draw_at(const struct sheet *sheet, const char *text, int size, double x, double y,
		uint32_t color, int edge) {
	int width = 0, height = 0;
	if (marks_text == NULL || size <= 0) {
		return;
	}
	marks_text(text, size, NULL, &width, &height);
	int left = (int)lround(x - sheet->x), top = (int)lround(y - sheet->y);
	uint32_t around = dark(color) ? 0xffffff : 0x1a1a1a;
	struct pick_box box = pick_clip((struct pick_box){left - edge, top - edge, width + edge * 2,
		height + edge * 2}, sheet->width, sheet->height);
	/* As much of the text as is seen, and what the edge beside that is of. */
	int first_x = box.x - left - edge, first_y = box.y - top - edge;
	first_x = first_x < 0 ? 0 : first_x;
	first_y = first_y < 0 ? 0 : first_y;
	int end_x = box.x + box.width - left + edge, end_y = box.y + box.height - top + edge;
	const struct pick_box part = {first_x, first_y, (end_x < width ? end_x : width) - first_x,
		(end_y < height ? end_y : height) - first_y};
	uint8_t *amount = box.width > 0 && box.height > 0 && part.width > 0 && part.height > 0 ?
		marks_text(text, size, &part, &width, &height) : NULL;
	if (amount == NULL) {
		return;
	}
	left += part.x;
	top += part.y;
	for (int row = box.y; row < box.y + box.height && box.width > 0; row++) {
		uint32_t *out = sheet->pixels + (size_t)row * (size_t)sheet->stride;
		for (int column = box.x; column < box.x + box.width; column++) {
			int ty = row - top, tx = column - left;
			uint32_t near = 0;
			for (int dy = -edge; dy <= edge && edge > 0; dy++) {
				for (int dx = -edge; dx <= edge; dx++) {
					if (dx * dx + dy * dy > edge * edge + 1 || ty + dy < 0 || ty + dy >= part.height ||
							tx + dx < 0 || tx + dx >= part.width) {
						continue;
					}
					uint8_t there = amount[(ty + dy) * part.width + tx + dx];
					near = there > near ? there : near;
				}
			}
			if (near > 0) {
				out[column] = 0xff000000 | mixed(out[column], around, near * 220 / 255);
			}
			uint32_t here = ty >= 0 && ty < part.height && tx >= 0 && tx < part.width ?
				amount[ty * part.width + tx] : 0;
			if (here > 0) {
				out[column] = 0xff000000 | mixed(out[column], color, here);
			}
		}
	}
	free(amount);
}

static uint32_t chance(uint32_t seed, uint32_t x, uint32_t y) {
	uint32_t hash = seed ^ x * 0x9e3779b1u ^ y * 0x85ebca77u;
	hash = (hash ^ hash >> 15) * 0x2c1b3c6du;
	hash = (hash ^ hash >> 12) * 0x297a2d39u;
	return hash ^ hash >> 15;
}

/* Squares of the two colours, mixed by chance. */
static void hide_draw(const struct sheet *sheet, const struct mark *mark) {
	struct pick_box box = mark_bounds(mark);
	int least = box.width < box.height ? box.width : box.height;
	int square = least / hide_across > hide_least ? least / hide_across : hide_least;
	/* Made smaller it does not seem to cover more than it does. */
	int left = (int)ceil(box.x * sheet->scale - sheet->x);
	int top = (int)ceil(box.y * sheet->scale - sheet->y);
	int right = (int)floor((box.x + box.width) * sheet->scale - sheet->x);
	int bottom = (int)floor((box.y + box.height) * sheet->scale - sheet->y);
	if (right <= left || bottom <= top) {
		return;
	}
	struct pick_box part = pick_clip((struct pick_box){left, top, right - left, bottom - top},
		sheet->width, sheet->height);
	for (int y = part.y; y < part.y + part.height && part.width > 0; y++) {
		int at_y = (int)((y + 0.5 + sheet->y) / sheet->scale) - box.y;
		for (int x = part.x; x < part.x + part.width; x++) {
			int at_x = (int)((x + 0.5 + sheet->x) / sheet->scale) - box.x;
			uint32_t amount = chance(mark->seed, (uint32_t)(at_x < 0 ? 0 : at_x / square),
				(uint32_t)(at_y < 0 ? 0 : at_y / square)) % 160;
			sheet->pixels[(size_t)y * (size_t)sheet->stride + (size_t)x] = 0xff000000 |
				mixed(mark->hidden[0], mark->hidden[1], amount);
		}
	}
}

void mark_draw(const struct sheet *sheet, const struct mark *mark) {
	struct point points[ellipse_parts + 1];
	switch (mark->kind) {
	case MARK_ARROW: {
		float dx = mark->to.x - mark->from.x, dy = mark->to.y - mark->from.y;
		float length = hypotf(dx, dy), head = head_length(mark), side = head * 0.52f;
		if (length < 1) {
			return;
		}
		dx /= length;
		dy /= length;
		struct point neck = {mark->to.x - dx * head, mark->to.y - dy * head};
		points[0] = mark->from;
		/* The line ends inside the head, whose back is drawn in a little. */
		points[1] = (struct point){neck.x + dx * head * 0.3f, neck.y + dy * head * 0.3f};
		sheet_line(sheet, points, 2, mark->width, mark->color);
		const struct point corners[] = {mark->to, {neck.x - dy * side, neck.y + dx * side},
			{neck.x + dx * head * 0.2f, neck.y + dy * head * 0.2f},
			{neck.x + dy * side, neck.y - dx * side}};
		sheet_shape(sheet, corners, 4, mark->color);
		break;
	}
	case MARK_LINE:
		points[0] = mark->from;
		points[1] = mark->to;
		sheet_line(sheet, points, 2, mark->width, mark->color);
		break;
	case MARK_BOX:
	case MARK_ELLIPSE:
		sheet_line(sheet, points, outline(mark, points), mark->width, mark->color);
		break;
	case MARK_PEN:
	case MARK_MARKER:
		line_draw(sheet, mark->points, mark->count, mark->width, mark->color,
			mark->kind == MARK_PEN ? PLAIN_PAINT : mark->on_dark ? LIGHT : INK);
		break;
	case MARK_TEXT:
		if (mark->text != NULL) {
			int edge = (int)lround(mark->width * sheet->scale / 14);
			text_draw_at(sheet, mark->text, (int)lround(mark->width * sheet->scale),
				mark->from.x * sheet->scale, mark->from.y * sheet->scale, mark->color,
				edge > 4 ? 4 : edge);
		}
		break;
	case MARK_NUMBER: {
		char text[16];
		int length = 0, width = 0, height = 0;
		for (int left = mark->number, unit = left >= 100 ? 100 : left >= 10 ? 10 : 1; unit > 0;
				unit /= 10) {
			text[length++] = (char)('0' + left / unit % 10);
		}
		text[length] = '\0';
		uint32_t on = dark(mark->color) || mark->color == 0xe5322d ? 0xffffff : 0x1a1a1a;
		int size = (int)lround(mark->width * sheet->scale * (length > 2 ? 0.7 : 0.95));
		sheet_disc(sheet, mark->from, number_edge(mark), on);
		sheet_disc(sheet, mark->from, number_radius(mark), mark->color);
		if (marks_text != NULL && size > 0) {
			marks_text(text, size, NULL, &width, &height);
			text_draw_at(sheet, text, size, mark->from.x * sheet->scale - width / 2.0,
				mark->from.y * sheet->scale - height / 2.0, on, 0);
		}
		break;
	}
	case MARK_HIDE:
		hide_draw(sheet, mark);
		break;
	}
}

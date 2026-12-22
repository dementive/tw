#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image.h"
#include "ui.h"

static struct picture *canvas;
static int scale = 120;
static int font_now; /* as ui_font() was last given it */

void ui_begin(struct picture *picture, int new_scale) {
	canvas = picture;
	scale = new_scale;
}

int ui_px(int logical) {
	return (logical * scale + (logical < 0 ? -60 : 60)) / 120;
}

/* --- Rectangles -------------------------------------------------------------- */

static uint32_t mix(uint32_t under, uint32_t over, int alpha) {
	uint32_t mixed = 0;
	for (int shift = 0; shift < 24; shift += 8) {
		uint32_t a = under >> shift & 0xff, b = over >> shift & 0xff;
		mixed |= (uint32_t)((a * (uint32_t)(255 - alpha) + b * (uint32_t)alpha + 127) / 255) << shift;
	}
	return mixed;
}

/* The part of a rectangle in physical pixels that is on the picture. */
static bool clip(int *x, int *y, int *width, int *height) {
	int right = *x + *width, bottom = *y + *height;
	*x = *x < 0 ? 0 : *x;
	*y = *y < 0 ? 0 : *y;
	right = right > canvas->width ? canvas->width : right;
	bottom = bottom > canvas->height ? canvas->height : bottom;
	*width = right - *x;
	*height = bottom - *y;
	return *width > 0 && *height > 0;
}

void ui_fill(int x, int y, int width, int height, uint32_t colour) {
	int px = ui_px(x), py = ui_px(y);
	int pw = ui_px(x + width) - px, ph = ui_px(y + height) - py;
	if (clip(&px, &py, &pw, &ph)) {
		picture_fill(canvas, px, py, pw, ph, colour);
	}
}

void ui_blend(int x, int y, int width, int height, uint32_t colour, int alpha) {
	int px = ui_px(x), py = ui_px(y);
	int pw = ui_px(x + width) - px, ph = ui_px(y + height) - py;
	if (!clip(&px, &py, &pw, &ph)) {
		return;
	}
	for (int row = py; row < py + ph; row++) {
		for (int column = px; column < px + pw; column++) {
			uint32_t *pixel = &canvas->pixels[row * canvas->width + column];
			*pixel = mix(*pixel, colour, alpha);
		}
	}
}

void ui_round(int x, int y, int width, int height, int radius, uint32_t colour, int alpha) {
	int px = ui_px(x), py = ui_px(y);
	int pw = ui_px(x + width) - px, ph = ui_px(y + height) - py;
	int r = ui_px(radius);
	if (r * 2 > pw) {
		r = pw / 2;
	}
	if (r * 2 > ph) {
		r = ph / 2;
	}
	int left = px, top = py;
	if (!clip(&px, &py, &pw, &ph)) {
		return;
	}
	for (int row = py; row < py + ph; row++) {
		for (int column = px; column < px + pw; column++) {
			/* How far inside the corner's circle, in 1/4 pixels, for the
			 * four corners: a straight edge elsewhere. */
			int cover = 255;
			int dx = column - left, dy = row - top;
			int full_w = ui_px(x + width) - left, full_h = ui_px(y + height) - top;
			int cx = dx < r ? r - dx : dx >= full_w - r ? dx - (full_w - r - 1) : 0;
			int cy = dy < r ? r - dy : dy >= full_h - r ? dy - (full_h - r - 1) : 0;
			if (cx > 0 && cy > 0) {
				/* Distance from the circle's centre, against the radius. */
				long d2 = (long)(2 * cx - 1) * (2 * cx - 1) + (long)(2 * cy - 1) * (2 * cy - 1);
				long r2 = (long)(2 * r) * (2 * r);
				if (d2 > r2) {
					long edge = (long)(2 * r + 2) * (2 * r + 2);
					cover = d2 >= edge ? 0 : (int)(255 * (edge - d2) / (edge - r2));
				}
			}
			if (cover > 0) {
				uint32_t *pixel = &canvas->pixels[row * canvas->width + column];
				*pixel = mix(*pixel, colour, alpha * cover / 255);
			}
		}
	}
}

void ui_frame(int x, int y, int width, int height, uint32_t colour) {
	ui_fill(x, y, width, 1, colour);
	ui_fill(x, y + height - 1, width, 1, colour);
	ui_fill(x, y, 1, height, colour);
	ui_fill(x + width - 1, y, 1, height, colour);
}

void ui_image(int x, int y, int width, int height, const struct image *image, int alpha) {
	if (image == NULL || alpha <= 0) {
		return;
	}
	/* In the middle of the box, to the pixel. */
	int left = ui_px(x) + (ui_px(x + width) - ui_px(x) - image->width) / 2;
	int top = ui_px(y) + (ui_px(y + height) - ui_px(y) - image->height) / 2;
	for (int row = 0; row < image->height; row++) {
		int at_y = top + row;
		if (at_y < 0 || at_y >= canvas->height) {
			continue;
		}
		for (int column = 0; column < image->width; column++) {
			int at_x = left + column;
			uint32_t pixel = image->pixels[row * image->width + column];
			int cover = (int)(pixel >> 24) * alpha / 255;
			if (cover == 0 || at_x < 0 || at_x >= canvas->width) {
				continue;
			}
			uint32_t *under = &canvas->pixels[at_y * canvas->width + at_x];
			*under = cover == 255 ? (pixel & 0xffffff) : mix(*under, pixel & 0xffffff, cover);
		}
	}
}

void ui_fill_px(int x, int y, int width, int height, uint32_t colour) {
	if (clip(&x, &y, &width, &height)) {
		picture_fill(canvas, x, y, width, height, colour);
	}
}

void ui_blend_px(int x, int y, int width, int height, uint32_t colour, int alpha) {
	if (!clip(&x, &y, &width, &height)) {
		return;
	}
	for (int row = y; row < y + height; row++) {
		for (int column = x; column < x + width; column++) {
			uint32_t *pixel = &canvas->pixels[row * canvas->width + column];
			*pixel = mix(*pixel, colour, alpha);
		}
	}
}

int ui_run_px(int x, int y, const char *text, size_t length, uint32_t colour) {
	return text_draw(canvas, x, y + font_ascent(), text, length, false, colour);
}

int ui_run_width64(const char *text, size_t length) {
	int pen = 0;
	for (const char *at = text; at < text + length;) {
		pen += text_advance(text_character(&at));
	}
	return pen;
}

int ui_cell64(void) {
	return text_advance('0');
}

struct picture *ui_canvas(void) {
	return canvas;
}

int ui_width_px(void) {
	return canvas->width;
}

int ui_height_px(void) {
	return canvas->height;
}

/* --- Text -------------------------------------------------------------------- */

void ui_font(int size) {
	font_now = size;
	font_size_set(ui_px(size));
}

int ui_line_height(void) {
	return (font_line_height() * 120 + scale - 1) / scale;
}

/* 64ths of a physical pixel to logical pixels, rounded up. */
static int logical(int sixty_fourths) {
	return (int)(((long)sixty_fourths * 120 + 64L * scale - 1) / (64L * scale));
}

static int physical64(int logical_px) {
	return (int)((long)logical_px * scale * 64 / 120);
}

int ui_text_width(const char *text, size_t length) {
	int pen = 0;
	for (const char *at = text; at < text + length;) {
		pen += text_advance(text_character(&at));
	}
	return logical(pen);
}

static int baseline(int y) {
	return ui_px(y) + font_ascent();
}

int ui_text(int x, int y, const char *text, int max_width, uint32_t colour) {
	size_t length = strlen(text);
	bool cut = false;
	if (ui_text_width(text, length) > max_width) {
		int room = max_width - ui_text_width("\xe2\x80\xa6", 3);
		length = room > 0 ? text_fit(text, physical64(room), false) : 0;
		cut = true;
	}
	int end = text_draw(canvas, ui_px(x), baseline(y), text, length, cut, colour);
	return logical((end - ui_px(x)) * 64);
}

int ui_text_right(int right, int y, const char *text, int max_width, uint32_t colour) {
	size_t length = strlen(text);
	if (ui_text_width(text, length) <= max_width) {
		return ui_text(right - ui_text_width(text, length), y, text, max_width, colour);
	}
	/* Drop characters from the start until "…" and the rest fit. */
	int room = max_width - ui_text_width("\xe2\x80\xa6", 3);
	const char *from = text;
	while (*from != '\0' && ui_text_width(from, strlen(from)) > room) {
		text_character(&from);
	}
	int width = ui_text_width("\xe2\x80\xa6", 3) + ui_text_width(from, strlen(from));
	int x = right - width;
	int end = text_draw(canvas, ui_px(x), baseline(y), "\xe2\x80\xa6", 3, false, colour);
	text_draw(canvas, end, baseline(y), from, strlen(from), false, colour);
	return width;
}

int ui_text_wrapped(int x_centre, int y, const char *text, int width, int lines, uint32_t colour) {
	int drawn = 0;
	int step = ui_line_height();
	int dots = ui_text_width("\xe2\x80\xa6", 3);
	while (*text != '\0' && drawn < lines) {
		size_t fit = text_fit(text, physical64(width), true);
		if (fit == 0) {
			break;
		}
		int top = y + drawn * step;
		if (drawn == lines - 1 && fit < strlen(text)) {
			/* The last line that is allowed, with more to come: cut. */
			size_t cut = text_fit(text, physical64(width - dots), false);
			int w = ui_text_width(text, cut) + dots;
			text_draw(canvas, ui_px(x_centre - w / 2), baseline(top), text, cut, true, colour);
			drawn++;
			break;
		}
		int w = ui_text_width(text, fit);
		text_draw(canvas, ui_px(x_centre - w / 2), baseline(top), text, fit, false, colour);
		drawn++;
		text += fit;
		while (*text == ' ' || *text == '\n') {
			text++;
		}
	}
	return drawn;
}

int ui_text_lines(const char *text, int width, int lines) {
	int count = 0;
	while (*text != '\0' && count < lines) {
		size_t fit = text_fit(text, physical64(width), true);
		if (fit == 0) {
			break;
		}
		count++;
		text += fit;
		while (*text == ' ' || *text == '\n') {
			text++;
		}
	}
	return count;
}

/* --- The text field ---------------------------------------------------------- */

static size_t char_start(const struct field *field, size_t at, int direction) {
	if (direction < 0) {
		while (at > 0 && ((unsigned char)field->text[--at] & 0xc0) == 0x80) {
		}
		return at;
	}
	if (at < field->length) {
		at++;
		while (at < field->length && ((unsigned char)field->text[at] & 0xc0) == 0x80) {
			at++;
		}
	}
	return at;
}

/* A letter of a word: names and paths part at spaces, dots and slashes. */
static bool word_byte(unsigned char byte) {
	return byte >= 0x80 || isalnum(byte);
}

/* Where the word that begins or ends from `at` onwards does, in `direction`. */
static size_t word_end(const struct field *field, size_t at, int direction) {
	if (direction < 0) {
		while (at > 0 && !word_byte((unsigned char)field->text[at - 1])) {
			at--;
		}
		while (at > 0 && word_byte((unsigned char)field->text[at - 1])) {
			at--;
		}
		return at;
	}
	while (at < field->length && !word_byte((unsigned char)field->text[at])) {
		at++;
	}
	while (at < field->length && word_byte((unsigned char)field->text[at])) {
		at++;
	}
	return at;
}

void field_set(struct field *field, const char *text) {
	snprintf(field->text, sizeof(field->text), "%s", text);
	field->length = strlen(field->text);
	field->cursor = field->selected = field->length;
}

static void field_delete_selection(struct field *field) {
	size_t from = field->cursor < field->selected ? field->cursor : field->selected;
	size_t to = field->cursor < field->selected ? field->selected : field->cursor;
	memmove(field->text + from, field->text + to, field->length - to + 1);
	field->length -= to - from;
	field->cursor = field->selected = from;
}

void field_insert(struct field *field, const char *text) {
	if (field->cursor != field->selected) {
		field_delete_selection(field);
	}
	size_t add = strlen(text);
	if (field->length + add >= sizeof(field->text)) {
		return;
	}
	memmove(field->text + field->cursor + add, field->text + field->cursor,
		field->length - field->cursor + 1);
	memcpy(field->text + field->cursor, text, add);
	field->length += add;
	field->cursor = field->selected = field->cursor + add;
}

bool field_key(struct field *field, xkb_keysym_t sym, unsigned mods) {
	bool ctrl = (mods & 1) != 0;  /* WIN_CTRL */
	bool shift = (mods & 4) != 0; /* WIN_SHIFT */
	bool had_selection = field->cursor != field->selected;
	/* Where a step from the caret leads: a character, or a word. */
	size_t (*step)(const struct field *, size_t, int) = ctrl ? word_end : char_start;
	switch (sym) {
	case XKB_KEY_Left:
		field->cursor = !shift && had_selection ?
			(field->cursor < field->selected ? field->cursor : field->selected) :
			step(field, field->cursor, -1);
		break;
	case XKB_KEY_Right:
		field->cursor = !shift && had_selection ?
			(field->cursor > field->selected ? field->cursor : field->selected) :
			step(field, field->cursor, 1);
		break;
	case XKB_KEY_Home:
		field->cursor = 0;
		break;
	case XKB_KEY_End:
		field->cursor = field->length;
		break;
	case XKB_KEY_BackSpace:
	case XKB_KEY_Delete:
		if (!had_selection) {
			field->selected = step(field, field->cursor, sym == XKB_KEY_BackSpace ? -1 : 1);
		}
		field_delete_selection(field);
		return true;
	case XKB_KEY_a:
		if (ctrl) {
			field->selected = 0;
			field->cursor = field->length;
			return true;
		}
		return false;
	default:
		return false;
	}
	if (!shift) {
		field->selected = field->cursor;
	}
	return true;
}

char *field_selection(const struct field *field) {
	size_t from = field->cursor < field->selected ? field->cursor : field->selected;
	size_t to = field->cursor < field->selected ? field->selected : field->cursor;
	return from != to ? strndup(field->text + from, to - from) : NULL;
}

void field_paste(struct field *field, const char *text) {
	char line[sizeof(field->text)];
	size_t used = 0;
	for (; *text != '\0' && *text != '\n' && *text != '\r' && used + 1 < sizeof(line); text++) {
		if ((unsigned char)*text >= 0x20 && *text != 0x7f) {
			line[used++] = *text;
		}
	}
	line[used] = '\0';
	if (used > 0) {
		field_insert(field, line);
	}
}

bool field_click(struct field *field, int x, int y, bool extend) {
	if (x < field->drawn.x || x >= field->drawn.x + field->drawn.width || y < field->drawn.y ||
			y >= field->drawn.y + field->drawn.height) {
		return false;
	}
	ui_font(field->drawn.font);
	int from = x - (field->drawn.x + 6 - field->drawn.shift);
	size_t at = 0;
	for (int before = 0; at < field->length;) {
		size_t next = char_start(field, at, 1);
		int after = ui_text_width(field->text, next);
		if (from < (before + after) / 2) {
			break;
		}
		at = next;
		before = after;
	}
	field->cursor = at;
	if (!extend) {
		field->selected = at;
	}
	return true;
}

void field_draw(struct field *field, int x, int y, int width, int height,
		uint32_t background, uint32_t colour, uint32_t selection) {
	ui_fill(x, y, width, height, background);
	int line = ui_line_height();
	int top = y + (height - line) / 2;
	/* Scrolled so that the cursor is in view, with the end kept to the right. */
	int cursor_x = ui_text_width(field->text, field->cursor);
	int room = width - 12;
	int shift = cursor_x > room ? cursor_x - room : 0;
	int text_x = x + 6 - shift;
	field->drawn.x = x;
	field->drawn.y = y;
	field->drawn.width = width;
	field->drawn.height = height;
	field->drawn.shift = shift;
	field->drawn.font = font_now;
	size_t from = field->cursor < field->selected ? field->cursor : field->selected;
	size_t to = field->cursor < field->selected ? field->selected : field->cursor;
	if (from != to) {
		int a = ui_text_width(field->text, from), b = ui_text_width(field->text, to);
		/* Kept inside the field: scrolled text starts left of it. */
		int left = text_x + a < x ? x : text_x + a, right = text_x + b > x + width ? x + width : text_x + b;
		if (right > left) {
			ui_fill(left, top, right - left, line, selection);
		}
	}
	/* Characters scrolled out to the left are left out, not clipped. Their
	 * widths are added up before rounding, as the cursor's place is: rounding
	 * each would move the rest along, further with every one. */
	const char *at = field->text;
	int skipped = 0;
	while (*at != '\0' && text_x + logical(skipped) < x) {
		skipped += text_advance(text_character(&at));
	}
	int pen = text_x + logical(skipped);
	if (pen < x + width) {
		ui_text(pen, top, at, x + width - pen - 4, colour);
	}
	ui_fill(text_x + cursor_x, top, 1, line, colour);
}

/*
 * apps/common/ui.c's text field, as it is drawn: what tw-files renames and
 * finds with, and the viewer's find line.
 */
#include <stdio.h>
#include <string.h>

#include "ui.h"
#include "watch.h"

static int failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* A text longer than the field is scrolled to its end, and the end is there:
 * left of the caret is the last letter typed, a tall one, with ink above the
 * middle of the line, where the "…" of a cut text has none. At every scale,
 * whatever the letters scrolled out came to. */
static void long_text(void) {
	static uint32_t pixels[600 * 60];
	struct field field;
	char text[512] = "";
	for (int i = 0; i < 12; i++) {
		strcat(text, "/illicit-files");
	}
	strcat(text, "HHHH");
	for (int scale = 120; scale <= 240; scale += 15) {
		struct picture picture = {.pixels = pixels, .width = 600, .height = 60, .fd = -1};
		memset(pixels, 0, sizeof(pixels));
		ui_begin(&picture, scale);
		ui_font(14);
		field_set(&field, text);
		field_draw(&field, 0, 0, 260, 30, 0x000000, 0xffffff, 0x000000);
		CHECK(field.drawn.shift > 0);
		int caret = ui_px(6 - field.drawn.shift + ui_text_width(field.text, field.length));
		int top = ui_px((30 - ui_line_height()) / 2), middle = top + ui_px(ui_line_height()) / 2;
		int ink = 0;
		for (int y = top; y < middle; y++) {
			for (int x = caret - ui_px(8); x < caret; x++) {
				ink += (pixels[y * 600 + x] & 0xff) > 0x80;
			}
		}
		if (ink == 0) {
			fprintf(stderr, "at scale %d the end of the text is not drawn\n", scale);
		}
		CHECK(ink > 0);
	}
}

/* Reuse, eviction and clipping must agree with a freshly drawn mask. */
static void masks(void) {
	uint32_t first[80 * 32], second[80 * 32];
	struct picture picture = {.width = 80, .height = 32, .pixels = first};
	int other = font_add("monospace");
	for (int i = 0; i < 3; i++) {
		font_use(i == 1 ? other : 0);
		font_size_set(i == 1 ? 22 : 15);
		picture_fill(&picture, -1, -1, 82, 34, 0x324256);
		text_line(&picture, -4, 80, 10, "Wide text ending", 0xabcdef);
		text_line(&picture, 0, 80, 34, "WWiiii", 0xffffff);
		picture.pixels = second;
	}
	CHECK(!memcmp(first, second, sizeof(first)));
}

static void clicks(void) {
	static uint32_t pixels[600 * 60];
	struct picture picture = {.pixels = pixels, .width = 600, .height = 60, .fd = -1};
	struct field field = {0};
	char long_name[sizeof(field.text) + 2];
	memset(long_name, 'a', sizeof(field.text) - 2);
	strcpy(long_name + sizeof(field.text) - 2, "界");
	field_set(&field, long_name);
	CHECK(field.length == sizeof(field.text) - 2 && field.text[field.length] == '\0');
	CHECK(field.cursor == field.length && field.selected == field.length);
	field_set(&field, "Aé界W");
	for (int scale = 120; scale <= 240; scale += 15) {
		ui_begin(&picture, scale);
		ui_font(14);
		field_draw(&field, 0, 0, 240, 30, 0, 0xffffff, 0);
		CHECK(field_click(&field, 6 + ui_text_width(field.text, 3), 10, false));
		CHECK(field.cursor == 3 && field.selected == 3);
		CHECK(field_click(&field, 6 + ui_text_width(field.text, 6), 10, true));
		CHECK(field.cursor == 6 && field.selected == 3);
	}
}

static void wrapped(void) {
	static uint32_t pixels[600 * 180];
	struct picture picture = {.pixels = pixels, .width = 600, .height = 180, .fd = -1};
	const char *text = "one\n   two\nthree";
	for (int scale = 120; scale <= 240; scale += 30) {
		ui_begin(&picture, scale);
		ui_font(14);
		for (int n = 1; n <= 4; n++) {
			int lines = ui_text_lines(text, 240, n);
			CHECK(lines == (n < 3 ? n : 3));
			CHECK(ui_text_wrapped(150, 0, text, 240, n, 0xffffff) == lines);
		}
	}
}

static int calls;

static void ready(void) {
	calls++;
}

static void watches(void) {
	struct watch list[2] = {0};
	struct pollfd fds[2];
	bool running = true;
	watch_set(WATCHES(list), 3, ready);
	watch_poll(WATCHES(list), fds);
	CHECK(fds[0].fd == 3 && fds[1].fd == -1);
	fds[0].revents = POLLIN;
	/* Dispatching Wayland may have removed and reused the slot since poll. */
	watch_set(WATCHES(list), 3, NULL);
	watch_set(WATCHES(list), 5, ready);
	watch_ready_all(WATCHES(list), fds, &running);
	CHECK(calls == 0);
	watch_poll(WATCHES(list), fds);
	fds[0].revents = POLLIN;
	watch_ready_all(WATCHES(list), fds, &running);
	CHECK(calls == 1);
	running = false;
	watch_ready_all(WATCHES(list), fds, &running);
	CHECK(calls == 1);
}

int main(void) {
	watches();
	font_open("sans-serif");
	masks();
	long_text();
	clicks();
	wrapped();
	font_close();
	return failures != 0;
}

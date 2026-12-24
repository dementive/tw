/* tw-shot's settings: edit and rebuild. */
#ifndef TW_SHOT_CONFIG_H
#define TW_SHOT_CONFIG_H

#include <stdint.h>

/* What is not going to be in the picture is covered with this while a part of
 * the screen is chosen, and what is has a line around it: 0xAARRGGBB, not
 * premultiplied, and the line's width in logical pixels (0: none). */
static const uint32_t shade_color = 0x80000000;
static const uint32_t line_color = 0xff80bfff;
static const int line_width = 1;

/* How far the mouse goes with the button down, in logical pixels, before it is
 * a part of the screen that is meant and not a click on a window. */
static const int drag_threshold = 4;

/* The name of the file, as strftime() has it, in the pictures folder. */
static const char file_name[] = "%Y-%m-%d_%H-%M-%S";

/* How hard a picture is compressed, 1 to 9. A 4K screen takes 13 ms (text) to
 * 73 ms (a photograph) at 2, and 64 ms to a second at 9, for a file a sixth
 * smaller of a photograph and a sixth of the size of text. */
static const int compression = 2;

/* Of a JPEG, 1 to 100. */
static const int jpeg_quality = 92;

/* The text of the chooser and the editor, as fontconfig names a font, and the
 * text put on a picture. */
static const char font[] = "Noto Sans";
static const char font_mark[] = "Noto Sans:bold";

/* A scrolling capture stops at whichever comes first: this many rows, or this
 * many pixels in all (4 bytes each while it is taken and edited), or seconds. */
static const int scroll_rows = 60000;
static const long scroll_pixels = 160L * 1000 * 1000;
static const int scroll_seconds = 180;

/* The editor's colours: a key each, 1 to 6. */
static const uint32_t mark_colors[] = {
	0xe5322d, /* red */
	0xf59e0b, /* amber */
	0x22a447, /* green */
	0x2f7de1, /* blue */
	0x111111, /* black */
	0xffffff, /* white */
};
/* Its widths, in logical pixels, thin to thick, and the height of text and the
 * width of the highlighter that go with each. */
static const int mark_widths[] = {2, 4, 7};
static const int mark_text[] = {18, 26, 40};
static const int mark_marker[] = {14, 22, 34};

#endif

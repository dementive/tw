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

#endif

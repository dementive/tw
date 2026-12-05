/*
 * tw-lock's settings. Compile-time, like tw's own (src/config.h): change
 * one, build, install.
 */
#ifndef TW_LOCK_CONFIG_H
#define TW_LOCK_CONFIG_H

#include <stdint.h>

/* Sizes, in logical pixels as in tw: on a screen at scale 1.25 everything is
 * a quarter larger in real pixels, the text too. */
enum {
	box_width = 420,   /* the box in the middle of each screen */
	box_height = 150,
	padding = 20,
	border = 1,
	font_size = 15,    /* of the text under the dots */
	dot_size = 7,      /* of one character of the password */
	dot_gap = 7,
	max_password = 256, /* bytes; what does not fit is not taken */
};

/* The font, as fontconfig names one ("DejaVu Sans", "monospace:bold").
 * Characters it lacks come from whichever font fontconfig picks next. */
static const char font[] = "sans-serif";

/* What the box says under the dots. */
static const char message_empty[] = "Type your password";
static const char message_ready[] = "Return to unlock";
static const char message_checking[] = "Checking…";
static const char message_wrong[] = "Wrong password";
static const char message_error[] = "Cannot authenticate";
static const char message_caps[] = "Caps Lock is on";

/* Colours, as 0xRRGGBB; the box is tw-control's. */
static const uint32_t colour_screen = 0x000000;
static const uint32_t colour_background = 0x1d1f21;
static const uint32_t colour_border = 0x5c6370;
static const uint32_t colour_text = 0xc5c8c6;
static const uint32_t colour_hint = 0x5c6370;
static const uint32_t colour_error = 0xe06c75;

/*
 * How a password is checked: the name of a file in /etc/pam.d. "login" is
 * the file a console login uses; the modules in it (pam_unix, pam_faillock,
 * ...) are the machine's, not tw-lock's.
 */
static const char pam_service[] = "login";

#endif

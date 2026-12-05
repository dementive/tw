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
	padding = 20,
	border = 1,
	dot_size = 3,      /* of one dot of the animal */
	dot_pitch = 4,     /* from one dot to the next, so the gap is the difference */
	/* Characters that draw a whole animal, until tw-lock has learned how long
	 * the password is: it keeps the length of one that unlocked the session
	 * (in $XDG_STATE_HOME/tw-lock, readable by the user only) and uses that. */
	animal_keys = 12,
	max_password = 256, /* bytes; what does not fit is not taken */
	/* A check that has not answered by then (a network login with no network,
	 * a module waiting for hardware) is given up, and the next one made. */
	check_seconds = 30,
};

/* Colours, as 0xRRGGBB; the box is tw-control's. */
static const uint32_t colour_screen = 0x000000;
static const uint32_t colour_background = 0x1d1f21;
static const uint32_t colour_border = 0x5c6370;
static const uint32_t colour_text = 0xc5c8c6;

/*
 * How a password is checked: the name of a file in /etc/pam.d. "login" is
 * the file a console login uses; the modules in it (pam_unix, pam_faillock,
 * ...) are the machine's, not tw-lock's.
 */
static const char pam_service[] = "login";

#endif

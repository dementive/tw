/* tw-clip's settings: edit and rebuild. */
#ifndef TW_CLIP_CONFIG_H
#define TW_CLIP_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

/* At most this many pictures a second, however fast the screen is. A screen
 * that shows nothing new is not recorded again until it does. */
static const int frames_per_second = 60;

/* How good the picture is, as H.264 counts it: less is better and larger, and
 * 6 less is about twice the file. For the graphics card, and for the
 * processor where the card cannot. */
static const int quality_card = 23;
static const int quality_processor = 21;

/* What the speakers play is recorded with it, and what the microphone hears,
 * if `with_microphone`, in with that. The rate is in bits a second. */
static const bool with_sound = true;
static const bool with_microphone = false;
static const int sound_bits = 160000;

/* The name of the file, as strftime() has it, in the videos folder. */
static const char file_name[] = "%Y-%m-%d_%H-%M-%S";

/* The recording ends when the drive has less room than this left. */
static const int least_free_mb = 512;

/* That a recording begins is shown by a dot in the middle of the screen, for
 * this long and gone before the first picture is taken. */
static const int start_ms = 400;
static const int start_dot_size = 48; /* logical pixels */

/* While it goes on, a dot is in a corner of the screen that is not in the
 * picture: beside a window or a part, else on another screen. 0: none. */
static const int dot_size = 12;
static const int dot_margin = 6;
static const uint32_t dot_color = 0xe5342b; /* 0xRRGGBB */

/* The keyboard's Scroll Lock light is on while recording: the one sign there
 * is when the only screen is recorded whole. */
static const bool scroll_lock_light = true;

#endif

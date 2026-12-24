/*
 * tw-control's settings. Compile-time, like tw's own (src/config.h): change
 * one, build, install.
 */
#ifndef TW_CONTROL_CONFIG_H
#define TW_CONTROL_CONFIG_H

#include <stdint.h>

/* Sizes, in logical pixels as in tw. */
enum {
	box_width = 520,
	row_height = 28,
	rows = 12,         /* below the clock; longer lists scroll */
	padding = 12,
	border = 1,
	font_size = 15,
	label_width = 130, /* "Wi-Fi", "Power mode": the column before the values */
	volume_step = 5,   /* percent, for Left and Right */
	brightness_step = 5,
	brightness_least = 5, /* Left stops here: a screen at 0 shows nothing */
};

static const char font[] = "sans-serif";

/* Colours, as 0xRRGGBB; the same as the launcher's. */
static const uint32_t colour_background = 0x1d1f21;
static const uint32_t colour_border = 0x5c6370;
static const uint32_t colour_text = 0xc5c8c6;
static const uint32_t colour_label = 0x81a2be;
static const uint32_t colour_hint = 0x5c6370;
static const uint32_t colour_selected = 0x373b41;
static const uint32_t colour_selected_text = 0xffffff;

/* The clock at the top, as strftime(3) writes it. */
static const char clock_format[] = "%A %e %B   %H:%M";

/*
 * What each part runs. Volume and the microphone go through WirePlumber, as
 * tw's own keys do (src/config.h); the screen's light is the kernel's,
 * set by asking logind (apps/light/);
 * Wi-Fi and Bluetooth devices are iwd's and BlueZ's, asked over the system
 * bus. There is no keyboard light: on ASUS laptops the kernel cannot set it
 * while the built-in keyboard sleeps (docs/design.md, "The built-in
 * keyboard"), and its own Fn keys do it.
 */
#define SPEAKERS "@DEFAULT_AUDIO_SINK@"
#define MICROPHONE "@DEFAULT_AUDIO_SOURCE@"
/* Bluetooth on and off, and the power profiles, through tw's commands. */
static const char bluetooth_command[] = "tw-bluetooth";
static const char profile_command[] = "tw-power";
static const char *const profiles[] = {"saver", "balanced", "performance"};
/* Whether the language model may have the graphics card: tw-model's words, and
 * the service it is about. Without the service there is no such row. */
static const char model_command[] = "tw-model";
static const char model_service[] = "/etc/systemd/system/local-llm.service";
static const char *const models[] = {"off", "auto", "on"};
/* The session. */
static const char lock_command[] = "tw-lock";
static const char restart_command[] = "systemctl reboot";
static const char power_off_command[] = "systemctl poweroff";
static const char monitors_command[] = "tw-monitors";

#endif

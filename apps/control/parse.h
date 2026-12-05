/*
 * What tw-control reads from other programs' output: wpctl's and
 * brightnessctl's. Pure, so that it is tested against what those programs
 * really print; a new release that prints something else is seen there, and
 * in the box as a row that says it cannot read them.
 */
#ifndef TW_CONTROL_PARSE_H
#define TW_CONTROL_PARSE_H

#include <stdbool.h>
#include <stddef.h>

struct sound_output {
	int id;
	char name[96];
	bool chosen;
};

/* "Volume: 0.40 [MUTED]", as `wpctl get-volume` writes it. */
bool volume_parse(const char *text, int *percent, bool *muted);
/* The outputs `wpctl status` lists under Audio, Sinks, up to `room`; returns
 * how many. */
size_t outputs_parse(const char *text, struct sound_output *outputs, size_t room);
/* `brightnessctl -m ... info`: "intel_backlight,backlight,400,40%,1000". */
bool light_parse(const char *text, int *now, int *percent, int *most);

#endif

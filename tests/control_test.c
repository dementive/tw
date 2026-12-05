/*
 * Unit tests for what tw-control reads of other programs' output
 * (apps/control/parse.c): wpctl's and brightnessctl's, as they print it.
 */
#include <stdio.h>
#include <string.h>

#include "parse.h"

static int failures;

/* Not assert(): these must still run in release builds, where NDEBUG is set. */
#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

/* `wpctl status` as PipeWire 1.6.12 printed it on a desktop (2026-12), the
 * user, host and the screen's name changed: sinks, sources and a client list
 * above them, and Video's own Sinks below. */
static const char status[] =
	"PipeWire 'pipewire-0' [1.6.12, user@host, cookie:1]\n"
	" └─ Clients:\n"
	"        32. xdg-desktop-portal                  [1.6.12, user@host, pid:10]\n"
	"        79. wpctl                               [1.6.12, user@host, pid:11]\n"
	"\n"
	"Audio\n"
	" ├─ Devices:\n"
	" │      44. AD102 High Definition Audio Controller [alsa]\n"
	" │      45. USB Audio                           [alsa]\n"
	" │  \n"
	" ├─ Sinks:\n"
	" │  *   52. AD102 High Definition Audio Controller Digital Stereo (HDMI) [A Screen] [vol: 0.40]\n"
	" │      53. USB Audio S/PDIF Output             [vol: 0.40]\n"
	" │      54. USB Audio Speakers                  [vol: 1.00 MUTED]\n"
	" │  \n"
	" ├─ Sources:\n"
	" │      56. USB Audio Line Input                [vol: 1.00]\n"
	" │      57. USB Audio Microphone                [vol: 1.00]\n"
	" │  \n"
	" ├─ Filters:\n"
	" │  \n"
	" └─ Streams:\n"
	"\n"
	"Video\n"
	" ├─ Devices:\n"
	" │  \n"
	" ├─ Sinks:\n"
	" │      90. Not a sound output                  [vol: 1.00]\n"
	" └─ Streams:\n"
	"\n"
	"Settings\n"
	" └─ Default Configured Devices:\n"
	"         0. Audio/Sink    alsa_output.pci-0000_00_1f.3.analog-stereo\n";

int main(void) {
	int percent = -1;
	bool muted = true;
	CHECK(volume_parse("Volume: 0.40\n", &percent, &muted) && percent == 40 && !muted);
	CHECK(volume_parse("Volume: 1.00 [MUTED]\n", &percent, &muted) && percent == 100 && muted);
	CHECK(volume_parse("Volume: 0.05\n", &percent, &muted) && percent == 5);
	CHECK(!volume_parse("", &percent, &muted));
	CHECK(!volume_parse("Volume 40%\n", &percent, &muted));

	struct sound_output outputs[8];
	size_t count = outputs_parse(status, outputs, 8);
	CHECK(count == 3);
	CHECK(outputs[0].id == 52 && outputs[0].chosen &&
		strcmp(outputs[0].name, "AD102 High Definition Audio Controller Digital Stereo (HDMI) [A Screen]") == 0);
	CHECK(outputs[1].id == 53 && !outputs[1].chosen && strcmp(outputs[1].name, "USB Audio S/PDIF Output") == 0);
	CHECK(outputs[2].id == 54 && !outputs[2].chosen && strcmp(outputs[2].name, "USB Audio Speakers") == 0);
	CHECK(outputs_parse(status, outputs, 2) == 2);
	CHECK(outputs_parse("", outputs, 8) == 0);
	CHECK(outputs_parse("something else entirely\n", outputs, 8) == 0);

	int now = 0, most = 0;
	CHECK(light_parse("intel_backlight,backlight,400,40%,1000\n", &now, &percent, &most) &&
		now == 400 && percent == 40 && most == 1000);
	CHECK(light_parse("nvidia_0,backlight,0,0%,100\n", &now, &percent, &most) && percent == 0);
	CHECK(!light_parse("", &now, &percent, &most));
	CHECK(!light_parse("Device 'intel_backlight' of class 'backlight':\n", &now, &percent, &most));
	CHECK(!light_parse("intel_backlight,backlight,400,40,1000\n", &now, &percent, &most));
	CHECK(!light_parse("intel_backlight,backlight,400,40%,0\n", &now, &percent, &most));

	if (failures != 0) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	puts("ok: wpctl's volumes and outputs and brightnessctl's line, and what is not them");
	return 0;
}

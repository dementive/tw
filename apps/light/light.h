/*
 * The screen's and the keyboard's light, as the kernel shows them under
 * /sys: which device it is, how bright, and what a change asks for. Reading
 * only; the level is set by asking logind, which lets whoever is at the seat.
 * Unit tested against made-up devices (tests/light_test.c).
 */
#ifndef TW_LIGHT_H
#define TW_LIGHT_H

#include <stdbool.h>

enum light_kind { LIGHT_SCREEN, LIGHT_KEYBOARD };

struct light {
	const char *subsystem; /* as logind names it: "backlight" or "leds" */
	char name[96];
	long now, most;
};

enum light_found { LIGHT_NONE, LIGHT_UNREAD, LIGHT_FOUND };

/*
 * The device under `sys` (usually "/sys"). Of several backlights the one the
 * firmware speaks for goes first, then a platform's, then the graphics
 * driver's own, as the kernel's documentation asks. LIGHT_UNREAD: there is
 * one, and what it says cannot be read.
 */
enum light_found light_find(const char *sys, enum light_kind kind, struct light *light);
/* Read the same device after setting it. */
bool light_readback(const char *sys, struct light *light);
/* 0 to 100, rounded. */
int light_percent(const struct light *light);
/*
 * The level `change` asks for: "5%+" or "5%-" a share of the whole up or
 * down, "1+" or "1-" steps of the device's own, "40%" or "2" a level. Not
 * below `least_percent` nor outside the device's range. -1 if `change` is
 * none of these.
 */
long light_changed(const struct light *light, const char *change, int least_percent);

#endif

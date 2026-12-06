/*
 * tw-light: the screen's or the keyboard's light, for tw's keys.
 *
 *   tw-light screen            says how bright it is: "40%"
 *   tw-light screen 5%+        brighter by that (light.h)
 *   tw-light keyboard 1-       the keyboard's light a step down
 *
 * Read from /sys (TW_SYS instead, for the tests), set by asking logind. Runs
 * for the moment that takes.
 */
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dbus.h"
#include "light.h"
#include "set.h"

enum { answer_ms = 3000 };

static int answered; /* 1: done; -1: refused, or the bus went */

static void replied(const struct bus_message *reply, void *data) {
	(void)data;
	answered = reply != NULL && reply->type == BUS_RETURN ? 1 : -1;
}

static bool set(const struct light *light, long level) {
	if (!dbus_open(DBUS_SYSTEM, NULL, NULL)) {
		fprintf(stderr, "tw-light: no system bus\n");
		return false;
	}
	light_set(light, level, replied, NULL);
	while (answered == 0 && dbus_fd() >= 0) {
		struct pollfd bus = {dbus_fd(), POLLIN, 0};
		if (poll(&bus, 1, answer_ms) <= 0 || !dbus_read()) {
			break;
		}
	}
	dbus_close();
	if (answered != 1) {
		fprintf(stderr, "tw-light: logind did not set %s\n", light->name);
	}
	return answered == 1;
}

int main(int argc, char *argv[]) {
	bool screen = argc > 1 && strcmp(argv[1], "screen") == 0;
	if (argc < 2 || argc > 3 || (!screen && strcmp(argv[1], "keyboard") != 0)) {
		fprintf(stderr, "usage: %s screen|keyboard [5%%+|5%%-|1+|1-|40%%|2]\n", argv[0]);
		return 2;
	}
	const char *sys = getenv("TW_SYS");
	struct light light;
	enum light_found found = light_find(sys != NULL ? sys : "/sys",
		screen ? LIGHT_SCREEN : LIGHT_KEYBOARD, &light);
	if (found != LIGHT_FOUND) {
		fprintf(stderr, "tw-light: %s %s light\n", found == LIGHT_NONE ? "no" : "cannot read the",
			argv[1]);
		return 1;
	}
	if (argc == 2) {
		printf("%d%%\n", light_percent(&light));
		return 0;
	}
	long level = light_changed(&light, argv[2], 0);
	if (level < 0) {
		fprintf(stderr, "tw-light: what is %s?\n", argv[2]);
		return 2;
	}
	return level == light.now || set(&light, level) ? 0 : 1;
}

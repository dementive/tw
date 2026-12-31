/*
 * tw-light: the screen's or the keyboard's light, for tw's keys.
 *
 *   tw-light screen            says how bright it is: "40%"
 *   tw-light screen 5%+        brighter by that (light.h), --print also says the new level
 *   tw-light keyboard 1-       the keyboard's light a step down
 *
 * Read from /sys (TW_SYS instead, for the tests), set by asking logind. Runs
 * for the moment that takes.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dbus.h"
#include "monotonic.h"
#include "sysroot.h"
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
	long long deadline = now_ms() + answer_ms;
	while (answered == 0 && dbus_wait(deadline)) {
	}
	dbus_close();
	if (answered != 1) {
		fprintf(stderr, "tw-light: logind did not set %s\n", light->name);
	}
	return answered == 1;
}

int main(int argc, char *argv[]) {
	bool print = argc == 4 && strcmp(argv[3], "--print") == 0;
	bool screen = argc > 1 && strcmp(argv[1], "screen") == 0;
	if (argc < 2 || (argc > 3 && !print) || (!screen && strcmp(argv[1], "keyboard") != 0)) {
		fprintf(stderr, "usage: %s screen|keyboard [5%%+|5%%-|1+|1-|40%%|2] [--print]\n", argv[0]);
		return 2;
	}
	struct light light;
	enum light_found found = light_find(sys_root(),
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
	if (level != light.now && !set(&light, level)) {
		return 1;
	}
	if (print) {
		if (!light_readback(sys_root(), &light)) {
			return 1;
		}
		printf("%d%%\n", light_percent(&light));
	}
	return 0;
}

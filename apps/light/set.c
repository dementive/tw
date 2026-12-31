#include "set.h"

#include <stdint.h>
#include <glob.h>
#include <stdio.h>
#include <string.h>
#include "sysroot.h"
#include "monotonic.h"

void light_set(const struct light *light, long level, dbus_reply reply, void *data) {
	struct bus_writer *call = dbus_call("org.freedesktop.login1",
		"/org/freedesktop/login1/session/auto", "org.freedesktop.login1.Session",
		"SetBrightness", "ssu");
	bus_write_string(call, light->subsystem);
	bus_write_string(call, light->name);
	bus_write_u32(call, (uint32_t)level);
	dbus_send(reply, data);
}

static void answered(const struct bus_message *reply, void *data) {
	(*(size_t *)data)++;
}

/* One indicator per keyboard. No bus connection if there are none. */
bool light_scroll_lock(bool on) {
	char pattern[512];
	glob_t found = {0};
	if (snprintf(pattern, sizeof(pattern), "%s/class/leds/*::scrolllock", sys_root()) >= (int)sizeof(pattern)) {
		return false;
	}
	if (glob(pattern, GLOB_NOSORT, NULL, &found) != 0 || !dbus_open(DBUS_SYSTEM, NULL, NULL)) {
		globfree(&found);
		return false;
	}
	size_t answers = 0;
	long long deadline = now_ms() + 500;
	for (size_t i = 0; i < found.gl_pathc; i++) {
		struct light light = {.subsystem = "leds", .most = 1};
		snprintf(light.name, sizeof(light.name), "%s", strrchr(found.gl_pathv[i], '/') + 1);
		light_set(&light, on, answered, &answers);
	}
	while (answers < found.gl_pathc && dbus_wait(deadline)) {
	}
	dbus_close();
	globfree(&found);
	return true;
}

#include "set.h"

#include <stdint.h>

void light_set(const struct light *light, long level, dbus_reply reply, void *data) {
	struct bus_writer *call = dbus_call("org.freedesktop.login1",
		"/org/freedesktop/login1/session/auto", "org.freedesktop.login1.Session",
		"SetBrightness", "ssu");
	bus_write_string(call, light->subsystem);
	bus_write_string(call, light->name);
	bus_write_u32(call, (uint32_t)level);
	dbus_send(reply, data);
}

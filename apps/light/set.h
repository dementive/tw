/* Asking logind to set a light, over a D-Bus connection that is open: it lets
 * whoever is at the seat, with no rule or group of its own. */
#ifndef TW_LIGHT_SET_H
#define TW_LIGHT_SET_H

#include "dbus.h"
#include "light.h"

/* `reply` is told how it went, as with dbus_send(). */
void light_set(const struct light *light, long level, dbus_reply reply, void *data);

bool light_scroll_lock(bool on);

#endif

/*
 * Stand-ins for iwd and BlueZ on a test's own bus, as much of them as
 * tw-control asks: `tw-test-radios iwd|bluez <file>`, with
 * DBUS_SYSTEM_BUS_ADDRESS naming the bus. The file says how things are, and
 * is read at every question:
 *
 *   powered 1
 *   network <id> <name> <open|psk> <strength, in dBm> <connected> <known>
 *   device <id> <name> <rssi> <paired> <connected>
 *
 * It prints "ready" once the name is its own, and "call <member> <path>" for
 * every call. Connecting to a psk network that is not known asks the caller's
 * agent for the password ("secret <typed>"), and is answered only when the
 * test says so. The test speaks to it with busctl, as test.Radios on "/":
 * Changed (the file has changed: signal it), Finish (answer the Connect that
 * waits).
 */
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus.h"
#include "dbus.h"

#define IWD "net.connman.iwd"
#define IWD_DEVICE "/net/connman/iwd/0/3"
#define BLUEZ "org.bluez"
#define ADAPTER "/org/bluez/hci0"

static const char *file;
static int wifi; /* iwd, else BlueZ */

/* The Connect that waits for its answer. */
static struct {
	uint32_t serial;
	char sender[64];
	int waiting;
} connecting;

struct thing {
	char id[32], name[32], type[8];
	int strength, connected, known, paired;
};
static struct thing things[16];
static size_t thing_count;
static int powered;

static void file_read(void) {
	thing_count = 0;
	powered = 0;
	FILE *stream = fopen(file, "r");
	char line[256];
	while (stream != NULL && fgets(line, sizeof(line), stream) != NULL) {
		struct thing t = {0};
		if (sscanf(line, "powered %d", &powered) == 1) {
			continue;
		}
		if ((wifi && sscanf(line, "network %31s %31s %7s %d %d %d", t.id, t.name, t.type,
				&t.strength, &t.connected, &t.known) == 6) ||
				(!wifi && sscanf(line, "device %31s %31s %d %d %d", t.id, t.name, &t.strength,
				&t.paired, &t.connected) == 5)) {
			if (thing_count < sizeof(things) / sizeof(things[0])) {
				things[thing_count++] = t;
			}
		}
	}
	if (stream != NULL) {
		fclose(stream);
	}
}

/* One property of an a{sv}. */
static void property_name(struct bus_writer *writer, const char *name, const char *type) {
	bus_write_align(writer, 8);
	bus_write_string(writer, name);
	bus_write_signature(writer, type);
}

static void property_text(struct bus_writer *writer, const char *name, const char *value) {
	property_name(writer, name, "s");
	bus_write_string(writer, value);
}

static void property_flag(struct bus_writer *writer, const char *name, int value) {
	property_name(writer, name, "b");
	bus_write_u32(writer, value != 0);
}

/* An object of an a{oa{sa{sv}}}, and one interface of it, opened and closed
 * in turn: marks[0] and [1] are the two arrays inside. */
static void object_begin(struct bus_writer *writer, const char *path, size_t *interfaces) {
	bus_write_align(writer, 8);
	bus_write_string(writer, path);
	*interfaces = bus_write_array_begin(writer, 8);
}

static void interface_begin(struct bus_writer *writer, const char *name, size_t *properties) {
	bus_write_align(writer, 8);
	bus_write_string(writer, name);
	*properties = bus_write_array_begin(writer, 8);
}

static void objects(const struct bus_message *call) {
	file_read();
	struct bus_writer *writer = dbus_answer(call, "a{oa{sa{sv}}}");
	size_t all = bus_write_array_begin(writer, 8), interfaces, properties;
	char path[128];
	if (wifi) {
		object_begin(writer, IWD_DEVICE, &interfaces);
		interface_begin(writer, IWD ".Device", &properties);
		property_flag(writer, "Powered", powered);
		bus_write_array_end(writer, properties, 8);
		interface_begin(writer, IWD ".Station", &properties);
		property_text(writer, "State", "disconnected");
		bus_write_array_end(writer, properties, 8);
		bus_write_array_end(writer, interfaces, 8);
	} else {
		object_begin(writer, ADAPTER, &interfaces);
		interface_begin(writer, BLUEZ ".Adapter1", &properties);
		property_flag(writer, "Powered", powered);
		property_flag(writer, "Discovering", 0);
		bus_write_array_end(writer, properties, 8);
		bus_write_array_end(writer, interfaces, 8);
	}
	for (size_t i = 0; i < thing_count; i++) {
		const struct thing *t = &things[i];
		snprintf(path, sizeof(path), "%s/%s", wifi ? IWD_DEVICE : ADAPTER, t->id);
		object_begin(writer, path, &interfaces);
		interface_begin(writer, wifi ? IWD ".Network" : BLUEZ ".Device1", &properties);
		property_text(writer, "Name", t->name);
		property_flag(writer, "Connected", t->connected);
		if (wifi) {
			property_text(writer, "Type", t->type);
			if (t->known) {
				property_text(writer, "KnownNetwork", "yes");
			}
		} else {
			property_flag(writer, "Paired", t->paired);
			property_name(writer, "RSSI", "n");
			bus_write_align(writer, 2);
			int16_t rssi = (int16_t)t->strength;
			bus_write_bytes(writer, &rssi, sizeof(rssi));
		}
		bus_write_array_end(writer, properties, 8);
		bus_write_array_end(writer, interfaces, 8);
	}
	bus_write_array_end(writer, all, 8);
	dbus_send(NULL, NULL);
}

/* The networks in the file's order, which stands for strongest first. */
static void ordered(const struct bus_message *call) {
	file_read();
	struct bus_writer *writer = dbus_answer(call, "a(on)");
	size_t all = bus_write_array_begin(writer, 8);
	for (size_t i = 0; i < thing_count; i++) {
		char path[128];
		snprintf(path, sizeof(path), "%s/%s", IWD_DEVICE, things[i].id);
		bus_write_align(writer, 8);
		bus_write_string(writer, path);
		bus_write_align(writer, 2);
		int16_t strength = (int16_t)(things[i].strength * 100);
		bus_write_bytes(writer, &strength, sizeof(strength));
	}
	bus_write_array_end(writer, all, 8);
	dbus_send(NULL, NULL);
}

static void empty(uint32_t serial, const char *sender) {
	struct bus_message call = {.serial = serial, .sender = sender, .wants_reply = true};
	dbus_answer(&call, NULL);
	dbus_send(NULL, NULL);
}

static void secret_given(const struct bus_message *reply, void *data) {
	if (reply == NULL || reply->type != BUS_RETURN) {
		puts("secret refused");
		return;
	}
	struct bus_reader body = reply->body;
	printf("secret %s\n", bus_read_string(&body));
}

static void connect_asked(const struct bus_message *call) {
	file_read();
	const char *id = strrchr(call->path, '/');
	for (size_t i = 0; id != NULL && i < thing_count; i++) {
		if (wifi && strcmp(things[i].id, id + 1) == 0 && strcmp(things[i].type, "psk") == 0 &&
				!things[i].known) {
			connecting.waiting = 1;
			connecting.serial = call->serial;
			snprintf(connecting.sender, sizeof(connecting.sender), "%s", call->sender);
			struct bus_writer *writer = dbus_call(connecting.sender, "/tw/control",
				IWD ".Agent", "RequestPassphrase", "o");
			bus_write_string(writer, call->path);
			dbus_send(secret_given, NULL);
			return;
		}
	}
	dbus_answer(call, NULL);
	dbus_send(NULL, NULL);
}

static void incoming(const struct bus_message *message) {
	if (message->type != BUS_CALL) {
		return;
	}
	if (strcmp(message->interface, "test.Radios") == 0) {
		if (strcmp(message->member, "Changed") == 0) {
			struct bus_writer *writer = dbus_signal(NULL, wifi ? IWD_DEVICE : ADAPTER,
				"org.freedesktop.DBus.Properties", "PropertiesChanged", "s");
			bus_write_string(writer, "changed");
			dbus_send(NULL, NULL);
		} else if (strcmp(message->member, "Finish") == 0 && connecting.waiting) {
			connecting.waiting = 0;
			empty(connecting.serial, connecting.sender);
		}
		dbus_answer(message, NULL);
		dbus_send(NULL, NULL);
		return;
	}
	printf("call %s %s\n", message->member, message->path);
	if (strcmp(message->member, "GetManagedObjects") == 0) {
		objects(message);
	} else if (strcmp(message->member, "GetOrderedNetworks") == 0) {
		ordered(message);
	} else if (strcmp(message->member, "Connect") == 0) {
		connect_asked(message);
	} else {
		dbus_answer(message, NULL);
		dbus_send(NULL, NULL);
	}
}

static void named(const struct bus_message *reply, void *data) {
	if (reply == NULL || reply->type != BUS_RETURN) {
		exit(1);
	}
	puts("ready");
}

int main(int argc, char *argv[]) {
	if (argc != 3 || (strcmp(argv[1], "iwd") != 0 && strcmp(argv[1], "bluez") != 0)) {
		fprintf(stderr, "usage: %s iwd|bluez <file>\n", argv[0]);
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	wifi = strcmp(argv[1], "iwd") == 0;
	file = argv[2];
	if (!dbus_open(DBUS_SYSTEM, incoming, NULL)) {
		fprintf(stderr, "%s: no bus\n", argv[0]);
		return 1;
	}
	struct bus_writer *writer = dbus_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
		"org.freedesktop.DBus", "RequestName", "su");
	bus_write_string(writer, wifi ? IWD : BLUEZ);
	bus_write_u32(writer, 4); /* do not queue */
	dbus_send(named, NULL);
	for (;;) {
		struct pollfd fd = {.fd = dbus_fd(), .events = POLLIN};
		if (poll(&fd, 1, -1) < 0 || !dbus_read()) {
			return 0;
		}
	}
}

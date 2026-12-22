/*
 * Unit tests for the D-Bus connection of tw's apps (apps/common/dbus.c),
 * against a bus that is this program: what it does with more calls waiting than
 * there once was room for, with a bus that goes while it is being read, and
 * where it looks for one.
 */
#define _GNU_SOURCE
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "dbus.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static int listener = -1, server = -1;
static char folder[] = "/tmp/tw-dbus.XXXXXX";

static void incoming(const struct bus_message *message);

/* A socket that listens at `name`: a path, or an abstract name. */
static void listen_at(const char *name, bool abstract) {
	struct sockaddr_un address = {.sun_family = AF_UNIX};
	size_t length = strlen(name);
	memcpy(address.sun_path + (abstract ? 1 : 0), name, length);
	listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	CHECK(listener >= 0 && bind(listener, (struct sockaddr *)&address,
		(socklen_t)(offsetof(struct sockaddr_un, sun_path) + length + 1)) == 0 &&
		listen(listener, 1) == 0);
}

/* The bus's side: takes the connection, and the login. */
static void let_in(void) {
	server = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
	CHECK(server >= 0);
	static const char ok[] = "OK 0123456789abcdef\r\n";
	CHECK(write(server, ok, sizeof(ok) - 1) == (ssize_t)sizeof(ok) - 1);
}

static void bus_gone(void) {
	close(server);
	close(listener);
	server = listener = -1;
}

static void answer(uint32_t to) {
	uint8_t data[256];
	struct bus_writer writer;
	bus_write_begin(&writer, data, sizeof(data), &(struct bus_header){
		.type = BUS_RETURN, .serial = 1000 + to, .reply_serial = to});
	size_t size = bus_write_end(&writer);
	CHECK(write(server, data, size) == (ssize_t)size);
}

static void tick(void) {
	uint8_t data[256];
	struct bus_writer writer;
	bus_write_begin(&writer, data, sizeof(data), &(struct bus_header){
		.type = BUS_SIGNAL, .serial = 5, .path = "/", .interface = "t.T", .member = "Tick"});
	size_t size = bus_write_end(&writer);
	CHECK(write(server, data, size) == (ssize_t)size);
}

/* Reads until the connection has been quiet for a moment or has gone. */
static void read_all(void) {
	for (;;) {
		struct pollfd ready = {dbus_fd(), POLLIN, 0};
		if (dbus_fd() < 0 || poll(&ready, 1, 200) <= 0 || !dbus_read()) {
			return;
		}
	}
}

static int answered, unanswered, ticks;
static bool call_back; /* a signal is answered with a call */

static void replied(const struct bus_message *reply, void *data) {
	if (reply != NULL) {
		answered++;
	} else {
		unanswered++;
	}
}

static int lost_fd = -2;

static void lost(int fd) {
	lost_fd = fd;
}

static void incoming(const struct bus_message *message) {
	if (strcmp(message->member, "Tick") == 0) {
		ticks++;
		if (call_back) {
			dbus_call("t.T", "/", "t.T", "Tock", NULL);
			dbus_send(replied, NULL);
			/* The message is the handler's until it returns. */
			CHECK(strcmp(message->member, "Tick") == 0 && message->type == BUS_SIGNAL);
		}
	}
}

static void call(void) {
	dbus_call("t.T", "/", "t.T", "Ask", NULL);
	dbus_send(replied, NULL);
}

int main(void) {
	char path[128];
	CHECK(mkdtemp(folder) != NULL);
	snprintf(path, sizeof(path), "%s/bus", folder);
	char address[160];
	snprintf(address, sizeof(address), "unix:path=%s", path);
	setenv("DBUS_SYSTEM_BUS_ADDRESS", address, 1);

	/* Far more waiting at once than a table of calls once held: every one
	 * hears its answer. Hello was the first call. */
	listen_at(path, false);
	CHECK(dbus_open(DBUS_SYSTEM, incoming, lost));
	let_in();
	for (int i = 0; i < 100; i++) {
		call();
	}
	for (uint32_t i = 0; i < 100; i++) {
		answer(2 + i);
	}
	read_all();
	CHECK(answered == 100 && unanswered == 0);

	/* Those still waiting when the bus goes hear that no answer will come. */
	answered = 0;
	for (int i = 0; i < 50; i++) {
		call();
	}
	int socket = dbus_fd();
	bus_gone();
	read_all();
	CHECK(dbus_fd() < 0 && lost_fd == socket && answered == 0 && unanswered == 50);

	/* A bus that goes with messages still to be handled, one of which makes
	 * a call: the call fails, and the rest of what was read is let be. */
	unlink(path);
	listen_at(path, false);
	CHECK(dbus_open(DBUS_SYSTEM, incoming, lost));
	let_in();
	read_all();
	unanswered = ticks = 0;
	call_back = true;
	tick();
	tick();
	bus_gone();
	CHECK(!dbus_read());
	CHECK(dbus_fd() < 0 && ticks >= 1 && unanswered >= 1);

	/* A session bus at an abstract name, with more after it in the address.
	 * Closing it is not losing it. */
	char name[64];
	snprintf(name, sizeof(name), "tw-dbus-test-%d", (int)getpid());
	snprintf(address, sizeof(address), "unix:abstract=%s,guid=0123", name);
	setenv("DBUS_SESSION_BUS_ADDRESS", address, 1);
	listen_at(name, true);
	CHECK(dbus_open(DBUS_SESSION, incoming, lost));
	let_in();
	call_back = false;
	lost_fd = -2;
	dbus_close();
	CHECK(lost_fd == -2);
	bus_gone();

	/* With no connection, a call hears at once that no answer will come. */
	unanswered = 0;
	call();
	CHECK(unanswered == 1);

	unlink(path);
	rmdir(folder);
	if (failures == 0) {
		puts("ok");
	}
	return failures != 0;
}

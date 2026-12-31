#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "monotonic.h"
#include "dbus.h"
#include "say.h"

static int fd = -1;
static bool authenticated;
static void (*incoming_handler)(const struct bus_message *message);
static void (*lost_handler)(int fd);
static uint32_t serial; /* of the last message sent */
static bool unwanted;   /* the answer being written is to a call that wants none */
static bool reading;    /* `in` is being gone through, and stays until done */
#ifndef DBUS_LONGEST
#define DBUS_LONGEST 8192 /* of what is sent; the tests' stand-ins answer with more */
#endif
static uint8_t out[DBUS_LONGEST];
static struct bus_writer writer;
static uint8_t *in;
static size_t in_size, in_capacity;

/* Calls waiting for their replies, as many as there are. */
struct pending {
	uint32_t serial;
	dbus_reply reply;
	void *data;
};
static struct pending *pending;
static size_t pending_count, pending_room;

static int hex(char digit) {
	return digit >= '0' && digit <= '9' ? digit - '0' :
		digit >= 'a' && digit <= 'f' ? digit - 'a' + 10 :
		digit >= 'A' && digit <= 'F' ? digit - 'A' + 10 : -1;
}

/*
 * Where a bus listens: the address its variable gives, "unix:path=..." or
 * "unix:abstract=..." with perhaps more after a comma, else the usual socket.
 * Returns the address's length, 0 if there is none.
 */
static socklen_t bus_address(enum dbus_bus bus, const char *env, struct sockaddr_un *address) {
	const char *value = NULL;
	char *path = address->sun_path;
	size_t room = sizeof(address->sun_path) - 1, length = 0;
	bool abstract = false;

	*address = (struct sockaddr_un){.sun_family = AF_UNIX};
	for (const char *pair = env; pair != NULL && value == NULL;) {
		pair += strncmp(pair, "unix:", 5) == 0 ? 5 : 0;
		if (strncmp(pair, "path=", 5) == 0) {
			value = pair + 5;
		} else if (strncmp(pair, "abstract=", 9) == 0) {
			value = pair + 9;
			abstract = true;
		}
		pair = strchr(pair, ',');
		pair = pair != NULL ? pair + 1 : NULL;
	}
	if (value != NULL) {
		length = abstract ? 1 : 0; /* an abstract name starts with a NUL */
		for (; *value != '\0' && *value != ',' && *value != ';' && length < room; value++) {
			if (*value == '%' && hex(value[1]) >= 0 && hex(value[2]) >= 0) {
				path[length++] = (char)(hex(value[1]) * 16 + hex(value[2]));
				value += 2;
			} else {
				path[length++] = *value;
			}
		}
	} else if (env != NULL) {
		return 0; /* one that is given and cannot be used is not replaced */
	} else if (bus == DBUS_SYSTEM) {
		length = (size_t)snprintf(path, room, "/run/dbus/system_bus_socket");
	} else {
		const char *runtime = getenv("XDG_RUNTIME_DIR");
		if (runtime == NULL || strlen(runtime) + 4 >= room) {
			return 0;
		}
		length = (size_t)snprintf(path, room, "%s/bus", runtime);
	}
	return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + length + (abstract ? 0 : 1));
}

/* The connection has failed, or the bus has gone. */
static void drop(void) {
	if (fd >= 0 && lost_handler != NULL) {
		void (*lost)(int) = lost_handler;
		lost_handler = NULL;
		lost(fd);
	}
	dbus_close();
}

static void send_out(void) {
	size_t size = bus_write_end(&writer), sent = 0;
	if (size == 0) {
		fprintf(stderr, "%s: a D-Bus message did not fit and was not sent\n",
			program_invocation_short_name);
		return;
	}
	while (fd >= 0 && sent < size) {
		ssize_t count = send(fd, out + sent, size - sent, MSG_NOSIGNAL);
		if (count < 0 && errno == EINTR) {
			continue;
		}
		if (count <= 0) {
			drop();
			return;
		}
		sent += (size_t)count;
	}
}

static struct bus_writer *begin(const struct bus_header *header) {
	unwanted = false;
	bus_write_begin(&writer, out, sizeof(out), header);
	return &writer;
}

struct bus_writer *dbus_call(const char *destination, const char *path,
		const char *interface, const char *member, const char *signature) {
	return begin(&(struct bus_header){
		.type = BUS_CALL, .serial = ++serial, .destination = destination, .path = path,
		.interface = interface, .member = member, .signature = signature});
}

void dbus_send(dbus_reply reply, void *data) {
	if (unwanted) {
		return;
	}
	if (reply != NULL) {
		if (fd < 0) {
			reply(NULL, data); /* there is no connection to wait on */
			return;
		}
		if (pending_count == pending_room) {
			size_t room = pending_room > 0 ? pending_room * 2 : 8;
			struct pending *grown = realloc(pending, room * sizeof(*grown));
			if (grown == NULL) {
				reply(NULL, data); /* it could not be waited for */
				return;
			}
			pending = grown;
			pending_room = room;
		}
		pending[pending_count++] = (struct pending){serial, reply, data};
	}
	send_out();
}

struct bus_writer *dbus_answer(const struct bus_message *call, const char *signature) {
	struct bus_writer *answer = begin(&(struct bus_header){
		.type = BUS_RETURN, .serial = ++serial, .reply_serial = call->serial,
		.destination = call->sender[0] != '\0' ? call->sender : NULL,
		.signature = signature});
	unwanted = !call->wants_reply;
	return answer;
}

void dbus_answer_error(const struct bus_message *call, const char *error, const char *text) {
	if (!call->wants_reply) {
		return;
	}
	begin(&(struct bus_header){
		.type = BUS_ERROR, .serial = ++serial, .reply_serial = call->serial,
		.destination = call->sender[0] != '\0' ? call->sender : NULL,
		.error = error, .signature = text != NULL ? "s" : NULL});
	if (text != NULL) {
		bus_write_string(&writer, text);
	}
	send_out();
}

struct bus_writer *dbus_signal(const char *destination, const char *path,
		const char *interface, const char *member, const char *signature) {
	return begin(&(struct bus_header){
		.type = BUS_SIGNAL, .serial = ++serial, .destination = destination, .path = path,
		.interface = interface, .member = member, .signature = signature});
}

void dbus_match(const char *rule) {
	bus_write_string(dbus_call("org.freedesktop.DBus", "/org/freedesktop/DBus",
		"org.freedesktop.DBus", "AddMatch", "s"), rule);
	dbus_send(NULL, NULL);
}

static bool open_bus(enum dbus_bus bus, const char *name, void (*incoming)(const struct bus_message *message),
		void (*lost)(int fd)) {
	incoming_handler = incoming;
	lost_handler = NULL;
	struct sockaddr_un address;
	socklen_t length = bus_address(bus, name, &address);
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (length == 0 || fd < 0 || connect(fd, (struct sockaddr *)&address, length) < 0) {
		dbus_close();
		return false;
	}
	/* The login: a NUL, then our user id as text, in hexadecimal. The bus
	 * checks it against who the kernel says is on the socket. What follows
	 * does not wait for the answer, which dbus_read() takes. */
	char uid[16], login[96];
	int at = 0;
	snprintf(uid, sizeof(uid), "%u", (unsigned)getuid());
	login[at++] = '\0';
	at += sprintf(login + at, "AUTH EXTERNAL ");
	for (const char *digit = uid; *digit != '\0'; digit++) {
		at += sprintf(login + at, "%02x", (unsigned)*digit);
	}
	at += sprintf(login + at, "\r\nBEGIN\r\n");
	if (send(fd, login, (size_t)at, MSG_NOSIGNAL) != at) {
		dbus_close();
		return false;
	}
	dbus_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
		"Hello", NULL);
	dbus_send(NULL, NULL);
	if (fd >= 0) {
		lost_handler = lost;
	}
	return fd >= 0;
}

bool dbus_open(enum dbus_bus bus, void (*incoming)(const struct bus_message *message), void (*lost)(int fd)) {
	const char *name = getenv(bus == DBUS_SYSTEM ? "DBUS_SYSTEM_BUS_ADDRESS" : "DBUS_SESSION_BUS_ADDRESS");
	return open_bus(bus, name, incoming, lost);
}

bool dbus_open_at(const char *address, void (*incoming)(const struct bus_message *message), void (*lost)(int fd)) {
	return address != NULL && strncmp(address, "unix:", 5) == 0 &&
		open_bus(DBUS_SESSION, address, incoming, lost);
}

int dbus_fd(void) {
	return fd;
}

static void handle(const struct bus_message *message) {
	if (message->type == BUS_RETURN || message->type == BUS_ERROR) {
		for (size_t i = 0; i < pending_count; i++) {
			if (pending[i].serial == message->reply_serial) {
				struct pending waiting = pending[i];
				pending[i] = pending[--pending_count];
				waiting.reply(message, waiting.data);
				return;
			}
		}
	} else if (incoming_handler != NULL) {
		incoming_handler(message);
	}
}

static void in_free(void) {
	free(in);
	in = NULL;
	in_size = in_capacity = 0;
}

/* Hands on the whole messages in `in` from `pos`, and returns where the first
 * that is not whole starts. */
static size_t handle_from(size_t pos) {
	while (fd >= 0) {
		long whole = bus_message_size(in + pos, in_size - pos);
		if (whole < 0) {
			/* Not even where this message ends can be told, so nothing
			 * after it can be read either. The bus does not send such a
			 * thing. */
			fprintf(stderr, "%s: cannot read what the bus sent\n",
				program_invocation_short_name);
			drop();
			break;
		}
		if (whole == 0 || (size_t)whole > in_size - pos) {
			break;
		}
		struct bus_message message;
		if (bus_message_parse(in + pos, (size_t)whole, &message)) {
			handle(&message);
		} else {
			/* Passed over. A call still gets an answer if it can be
			 * addressed, or its program waits half a minute for one. */
			say("cannot read a message of %ld bytes", whole);
			if (message.type == BUS_CALL && message.serial != 0 &&
					message.sender[0] != '\0') {
				dbus_answer_error(&message, "org.freedesktop.DBus.Error.InvalidArgs",
					"cannot read this message");
			}
		}
		pos += (size_t)whole;
	}
	return pos;
}

bool dbus_wait(long long deadline) {
	struct pollfd bus = {.fd = fd, .events = POLLIN};
	while (bus.fd >= 0) {
		long long left = deadline - now_ms();
		if (left <= 0) {
			return false;
		}
		int ready = poll(&bus, 1, (int)left);
		if (ready >= 0 || errno != EINTR) {
			return ready > 0 && dbus_read();
		}
	}
	return false;
}

bool dbus_read(void) {
	if (fd < 0) {
		return false;
	}
	size_t room = 4096;
	long whole = authenticated ? bus_message_size(in, in_size) : 0;
	if (whole > 0 && (size_t)whole > in_size + room) {
		room = (size_t)whole - in_size;
	}
	if (in_capacity - in_size < room) {
		uint8_t *grown = realloc(in, in_size + room);
		if (grown == NULL) {
			drop();
			return false;
		}
		in = grown;
		in_capacity = in_size + room;
	}
	ssize_t count = recv(fd, in + in_size, in_capacity - in_size, MSG_DONTWAIT);
	if (count < 0 && (errno == EINTR || errno == EAGAIN)) {
		return true;
	}
	if (count <= 0) {
		drop();
		return false;
	}
	in_size += (size_t)count;
	size_t pos = 0;
	if (!authenticated) {
		/* The answer to the login is one line of text. */
		uint8_t *line_end = memchr(in, '\n', in_size);
		if (line_end == NULL) {
			return true;
		}
		if (in_size < 2 || memcmp(in, "OK", 2) != 0) {
			fprintf(stderr, "%s: the bus did not let us in\n",
				program_invocation_short_name);
			drop();
			return false;
		}
		authenticated = true;
		pos = (size_t)(line_end - in) + 1;
	}
	reading = true;
	pos = handle_from(pos);
	reading = false;
	if (fd < 0) {
		in_free();
		return false;
	}
	memmove(in, in + pos, in_size - pos);
	in_size -= pos;
	/* A notification can carry a picture of megabytes. Do not keep the room
	 * it took. */
	if (in_size == 0 && in_capacity > 65536) {
		in_free();
	}
	return true;
}

void dbus_close(void) {
	if (fd >= 0) {
		close(fd);
	}
	fd = -1;
	authenticated = false;
	lost_handler = NULL;
	if (!reading) {
		in_free();
	}
	/* Whoever waits for a reply hears that none will come. */
	struct pending *waiting = pending;
	size_t count = pending_count;
	pending = NULL;
	pending_count = pending_room = 0;
	for (size_t i = 0; i < count; i++) {
		waiting[i].reply(NULL, waiting[i].data);
	}
	free(waiting);
}

void dbus_properties(struct bus_reader *reader,
		void (*each)(const char *name, const char *type, struct bus_reader *value, void *data),
		void *data) {
	size_t end = bus_read_array(reader, 8);
	while (!reader->failed && reader->pos < end) {
		bus_read_align(reader, 8);
		const char *name = bus_read_string(reader);
		const char *type = bus_read_signature(reader);
		struct bus_reader value = *reader;
		bus_skip(reader, type);
		if (!reader->failed) {
			each(name, type, &value, data);
		}
	}
}

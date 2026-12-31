/*
 * One connection to a D-Bus bus, for tw's apps: calls with their replies
 * handed to a function, signals and calls from others handed to another, and
 * answers and signals of our own. Messages through bus.c; no library. Only short-lived commands wait for replies with
 * dbus_wait().
 */
#ifndef TW_DBUS_H
#define TW_DBUS_H

#include <stdbool.h>
#include <stdint.h>

#include "bus.h"

/* A reply (or error) to a call, NULL if the connection went before it came. */
typedef void (*dbus_reply)(const struct bus_message *reply, void *data);

enum dbus_bus {
	DBUS_SYSTEM,  /* $DBUS_SYSTEM_BUS_ADDRESS, else the usual socket */
	DBUS_SESSION, /* $DBUS_SESSION_BUS_ADDRESS, else $XDG_RUNTIME_DIR/bus */
};

/*
 * Connects and says Hello. False if it cannot. Signals and calls to us go to
 * `incoming`; the message is its until it returns. A call that cannot be read
 * is answered with an error. `lost` (may be NULL) is called when the
 * connection goes other than by dbus_close(), with its socket's number while it
 * is still open, so that it can be stopped being waited on.
 */
bool dbus_open(enum dbus_bus bus, void (*incoming)(const struct bus_message *message),
	void (*lost)(int fd));
/* A named Unix bus, for callers who already received its address. */
bool dbus_open_at(const char *address, void (*incoming)(const struct bus_message *message),
	void (*lost)(int fd));
/* The socket, to wait on; -1 when not open. */
int dbus_fd(void);
/* Reads what has come and hands it on. False once the bus is gone. */
bool dbus_read(void);
/* Dispatch one batch by this monotonic deadline, in milliseconds. */
bool dbus_wait(long long deadline);
void dbus_close(void);

/* A message is written into the connection's buffer between begin and send;
 * one at a time. */
struct bus_writer *dbus_call(const char *destination, const char *path,
	const char *interface, const char *member, const char *signature);
/* Sends the call; `reply` (if not NULL) gets the answer. */
void dbus_send(dbus_reply reply, void *data);
/* An answer to a call someone made to us, with a body of this signature
 * (NULL for none); then dbus_send(NULL, NULL). Not sent if none is wanted. */
struct bus_writer *dbus_answer(const struct bus_message *call, const char *signature);
/* An error in answer to a call, with `text` for a person (or NULL); sent at
 * once. */
void dbus_answer_error(const struct bus_message *call, const char *error, const char *text);
/* A signal of ours, to one program (`destination`) or to all who ask (NULL);
 * then dbus_send(NULL, NULL). */
struct bus_writer *dbus_signal(const char *destination, const char *path,
	const char *interface, const char *member, const char *signature);
/* Asks the bus for the signals matching `rule` ("type='signal',sender=..."). */
void dbus_match(const char *rule);

/* Reading a{sv} property lists: calls `each` with every name and its value,
 * whose type is `type`; what `each` does not read of it is passed over. */
void dbus_properties(struct bus_reader *reader,
	void (*each)(const char *name, const char *type, struct bus_reader *value, void *data),
	void *data);

#endif

/*
 * Programs, as tw's apps find them and start them. Knows nothing of Wayland.
 */
#ifndef TW_PROC_H
#define TW_PROC_H

#include <stdbool.h>

/* True if `program` can be run: a path, or a name found in $PATH. */
bool proc_found(const char *program);

struct proc_start {
	const char *directory;  /* to start in; NULL: this one's */
	const char *const *env; /* "NAME=value", ..., NULL: added to this one's */
	bool output;            /* what it prints goes where this one's does, else nowhere */
};

/*
 * Starts a program that outlives this one and is not waited for: in a session
 * of its own, with SIGPIPE as programs expect it, nothing to read, and none of
 * this one's files. argv[0] is looked up in $PATH. `how` may be NULL. False,
 * with errno saying why, if it did not start.
 */
bool proc_spawn(const char *const *argv, const struct proc_start *how);

#endif

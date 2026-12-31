/*
 * Programs, as tw's apps find them and start them. Knows nothing of Wayland.
 */
#ifndef TW_PROC_H
#define TW_PROC_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* Read once, keeping the first keep bytes and draining any excess. */
ssize_t proc_collect(int fd, char *output, size_t keep, size_t *used);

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

/*
 * Programs run beside the app, which goes on: a few at a time, the rest
 * waiting their turn, each ended, with what it started, if it takes longer
 * than it is given. The app watches one descriptor, so nothing is polled and
 * nothing wakes while none is running.
 */
enum proc_end {
	PROC_OK,      /* it ended with status 0 */
	PROC_FAILED,  /* with another, or never started */
	PROC_OVERDUE, /* it was ended for taking too long */
};

/* Runs a program, found in $PATH, with nothing to read and its errors going
 * nowhere. `done` is called from proc_ready() or proc_wait() with how it ended
 * and the first `keep` bytes of what it printed ("" if none were asked for),
 * and is never called for a job proc_cancel() dropped. The strings are copied.
 * False if it cannot be queued. */
bool proc_run(const char *const *argv, int limit_ms, size_t keep,
	void (*done)(enum proc_end end, const char *output, void *data), void *data);
/* As proc_run(), for one that must not be cut off half way: proc_cancel() only
 * forgets it, and it goes on, also after this program has gone. */
bool proc_run_lasting(const char *const *argv, int limit_ms,
	void (*done)(enum proc_end end, const char *output, void *data), void *data);
/* To be watched for reading, with proc_ready() called when it can be. */
int proc_fd(void);
void proc_ready(void);
/* Waits until nothing is running or waiting, for `limit_ms` at most. */
void proc_wait(int limit_ms);
/* How many are running or waiting. */
size_t proc_busy(void);
/* How many run at once: 3 unless said, 8 at most. */
void proc_at_once(size_t count);
/* Forgets what waits its turn and would have told `done`: `dropped` is called
 * with each one's data instead. What runs goes on. */
void proc_forget(void (*done)(enum proc_end end, const char *output, void *data),
	void (*dropped)(void *data));
/* Ends what is running (but for proc_run_lasting()'s) and forgets what is
 * waiting. */
void proc_cancel(void);
/* proc_cancel(), and lets go of the descriptor. */
void proc_close(void);

#endif

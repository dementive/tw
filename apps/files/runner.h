/*
 * Programs run in the background for the window: the ones that make
 * thumbnails and draw an icon's SVG. A few at a time, the rest waiting, each
 * ended if it takes too long. The window learns that one is over from a file
 * descriptor, so nothing is polled and nothing runs while none is going.
 */
#ifndef TW_FILES_RUNNER_H
#define TW_FILES_RUNNER_H

#include <stdbool.h>
#include <stddef.h>

/* Called when the window can wait on a new descriptor: `watch(fd, ready)`
 * (NULL to stop). The window gives win_watch(); a test gives its own. */
void runner_init(void (*watch)(int fd, void (*ready)(void)));
/* Runs a program, which is found in $PATH, when there is room. `done` is
 * called with whether it ended with status 0, and is never called if the
 * job is dropped. The strings are copied. False if it cannot be queued. */
bool runner_start(const char *const *argv, void (*done)(bool ok, void *data), void *data);
/* True if `name` is a program in $PATH. */
bool runner_has(const char *name);
/* Ends what is running and forgets what is waiting; their `done` is not
 * called. */
void runner_cancel(void);
/* How many are running or waiting. */
size_t runner_busy(void);
/* Ends those that have run longer than `limit_ms` (they are told as
 * failures) and says in how many ms the next one is due, or 0 if none runs. */
int runner_check(int limit_ms);
void runner_close(void);

#endif

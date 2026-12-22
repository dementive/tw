/* One of a program at a time: the key that started it ends it again. */
#ifndef TW_ONCE_H
#define TW_ONCE_H

#include <stdbool.h>

/*
 * True if this program is the only one of this name; false if another was
 * running, which is ended. The first holds a lock on
 * $XDG_RUNTIME_DIR/<name>.pid until it exits.
 */
bool only_one(const char *name);
/* From now on another may run beside it. */
void only_one_done(void);

#endif

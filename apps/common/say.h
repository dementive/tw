/* What tw's apps say on stderr with -d. */
#ifndef TW_SAY_H
#define TW_SAY_H

#include <stdbool.h>

extern bool verbose; /* -d: every app sets it from its options */

/* A line on stderr, with -d. In one write, since another program may say things
 * to the same log, as Quick Look's viewer does to tw-files'. */
#define say(...) do { if (verbose) say_line(__VA_ARGS__); } while (0)
void say_line(const char *format, ...) __attribute__((format(printf, 1, 2)));

static inline void say_keyboard(void) {
	say("keyboard");
}

#endif

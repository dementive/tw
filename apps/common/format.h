/*
 * Text made from numbers and names: a size as people write it, a date as the
 * file manager shows it, and the order names sort in.
 */
#ifndef TW_FORMAT_H
#define TW_FORMAT_H

#include <stddef.h>
#include <sys/types.h>
#include <time.h>

/* Natural order of two names, case folded; <0, 0, >0. */
int name_compare(const char *a, const char *b);
/* "4.1 KiB", "12 bytes": into `out`. */
void size_format(char *out, size_t length, off_t size);
/* "Today at 14:02", "Yesterday at ...", "Mon 3 Aug ...", with a year when it
 * is not this year: into `out`, for the date `then` seen at `now`. */
void time_format(char *out, size_t length, time_t then, time_t now);

#endif

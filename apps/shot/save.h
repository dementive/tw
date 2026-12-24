/* Pictures as files in the user's pictures folder. */
#ifndef TW_SHOT_SAVE_H
#define TW_SHOT_SAVE_H

#include <stdbool.h>
#include <stddef.h>

/* Saves the bytes under a name of the time and `ending` (".png"), whole or not
 * at all, and never over another. The path, in a new string; NULL, having said
 * why on stderr, if it could not be. */
char *save_picture(const unsigned char *bytes, size_t size, const char *ending);

#endif

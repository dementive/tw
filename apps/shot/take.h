/* The quick way out: a part of a screen's picture, on the clipboard and saved. */
#ifndef TW_SHOT_TAKE_H
#define TW_SHOT_TAKE_H

#include <stdbool.h>

#include "pick.h"
#include "screens.h"

/* Says the file's name on stdout. False if it could not be saved, or not copied. */
bool take(const struct screen *screen, struct pick_box box);

#endif

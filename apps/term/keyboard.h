#ifndef TERM_KEYBOARD_H
#define TERM_KEYBOARD_H
#include <xkbcommon/xkbcommon.h>
#include "screen.h"

bool term_key(struct terminal *t, xkb_keysym_t sym, const char *text, unsigned mods);
void term_release(struct terminal *t, uint32_t code, unsigned mods);
void term_keys_clear(void);
#endif

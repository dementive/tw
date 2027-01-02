/*
 * The keyboard of tw's apps: the compositor's keymap, what is held, keys
 * repeating while held, and dead keys and the compose key. One per program.
 */
#ifndef TW_KEYS_H
#define TW_KEYS_H

#include <stdbool.h>
#include <xkbcommon/xkbcommon.h>

#include "input.h"

struct wl_keyboard;

struct keys_app {
	/* A key was pressed, or repeats: its keysym (with Ctrl or Alt held, a
	 * letter in lower case, whatever Shift and Caps Lock say), the text it
	 * types ("" for none) and what is held. Keys that dead keys or compose
	 * are still putting together are not handed on; the character they make
	 * comes as one. */
	void (*key)(xkb_keysym_t sym, const char *text, unsigned mods);
	/* Optional, for a terminal reporting key-up events. */
	void (*released)(uint32_t code, unsigned mods);
	void (*keyboard_left)(void);
	/* The keyboard came to the app's surface. Optional. */
	void (*entered)(void);
};

/* To be called before the seat is bound. False without the memory for it. */
bool keys_open(const struct keys_app *app);
/* Takes the seat's keyboard (seat.h). */
void keys_listen(struct wl_keyboard *keyboard);
/* To be polled for reading, with keys_repeat() called when it can be. */
int keys_fd(void);
/* Hands on the key being repeated, once: what came due while the app was busy
 * is not made up for. */
void keys_repeat(void);
/* Whether the key app->key is being handed is one held down, repeating. */
bool keys_repeated(void);
/* What is held now. */
unsigned keys_mods(void);
/* Physical code, unshifted symbol, shifted symbol and layout-zero symbol
 * of the current press. Only looked up when requested. */
uint32_t keys_code(void);
xkb_keysym_t keys_level(bool base, int level);
unsigned keys_locks(void);
void keys_close(void);

#endif

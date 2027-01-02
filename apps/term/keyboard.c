/* Kitty's progressive keyboard protocol. A key handled by the terminal
 * itself never gets a release sent to the foreground program. */
#include <stdio.h>
#include <string.h>

#include "keyboard.h"
#include "keys.h"
#include "draw.h"

enum { disambiguate = 1, events = 2, alternate = 4, all = 8, associated = 16 };

struct stroke {
	uint32_t code, shift, base;
	char final;
	unsigned modifier;
};
static struct stroke down[768];

static struct stroke identify(xkb_keysym_t sym, unsigned flags) {
	static const struct {
		xkb_keysym_t sym;
		int number;
		char final;
		unsigned modifier;
	} named[] = {
		{XKB_KEY_Return, 13, 'u', 0}, {XKB_KEY_Escape, 27, 'u', 0},
		{XKB_KEY_BackSpace, 127, 'u', 0}, {XKB_KEY_Tab, 9, 'u', 0},
		{XKB_KEY_ISO_Left_Tab, 9, 'u', 0}, {XKB_KEY_Insert, 2, '~', 0},
		{XKB_KEY_Delete, 3, '~', 0}, {XKB_KEY_Page_Up, 5, '~', 0},
		{XKB_KEY_Page_Down, 6, '~', 0}, {XKB_KEY_Home, 1, 'H', 0},
		{XKB_KEY_End, 1, 'F', 0}, {XKB_KEY_Left, 1, 'D', 0},
		{XKB_KEY_Right, 1, 'C', 0}, {XKB_KEY_Up, 1, 'A', 0}, {XKB_KEY_Down, 1, 'B', 0},
		{XKB_KEY_Shift_L, 57441, 'u', 1}, {XKB_KEY_Shift_R, 57447, 'u', 1},
		{XKB_KEY_Control_L, 57442, 'u', 4}, {XKB_KEY_Control_R, 57448, 'u', 4},
		{XKB_KEY_Alt_L, 57443, 'u', 2}, {XKB_KEY_Alt_R, 57449, 'u', 2},
		{XKB_KEY_Super_L, 57444, 'u', 8}, {XKB_KEY_Super_R, 57450, 'u', 8},
		{XKB_KEY_Caps_Lock, 57358, 'u', 64}, {XKB_KEY_Num_Lock, 57360, 'u', 128},
		{XKB_KEY_Scroll_Lock, 57359, 'u', 0}, {XKB_KEY_Print, 57361, 'u', 0},
		{XKB_KEY_Pause, 57362, 'u', 0}, {XKB_KEY_Menu, 57363, 'u', 0},
		{XKB_KEY_ISO_Level3_Shift, 57453, 'u', 0}, {XKB_KEY_ISO_Level5_Shift, 57454, 'u', 0},
	};
	for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
		if (sym == named[i].sym) {
			return (struct stroke){.code = named[i].number, .final = named[i].final,
				.modifier = named[i].modifier};
		}
	}
	if (sym >= XKB_KEY_F1 && sym <= XKB_KEY_F12) {
		static const int number[] = {1, 1, 13, 1, 15, 17, 18, 19, 20, 21, 23, 24};
		int i = sym - XKB_KEY_F1;
		return (struct stroke){.code = number[i], .final = "PQ~S~~~~~~~~"[i]};
	}
	if (sym >= XKB_KEY_F13 && sym <= XKB_KEY_F35) {
		return (struct stroke){.code = 57376 + sym - XKB_KEY_F13, .final = 'u'};
	}
	static const xkb_keysym_t keypad[] = {
		XKB_KEY_KP_0, XKB_KEY_KP_1, XKB_KEY_KP_2, XKB_KEY_KP_3, XKB_KEY_KP_4,
		XKB_KEY_KP_5, XKB_KEY_KP_6, XKB_KEY_KP_7, XKB_KEY_KP_8, XKB_KEY_KP_9,
		XKB_KEY_KP_Decimal, XKB_KEY_KP_Divide, XKB_KEY_KP_Multiply, XKB_KEY_KP_Subtract,
		XKB_KEY_KP_Add, XKB_KEY_KP_Enter, XKB_KEY_KP_Equal, XKB_KEY_KP_Separator,
		XKB_KEY_KP_Left, XKB_KEY_KP_Right, XKB_KEY_KP_Up, XKB_KEY_KP_Down,
		XKB_KEY_KP_Page_Up, XKB_KEY_KP_Page_Down, XKB_KEY_KP_Home, XKB_KEY_KP_End,
		XKB_KEY_KP_Insert, XKB_KEY_KP_Delete, XKB_KEY_KP_Begin,
	};
	for (size_t i = 0; i < sizeof(keypad) / sizeof(keypad[0]); i++) {
		if (sym == keypad[i]) {
			return (struct stroke){.code = 57399 + i, .final = 'u'};
		}
	}
	struct stroke key = {.code = xkb_keysym_to_utf32(keys_level(false, 0)), .final = 'u'};
	if (!key.code) {
		key.code = xkb_keysym_to_utf32(sym);
	}
	if (flags & alternate) {
		key.shift = xkb_keysym_to_utf32(keys_level(false, 1));
		key.base = xkb_keysym_to_utf32(keys_level(true, 0));
	}
	return key;
}

static void report(struct terminal *t, struct stroke key, unsigned mods, int event, const char *text) {
	char b[512];
	unsigned mask = (mods & KEYS_CTRL ? 4 : 0) | (mods & KEYS_ALT ? 2 : 0) |
		(mods & KEYS_SHIFT ? 1 : 0) | keys_locks();
	mask = event == 3 ? mask & ~key.modifier : mask | key.modifier;
	int n = snprintf(b, sizeof(b), "\033[");
	if (key.code != 1 || key.final == 'u' || event != 1 || mask || *text) {
		n += sprintf(b + n, "%u", key.code);
	}
	bool shifted = key.shift && key.shift != key.code && (mask & 1);
	if (shifted) {
		n += sprintf(b + n, ":%u", key.shift);
	}
	if (key.base && key.base != key.code) {
		n += sprintf(b + n, shifted ? ":%u" : "::%u", key.base);
	}
	if (event != 1 || mask) {
		n += sprintf(b + n, ";%u", mask + 1);
		if (event != 1) {
			n += sprintf(b + n, ":%d", event);
		}
	} else if (*text) {
		b[n++] = ';';
	}
	char sep = ';';
	while (*text && n < (int)sizeof(b) - 16) {
		n += sprintf(b + n, "%c%u", sep, text_character(&text));
		sep = ':';
	}
	b[n++] = key.final;
	t->write(b, n, NULL);
}

bool term_key(struct terminal *t, xkb_keysym_t sym, const char *text, unsigned mods) {
	unsigned flags = t->modes[t->alternate].flags;
	if (!flags) {
		return false;
	}
	if (!(flags & all)) {
		if (*text && !(mods & (KEYS_CTRL | KEYS_ALT))) {
			return false;
		}
		if (!mods && (sym == XKB_KEY_Return || sym == XKB_KEY_Tab || sym == XKB_KEY_BackSpace)) {
			return false;
		}
		if (!(flags & (disambiguate | events))) {
			return false;
		}
	}
	struct stroke key = identify(sym, flags);
	if (!key.code || (key.modifier && !(flags & all))) {
		return false;
	}
	uint32_t code = keys_code();
	if ((flags & events) && code < sizeof(down) / sizeof(down[0])) {
		down[code] = key;
	}
	report(t, key, mods, (flags & events) && keys_repeated() ? 2 : 1,
		(flags & associated) && !(mods & (KEYS_CTRL | KEYS_ALT)) ? text : "");
	return true;
}

void term_release(struct terminal *t, uint32_t code, unsigned mods) {
	if (code < sizeof(down) / sizeof(down[0]) && down[code].code) {
		if (t->modes[t->alternate].flags & events) {
			report(t, down[code], mods, 3, "");
		}
		down[code] = (struct stroke){0};
	}
}

void term_keys_clear(void) {
	memset(down, 0, sizeof(down));
}

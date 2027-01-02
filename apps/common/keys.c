#define _GNU_SOURCE
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon-compose.h>

#include "monotonic.h"
#include "keys.h"
#include "seat.h"

static const struct keys_app *app;
static struct xkb_context *context;
static struct xkb_keymap *keymap;
static struct xkb_state *state;
/* A seat can send several layouts before a key arrives. Keep just its
 * latest read-only mapping, and compile it when input actually needs it. */
static char *pending_map, *compiled_map;
static uint32_t pending_size, compiled_size;
/* Dead keys and compose: the locale's table, several hundred kilobytes of
 * text to read, so not before a key asks for it. */
static struct xkb_compose_table *compose_table;
static struct xkb_compose_state *compose;
static bool compose_tried;

static int repeat_fd = -1;
static int repeat_rate = 25, repeat_delay = 600;
static uint32_t repeat_key, current_code;
static bool repeating; /* the key being handed on is one held down */

static void repeat_stop(void) {
	repeat_key = 0;
	timer_after(repeat_fd, 0);
}

static void repeat_start(uint32_t code) {
	int first = repeat_delay > 0 ? repeat_delay : 1, every = 1000 / repeat_rate;
	struct itimerspec spec = {
		.it_value = milliseconds(first),
		.it_interval = milliseconds(every),
	};
	repeat_key = code;
	if (repeat_fd >= 0) {
		timerfd_settime(repeat_fd, 0, &spec, NULL);
	}
}

unsigned keys_mods(void) {
	static const struct {
		const char *name;
		unsigned mod;
	} named[] = {
		{XKB_MOD_NAME_CTRL, KEYS_CTRL},
		{XKB_MOD_NAME_ALT, KEYS_ALT},
		{XKB_MOD_NAME_SHIFT, KEYS_SHIFT},
	};
	unsigned mods = 0;
	for (size_t i = 0; state != NULL && i < sizeof(named) / sizeof(named[0]); i++) {
		if (xkb_state_mod_name_is_active(state, named[i].name, XKB_STATE_MODS_EFFECTIVE) > 0) {
			mods |= named[i].mod;
		}
	}
	return mods;
}

/* The compose state, made the first time a key that begins a sequence is
 * pressed; NULL before that, and where the locale has no table. */
static struct xkb_compose_state *compose_for(xkb_keysym_t sym) {
	bool begins = sym == XKB_KEY_Multi_key || (sym >= XKB_KEY_dead_grave && sym <= 0xfeaf);
	if (compose != NULL || compose_tried || !begins) {
		return compose;
	}
	compose_tried = true;
	const char *locale = NULL;
	static const char *const variables[] = {"LC_ALL", "LC_CTYPE", "LANG"};
	for (size_t i = 0; i < 3 && (locale == NULL || locale[0] == '\0'); i++) {
		locale = getenv(variables[i]);
	}
	/* tw's apps write UTF-8 whatever the locale says. */
	if (locale == NULL || locale[0] == '\0' || strcmp(locale, "C") == 0 ||
			strcmp(locale, "POSIX") == 0) {
		locale = "en_US.UTF-8";
	}
	compose_table = xkb_compose_table_new_from_locale(context, locale,
		XKB_COMPOSE_COMPILE_NO_FLAGS);
	if (compose_table != NULL) {
		compose = xkb_compose_state_new(compose_table, XKB_COMPOSE_STATE_NO_FLAGS);
	}
	return compose;
}

/* Hands a key to the app; false if a dead key or compose took it. */
static bool key_handle(uint32_t code) {
	current_code = code;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(state, code);
	unsigned mods = keys_mods();
	char text[32];
	int length = xkb_state_key_get_utf8(state, code, text, sizeof(text));
	if ((mods & (KEYS_CTRL | KEYS_ALT)) != 0) {
		/* A shortcut: Ctrl+Shift+N is the letter N as much as Ctrl+N is. */
		sym = xkb_keysym_to_lower(sym);
		if (compose != NULL) {
			xkb_compose_state_reset(compose);
		}
	} else if (compose_for(sym) != NULL &&
			xkb_compose_state_feed(compose, sym) == XKB_COMPOSE_FEED_ACCEPTED) {
		switch (xkb_compose_state_get_status(compose)) {
		case XKB_COMPOSE_COMPOSING:
			return false;
		case XKB_COMPOSE_CANCELLED:
			xkb_compose_state_reset(compose);
			return false;
		case XKB_COMPOSE_COMPOSED:
			sym = xkb_compose_state_get_one_sym(compose);
			length = xkb_compose_state_get_utf8(compose, text, sizeof(text));
			xkb_compose_state_reset(compose);
			if (length <= 0 || length >= (int)sizeof(text)) {
				text[0] = '\0';
			}
			app->key(sym, text, mods);
			return false;
		case XKB_COMPOSE_NOTHING:
			break;
		}
	}
	if (length <= 0 || length >= (int)sizeof(text) || (unsigned char)text[0] < 0x20 ||
			text[0] == 0x7f) {
		text[0] = '\0';
	}
	app->key(sym, text, mods);
	return true;
}

static void map_drop(void) {
	if (pending_map) {
		munmap(pending_map, pending_size);
		pending_map = NULL;
	}
}

static bool layout_ready(void) {
	if (!pending_map) {
		return state != NULL;
	}
	if (pending_size == compiled_size && !memcmp(pending_map, compiled_map, pending_size)) {
		map_drop();
		return true;
	}
	if (repeat_key) {
		repeat_stop();
	}
	if (compose) {
		xkb_compose_state_reset(compose);
	}
	struct xkb_keymap *made = xkb_keymap_new_from_buffer(context, pending_map, pending_size - 1,
		XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	struct xkb_state *next = made ? xkb_state_new(made) : NULL;
	if (!next) {
		xkb_keymap_unref(made);
		xkb_state_unref(state);
		state = NULL;
		compiled_size = 0;
		map_drop();
		return false;
	}
	free(compiled_map);
	compiled_map = pending_size <= 256 * 1024 ? malloc(pending_size) : NULL;
	compiled_size = compiled_map ? pending_size : 0;
	if (compiled_map) {
		memcpy(compiled_map, pending_map, pending_size);
	}
	map_drop();
	xkb_state_unref(state);
	xkb_keymap_unref(keymap);
	keymap = made;
	state = next;
	return true;
}

static void keyboard_keymap(void *data, struct wl_keyboard *from, uint32_t format,
		int32_t fd, uint32_t size) {
	char *text = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size ?
		mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
	close(fd);
	if (text == MAP_FAILED) {
		return;
	}
	if (text[size - 1]) {
		munmap(text, size);
		return;
	}
	map_drop();
	pending_map = text;
	pending_size = size;
	if (state) {
		xkb_state_update_mask(state, 0, 0, 0, 0, 0, 0);
	}
}

static void keyboard_enter(void *data, struct wl_keyboard *from, uint32_t serial,
		struct wl_surface *surface, struct wl_array *held) {
	seat_serial_set(serial);
	if (app->entered != NULL) {
		app->entered();
	}
}

static void keyboard_leave(void *data, struct wl_keyboard *from, uint32_t serial,
		struct wl_surface *surface) {
	/* The protocol promises no release for keys held as the focus goes: a
	 * repeat left running would go on by itself. */
	repeat_stop();
	if (app->keyboard_left) {
		app->keyboard_left();
	}
	if (compose != NULL) {
		xkb_compose_state_reset(compose);
	}
}

static void keyboard_key(void *data, struct wl_keyboard *from, uint32_t serial,
		uint32_t time, uint32_t key, uint32_t key_state) {
	if (!layout_ready()) {
		return;
	}
	uint32_t code = key + 8; /* evdev to XKB */
	if (key_state != WL_KEYBOARD_KEY_STATE_PRESSED) {
		if (app->released) {
			app->released(code, keys_mods());
		}
		if (code == repeat_key) {
			repeat_stop();
		}
		return;
	}
	seat_serial_set(serial);
	bool handed = key_handle(code);
	/* Held, it repeats by the compositor's settings, until let go or until
	 * another key that repeats is pressed. Shift and its like do not, and
	 * leave what is repeating alone. */
	if (handed && repeat_rate > 0 && xkb_keymap_key_repeats(keymap, code)) {
		repeat_start(code);
	} else if (!handed || xkb_keymap_key_repeats(keymap, code)) {
		repeat_stop();
	}
}

static void keyboard_modifiers(void *data, struct wl_keyboard *from, uint32_t serial,
		uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
	/* Even a click can need modifiers before the first key. */
	if ((depressed || latched || locked || group) ? layout_ready() : state != NULL) {
		xkb_state_update_mask(state, depressed, latched, locked, 0, 0, group);
	}
}

static void keyboard_repeat_info(void *data, struct wl_keyboard *from, int32_t rate,
		int32_t delay) {
	repeat_rate = rate;
	repeat_delay = delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
	.keymap = keyboard_keymap,
	.enter = keyboard_enter,
	.leave = keyboard_leave,
	.key = keyboard_key,
	.modifiers = keyboard_modifiers,
	.repeat_info = keyboard_repeat_info,
};

bool keys_open(const struct keys_app *with) {
	app = with;
	context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	repeat_fd = timer_open();
	return context != NULL && repeat_fd >= 0;
}

void keys_listen(struct wl_keyboard *keyboard) {
	wl_keyboard_add_listener(keyboard, &keyboard_listener, NULL);
}

int keys_fd(void) {
	return repeat_fd;
}

void keys_repeat(void) {
	uint64_t due;
	if (read(repeat_fd, &due, sizeof(due)) != sizeof(due) || !layout_ready() || repeat_key == 0) {
		return;
	}
	repeating = true;
	if (!key_handle(repeat_key)) {
		repeat_stop();
	}
	repeating = false;
}

bool keys_repeated(void) {
	return repeating;
}

uint32_t keys_code(void) {
	return current_code;
}

xkb_keysym_t keys_level(bool base, int level) {
	const xkb_keysym_t *syms;
	xkb_layout_index_t layout = base ? 0 : xkb_state_key_get_layout(state, current_code);
	return xkb_keymap_key_get_syms_by_level(keymap, current_code, layout, level, &syms) == 1 ?
		syms[0] : XKB_KEY_NoSymbol;
}

unsigned keys_locks(void) {
	return (xkb_state_mod_name_is_active(state, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0 ? 64 : 0) |
		(xkb_state_mod_name_is_active(state, XKB_MOD_NAME_NUM, XKB_STATE_MODS_LOCKED) > 0 ? 128 : 0) |
		(xkb_state_mod_name_is_active(state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0 ? 8 : 0);
}

void keys_close(void) {
	map_drop();
	free(compiled_map);
	compiled_map = NULL;
	compiled_size = 0;
	xkb_compose_state_unref(compose);
	xkb_compose_table_unref(compose_table);
	xkb_state_unref(state);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);
	compose = NULL;
	compose_table = NULL;
	compose_tried = false;
	state = NULL;
	keymap = NULL;
	context = NULL;
	if (repeat_fd >= 0) {
		close(repeat_fd);
	}
	repeat_fd = -1;
	repeat_key = 0;
}

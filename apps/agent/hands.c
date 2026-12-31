/*
 * tw_agent_v1 and tw_windows_v1 from the client's side: every request is a function
 * that waits for its answer. The contract is in protocols/ and docs/agent.md.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "agent.h"
#include "config.h"
#include "tw-agent-v1-client-protocol.h"
#include "tw-windows-v1-client-protocol.h"

enum {
	hold_kept = 30000,  /* ms a window stays held after the last use */
	marks_kept = 180000, /* and one with something marked in it: the marks go with it */
	copied_most = 1024 * 1024,
};

static struct wl_display *display;
static struct tw_agent_v1 *agent;
static struct tw_windows_v1 *lister;
static bool stopped;
static struct held *all_held;
static unsigned sizes; /* how often a window has said how large it is, or that it is closed */

/* --- What waits for an answer --------------------------------------------------------- */

/* Lives on the stack of the thread that waits. */
struct answer {
	struct answer *next;
	uint32_t object, serial; /* of which window's object; 0: of tw_agent_v1 */
	bool done;
	uint32_t status;         /* or how it came to rest, or a window */
	uint32_t took;
};

static struct answer *answers;
static uint32_t last_serial;

static void answer_expect(struct answer *answer, uint32_t object) {
	*answer = (struct answer){.next = answers, .object = object, .serial = ++last_serial};
	answers = answer;
}

static void answer_drop(struct answer *answer) {
	struct answer **at = &answers;
	while (*at != NULL && *at != answer) {
		at = &(*at)->next;
	}
	if (*at != NULL) {
		*at = answer->next;
	}
}

static void answered(uint32_t object, uint32_t serial, uint32_t status, uint32_t took) {
	for (struct answer *answer = answers; answer != NULL; answer = answer->next) {
		if (answer->object == object && answer->serial == serial) {
			answer->status = status;
			answer->took = took;
			answer->done = true;
		}
	}
}

const char *status_words(enum status status) {
	switch (status) {
	case DONE:
		return "done";
	case GONE:
		return "the window is gone";
	case NOTHING_THERE:
		return "there is nothing of the window at that place";
	case BUSY:
		return "the owner was at work in the same program; of a text the first part may be written: look, and try again";
	case STOPPED:
		return "the owner pressed stop; nothing more is done until they say so";
	case LOCKED:
		return "the screen is locked, and nothing is sent or seen until the owner is back";
	case FAILED:
		return "it cannot be done: no such key, or no memory";
	case CAME:
		return "the owner did something in that window just then; nothing was sent, try again";
	case SILENT:
		break;
	}
	return "tw did not answer";
}

/* --- Windows ---------------------------------------------------------------------------- */

static struct window *gathering, *listed;
static size_t gathered, listed_count;
static bool gather_failed;
static unsigned lists_asked, lists_done;

static void on_monitor(void *data, struct tw_windows_v1 *object, const char *name, uint32_t shown) {
}

static void on_window(void *data, struct tw_windows_v1 *object, uint32_t id, const char *monitor, uint32_t workspace,
		uint32_t flags, const char *app, const char *title) {
	struct window *grown = realloc(gathering, (gathered + 1) * sizeof(*grown));
	if (grown == NULL) {
		gather_failed = true;
		return;
	}
	gathering = grown;
	gathering[gathered++] = (struct window){.id = id, .app = strdup(app != NULL ? app : ""),
		.title = strdup(title != NULL ? title : ""), .monitor = strdup(monitor), .workspace = workspace,
		.focused = flags & TW_WINDOWS_V1_FLAGS_FOCUSED};
}

static void on_list_done(void *data, struct tw_windows_v1 *object) {
	windows_free(listed, listed_count);
	listed = gathering;
	listed_count = gathered;
	gathering = NULL;
	gathered = 0;
	lists_done++;
}

static void on_place(void *data, struct tw_windows_v1 *object, uint32_t id, int32_t x, int32_t y, int32_t width, int32_t height) {
	for (size_t i = 0; i < gathered; i++) {
		if (gathering[i].id == id) {
			gathering[i].seen = true;
		}
	}
}

static void on_levels(void *data, struct tw_windows_v1 *object) {
}

static void on_active(void *data, struct tw_windows_v1 *object, const char *monitor) {
}

static void on_identifier(void *data, struct tw_windows_v1 *object, uint32_t id, const char *identifier) {
}

static bool was_locked; /* and may be still: tw does not say when that ends */

static void on_locked(void *data, struct tw_windows_v1 *object) {
	was_locked = true;
}

static void on_colors(void *data, struct tw_windows_v1 *object, const char *monitor) {
}

static const struct tw_windows_v1_listener windows_events = {
	.monitor = on_monitor,
	.window = on_window,
	.done = on_list_done,
	.levels_changed = on_levels,
	.place = on_place,
	.active = on_active,
	.identifier = on_identifier,
	.locked = on_locked,
	.colors = on_colors,
};

void windows_free(struct window *windows, size_t count) {
	for (size_t i = 0; i < count; i++) {
		free(windows[i].app);
		free(windows[i].title);
		free(windows[i].monitor);
	}
	free(windows);
}

bool windows_now(struct window **windows, size_t *count) {
	*windows = NULL;
	*count = 0;
	unsigned mine = lists_asked++;
	tw_windows_v1_list(lister);
	main_again();
	if (!wait_above(&lists_done, mine, answer_limit) || gather_failed) {
		return false;
	}
	*windows = calloc(listed_count + 1, sizeof(**windows));
	for (size_t i = 0; *windows != NULL && i < listed_count; i++) {
		(*windows)[i] = listed[i];
		(*windows)[i].app = strdup(listed[i].app);
		(*windows)[i].title = strdup(listed[i].title);
		(*windows)[i].monitor = strdup(listed[i].monitor);
	}
	*count = *windows != NULL ? listed_count : 0;
	return *windows != NULL;
}

bool app_is(const char *app, const char *const *apps, size_t count) {
	for (size_t i = 0; i < count; i++) {
		if (strcmp(app, apps[i]) == 0) {
			return true;
		}
	}
	return false;
}

/* --- What was copied --------------------------------------------------------------------- */

static int copy_pipe = -1;
static struct text copying, copied, given;
static uint32_t copy_window;
static bool copied_text; /* and all of it */
static unsigned copies;

static void copy_end(void) {
	if (copy_pipe >= 0) {
		close(copy_pipe);
		copy_pipe = -1;
		text_clear(&copied);
		copied_text = false;
		copied = copying;
		copying = (struct text){0};
	}
}

static void copy_read(void) {
	char bytes[16384];
	ssize_t got = read(copy_pipe, bytes, sizeof(bytes));
	if (got > 0 && copying.length + (size_t)got <= copied_most) {
		text_add(&copying, bytes, (size_t)got);
	} else if (got >= 0 || (errno != EAGAIN && errno != EINTR)) {
		copy_end();
		copied_text = got == 0;
	}
}

/* It is still coming, from a program that may take its time. */
static void copy_wait(void) {
	for (long long until = now_ms() + 2000; copy_pipe >= 0 && now_ms() < until && !halted();) {
		wait_for(NULL, 10);
	}
}

struct clip hands_clip(void) {
	copy_wait();
	if (given.data != NULL) {
		return (struct clip){given.data, true, true};
	}
	return (struct clip){copy_pipe >= 0 ? "" : copied.data, copied_text && copy_pipe < 0, false};
}

unsigned hands_copies(void) {
	return copies;
}

const char *hands_copied(uint32_t *window) {
	copy_wait();
	*window = copy_window;
	return copied.data;
}

/* --- A window that is held ----------------------------------------------------------------- */

static uint32_t id_of(const struct held *held) {
	return wl_proxy_get_id((struct wl_proxy *)held->object);
}

static void on_size(void *data, struct tw_agent_window_v1 *object, int32_t width, int32_t height, uint32_t scale) {
	struct held *held = data;
	held->width = width;
	held->height = height;
	held->scale = scale > 0 ? (int)scale : 120;
	held->sized = true;
	sizes++;
}

static void on_closed(void *data, struct tw_agent_window_v1 *object) {
	struct held *held = data;
	held->closed = held->sized = true;
	sizes++;
	page_forget_window(held->id);
	show_closed(held->id);
	app_event("{\"event\":\"window\",\"window\":%u,\"is\":\"closed\"}", held->id);
}

static void on_opened(void *data, struct tw_agent_window_v1 *object, uint32_t id) {
	struct held *held = data;
	held->opened[held->opened_count++ % (sizeof(held->opened) / sizeof(held->opened[0]))] = id;
	app_event("{\"event\":\"window\",\"window\":%u,\"is\":\"opened\"}", id);
}

static void on_menus(void *data, struct tw_agent_window_v1 *object, uint32_t count, int32_t x, int32_t y, int32_t width,
		int32_t height) {
	struct held *held = data;
	held->menus = count;
	held->menus_x = x;
	held->menus_y = y;
	held->menus_width = width;
	held->menus_height = height;
}

static void on_copied(void *data, struct tw_agent_window_v1 *object, const char *type, int32_t fd) {
	struct held *held = data;
	copy_end();
	text_clear(&copying);
	text_clear(&given);
	copy_window = held->id;
	copies++;
	if (strncmp(type, "text", 4) != 0 && strcmp(type, "UTF8_STRING") != 0 && strcmp(type, "STRING") != 0) {
		close(fd);
		text_clear(&copied);
		text_format(&copied, "(%s)", type);
		copied_text = false;
		return;
	}
	copy_pipe = fd;
}

static void on_done(void *data, struct tw_agent_window_v1 *object, uint32_t serial, uint32_t status) {
	answered(wl_proxy_get_id((struct wl_proxy *)object), serial, status, 0);
}

static void on_settled(void *data, struct tw_agent_window_v1 *object, uint32_t serial, uint32_t rest, uint32_t took) {
	answered(wl_proxy_get_id((struct wl_proxy *)object), serial, rest, took);
}

static void on_program(void *data, struct tw_agent_window_v1 *object, int32_t pid) {
	((struct held *)data)->pid = pid;
}

static void on_rested(void *data, struct tw_agent_window_v1 *object) {
	show_rested(((struct held *)data)->id);
}

static const struct tw_agent_window_v1_listener held_events = {
	.size = on_size,
	.closed = on_closed,
	.opened = on_opened,
	.menus = on_menus,
	.copied = on_copied,
	.done = on_done,
	.settled = on_settled,
	.program = on_program,
	.rested = on_rested,
};

static struct held *held_find(uint32_t id) {
	for (struct held *held = all_held; held != NULL; held = held->next) {
		if (held->id == id) {
			return held;
		}
	}
	return NULL;
}

static void hold_drop(struct held *held, enum status status) {
	struct held **at = &all_held;
	while (*at != held) {
		at = &(*at)->next;
	}
	*at = held->next;
	/* Whoever waits for it hears no more of it. */
	uint32_t object = id_of(held);
	for (struct answer *answer = answers; answer != NULL; answer = answer->next) {
		if (answer->object == object && !answer->done) {
			answer->status = status;
			answer->done = true;
		}
	}
	tw_agent_window_v1_destroy(held->object);
	free(held);
}

struct held *hold(uint32_t id) {
	struct held *held = held_find(id);
	if (held != NULL && held->closed) {
		hold_drop(held, GONE);
		return NULL;
	}
	if (held == NULL) {
		held = calloc(1, sizeof(*held));
		if (held == NULL) {
			return NULL;
		}
		held->id = id;
		held->scale = 120;
		held->object = tw_agent_v1_hold(agent, id);
		tw_agent_window_v1_add_listener(held->object, &held_events, held);
		held->next = all_held;
		all_held = held;
	}
	held->used = now_ms();
	held->quietly = false;
	main_again();
	/* It may be dropped while this waits, so it is looked up again. */
	for (long long until = now_ms() + answer_limit; !held->sized && now_ms() < until && !halted();) {
		wait_above(&sizes, sizes, 1000);
		held = held_find(id);
		if (held == NULL) {
			return NULL;
		}
	}
	return held->closed || !held->sized ? NULL : held;
}

int hold_expire(void) {
	long long now = now_ms();
	int next = -1;
	for (struct held *held = all_held, *after; held != NULL; held = after) {
		after = held->next;
		bool waited = false;
		for (struct answer *answer = answers; answer != NULL; answer = answer->next) {
			waited = waited || answer->object == id_of(held);
		}
		long long left = held->used + (held->marked ? marks_kept : hold_kept) - now;
		if (left <= 0 && !waited && held->sized && held->waited) {
			/* Nobody works in it any more, and it is waited for all the same: that costs no waking. */
			if (!held->quietly) {
				held->quietly = true;
				tw_agent_window_v1_wait(held->object, (uint32_t)held->quiet);
				wl_display_flush(display);
			}
		} else if (left <= 0 && !waited && held->sized) {
			hold_drop(held, GONE);
		} else {
			left = left < 1000 ? 1000 : left;
			next = next < 0 || left < next ? (int)left : next;
		}
	}
	return next;
}

void hold_drop_all(void) {
	while (all_held != NULL) {
		hold_drop(all_held, GONE);
	}
}

/* --- Hands ---------------------------------------------------------------------------------- */

/* Begins something with a window: NULL, and why in `status`, if it cannot be. */
static struct held *begin(uint32_t id, struct answer *answer, enum status *status) {
	struct held *held = hold(id);
	if (held == NULL) {
		*status = GONE;
		return NULL;
	}
	answer_expect(answer, id_of(held));
	return held;
}

/* The window, 0: none. Each row is done in a thread of its own, and none lifts what another set. */
static _Thread_local uint32_t guarded;
static unsigned agent_version; /* of tw's protocol */

/* The same for input, of which there is none after the stop key. */
static struct held *begin_input(uint32_t id, struct answer *answer, enum status *status) {
	*status = STOPPED;
	struct held *held = stopped || halted() ? NULL : begin(id, answer, status);
	if (held != NULL && id == guarded) {
		tw_agent_window_v1_only_if_still(held->object);
	}
	return held;
}

static enum status end(struct answer *answer, int limit) {
	main_again();
	bool in_time = wait_for(&answer->done, limit);
	answer_drop(answer);
	if (!in_time && halted()) {
		/* tw may be waiting for the owner to be still, and would do it then: it does nothing more
		 * for a window that is let go. Whoever else waits there may try again. */
		for (struct held *held = all_held; held != NULL; held = held->next) {
			if (id_of(held) == answer->object) {
				hold_drop(held, BUSY);
				main_again();
				break;
			}
		}
		return STOPPED;
	}
	return !in_time ? SILENT : answer->status > CAME ? FAILED : (enum status)answer->status;
}

/* tw may wait for the owner to be still before it presses a button. */
enum { input_limit = 60000 };

enum status hand_click(uint32_t id, double x, double y, uint32_t button, unsigned count, uint32_t modifiers) {
	struct answer answer;
	enum status status;
	struct held *held = begin_input(id, &answer, &status);
	if (held == NULL) {
		return status;
	}
	tw_agent_window_v1_click(held->object, answer.serial, (int32_t)floor(x), (int32_t)floor(y), button, count, modifiers);
	return end(&answer, input_limit);
}

enum status hand_drag(uint32_t id, double x, double y, double to_x, double to_y) {
	struct answer answer;
	enum status status;
	struct held *held = begin_input(id, &answer, &status);
	if (held == NULL) {
		return status;
	}
	tw_agent_window_v1_drag(held->object, answer.serial, (int32_t)floor(x), (int32_t)floor(y), (int32_t)floor(to_x),
		(int32_t)floor(to_y), 0x110, 0);
	return end(&answer, input_limit);
}

enum status hand_scroll(uint32_t id, double x, double y, int right, int down) {
	struct answer answer;
	enum status status;
	struct held *held = begin_input(id, &answer, &status);
	if (held == NULL) {
		return status;
	}
	tw_agent_window_v1_scroll(held->object, answer.serial, (int32_t)floor(x), (int32_t)floor(y), right, down, 0);
	return end(&answer, input_limit);
}

/* The names people and models give to keys that XKB calls something else. */
static const char *const key_names[][2] = {
	{"enter", "Return"}, {"esc", "Escape"}, {"del", "Delete"}, {"backspace", "BackSpace"}, {"pageup", "Prior"},
	{"pagedown", "Next"}, {"page_up", "Prior"}, {"page_down", "Next"}, {"arrowup", "Up"}, {"arrowdown", "Down"},
	{"arrowleft", "Left"}, {"arrowright", "Right"}, {"ins", "Insert"}, {"spacebar", "space"}, {" ", "space"},
	{"plus", "plus"}, {"+", "plus"}, {"-", "minus"}, {",", "comma"}, {".", "period"}, {"/", "slash"}, {";", "semicolon"},
	{"'", "apostrophe"}, {"`", "grave"}, {"=", "equal"}, {"[", "bracketleft"}, {"]", "bracketright"}, {"\\", "backslash"},
};

static bool key_read(const char *key, uint32_t *symbol, uint32_t *modifiers) {
	*modifiers = 0;
	for (const char *plus; (plus = strchr(key, '+')) != NULL && plus > key && plus[1] != '\0'; key = plus + 1) {
		size_t length = (size_t)(plus - key);
		uint32_t modifier = 0;
		if (length == 5 && strncasecmp(key, "shift", 5) == 0) {
			modifier = TW_AGENT_WINDOW_V1_MODIFIER_SHIFT;
		} else if ((length == 4 && strncasecmp(key, "ctrl", 4) == 0) || (length == 7 && strncasecmp(key, "control", 7) == 0)) {
			modifier = TW_AGENT_WINDOW_V1_MODIFIER_CTRL;
		} else if (length == 3 && strncasecmp(key, "alt", 3) == 0) {
			modifier = TW_AGENT_WINDOW_V1_MODIFIER_ALT;
		} else if ((length == 5 && strncasecmp(key, "super", 5) == 0) || (length == 4 && strncasecmp(key, "meta", 4) == 0)) {
			modifier = TW_AGENT_WINDOW_V1_MODIFIER_SUPER;
		} else {
			return false;
		}
		*modifiers |= modifier;
	}
	for (size_t i = 0; i < sizeof(key_names) / sizeof(key_names[0]); i++) {
		if (strcasecmp(key, key_names[i][0]) == 0) {
			key = key_names[i][1];
			break;
		}
	}
	xkb_keysym_t found = xkb_keysym_from_name(key, XKB_KEYSYM_NO_FLAGS);
	found = found != XKB_KEY_NoSymbol ? found : xkb_keysym_from_name(key, XKB_KEYSYM_CASE_INSENSITIVE);
	*symbol = found;
	return found != XKB_KEY_NoSymbol;
}

bool key_told(const char *key, char name[80], char letter[8]) {
	static const struct { uint32_t modifier; const char *name; } modifiers[] = {
		{TW_AGENT_WINDOW_V1_MODIFIER_CTRL, "ctrl+"}, {TW_AGENT_WINDOW_V1_MODIFIER_ALT, "alt+"},
		{TW_AGENT_WINDOW_V1_MODIFIER_SHIFT, "shift+"}, {TW_AGENT_WINDOW_V1_MODIFIER_SUPER, "super+"},
	};
	uint32_t symbol, held;
	char one[48] = "";
	name[0] = letter[0] = '\0';
	if (!key_read(key, &symbol, &held)) {
		return false;
	}
	/* tw holds shift for a capital letter: "ctrl+K" is ctrl+shift+k. */
	held |= xkb_keysym_to_lower(symbol) != symbol ? (uint32_t)TW_AGENT_WINDOW_V1_MODIFIER_SHIFT : 0;
	for (size_t i = 0; i < sizeof(modifiers) / sizeof(modifiers[0]); i++) {
		if (held & modifiers[i].modifier) {
			strcat(name, modifiers[i].name);
		}
	}
	xkb_keysym_get_name(xkb_keysym_to_lower(symbol), one, sizeof(one));
	strcat(name, one);
	if ((held & ~(uint32_t)TW_AGENT_WINDOW_V1_MODIFIER_SHIFT) == 0 && xkb_keysym_to_utf32(symbol) >= ' ' && symbol != XKB_KEY_Delete) {
		xkb_keysym_to_utf8(symbol, letter, 8);
	}
	return true;
}

enum status hand_key(uint32_t id, const char *key) {
	uint32_t symbol, modifiers;
	struct answer answer;
	enum status status;
	if (!key_read(key, &symbol, &modifiers)) {
		return FAILED;
	}
	struct held *held = begin_input(id, &answer, &status);
	if (held == NULL) {
		return status;
	}
	tw_agent_window_v1_key(held->object, answer.serial, symbol, modifiers);
	return end(&answer, input_limit);
}

enum status hand_text(uint32_t id, const char *text) {
	/* A message of Wayland's holds 4096 bytes. */
	while (*text != '\0') {
		char piece[2048];
		size_t length = strnlen(text, sizeof(piece) - 1);
		while (text[length] != '\0' && ((unsigned char)text[length] & 0xc0) == 0x80) {
			length--;
		}
		memcpy(piece, text, length);
		piece[length] = '\0';
		struct answer answer;
		enum status status;
		struct held *held = begin_input(id, &answer, &status);
		if (held == NULL) {
			return status;
		}
		tw_agent_window_v1_text(held->object, answer.serial, piece);
		status = end(&answer, input_limit);
		if (status != DONE) {
			return status;
		}
		text += length;
	}
	return DONE;
}

enum status hand_still(uint32_t id) {
	struct answer answer;
	enum status status;
	struct held *held = begin_input(id, &answer, &status);
	if (held == NULL) {
		return status;
	}
	/* Nothing to write: tw waits for its turn all the same. */
	tw_agent_window_v1_text(held->object, answer.serial, "");
	return end(&answer, input_limit);
}

enum status hand_guard(uint32_t id) {
	guarded = 0;
	if (agent_version < 3) {
		return hand_still(id);
	}
	struct answer answer;
	enum status status;
	struct held *held = begin_input(id, &answer, &status);
	if (held == NULL) {
		return status;
	}
	tw_agent_window_v1_still(held->object, answer.serial);
	status = end(&answer, input_limit);
	guarded = status == DONE ? id : 0;
	return status;
}

void hand_unguard(void) {
	guarded = 0;
}

bool hands_locked(uint32_t id) {
	was_locked = was_locked && hand_still(id) == LOCKED;
	return was_locked;
}

enum status hand_paste(uint32_t id, const char *text) {
	size_t length = strlen(text);
	int memory = memfd_create("paste", MFD_CLOEXEC);
	if (memory < 0 || write(memory, text, length) != (ssize_t)length || lseek(memory, 0, SEEK_SET) != 0) {
		close(memory);
		return FAILED;
	}
	struct answer answer;
	enum status status;
	struct held *held = begin_input(id, &answer, &status);
	if (held != NULL) {
		tw_agent_window_v1_paste(held->object, answer.serial, "text/plain;charset=utf-8", memory, (uint32_t)length);
		status = end(&answer, input_limit);
		if (status == DONE) {
			text_clear(&given);
			text_put(&given, text);
		}
	}
	close(memory);
	return status != DONE ? status : hand_key(id, "ctrl+v");
}

enum status hand_settle(uint32_t id, int quiet, int first, int limit, const char **rest, unsigned *took) {
	static const char *const rests[] = {"quiet", "unchanged", "restless", "gone"};
	struct answer answer;
	enum status status;
	*rest = "gone";
	*took = 0;
	struct held *held = begin(id, &answer, &status);
	if (held == NULL) {
		return status;
	}
	tw_agent_window_v1_settle(held->object, answer.serial, (uint32_t)quiet, (uint32_t)first, (uint32_t)limit);
	main_again();
	bool in_time = wait_for(&answer.done, limit + answer_limit);
	answer_drop(&answer);
	if (!in_time && halted()) {
		return STOPPED;
	}
	*took = answer.took;
	*rest = in_time && answer.status < 4 ? rests[answer.status] : in_time ? "gone" : "restless";
	return in_time ? DONE : SILENT;
}

enum status hand_capture(uint32_t id, double x, double y, double width, double height, int fd, int to_width, int to_height) {
	struct answer answer;
	enum status status;
	struct held *held = begin(id, &answer, &status);
	if (held == NULL) {
		return status;
	}
	tw_agent_window_v1_capture(held->object, answer.serial, (int32_t)lround(x), (int32_t)lround(y), (int32_t)lround(width),
		(int32_t)lround(height), fd, (uint32_t)to_width, (uint32_t)to_height);
	return end(&answer, answer_limit);
}

enum status hand_mark(uint32_t id, unsigned number, double x, double y, double width, double height) {
	struct held *held = hold(id);
	if (held == NULL) {
		return GONE;
	}
	held->marked = true;
	tw_agent_window_v1_mark(held->object, number, (int32_t)floor(x), (int32_t)floor(y), (int32_t)ceil(width), (int32_t)ceil(height));
	main_again();
	return DONE;
}

void hands_unmark(uint32_t id) {
	for (struct held *held = all_held; held != NULL; held = held->next) {
		for (unsigned i = 0; held->marked && i < marks_most && (id == 0 || held->id == id); i++) {
			tw_agent_window_v1_mark(held->object, i, 0, 0, 0, 0);
		}
		held->marked = held->marked && id != 0 && held->id != id;
	}
	main_again();
}


bool hand_wait(uint32_t id, int quiet) {
	struct held *held = agent_version >= 2 ? hold(id) : NULL;
	if (held == NULL) {
		return false;
	}
	held->waited = true;
	held->quiet = quiet;
	held->used = 0; /* it is only waited for, unless it is worked in already */
	tw_agent_window_v1_wait(held->object, (uint32_t)quiet);
	held->quietly = true;
	main_again();
	return true;
}

void hand_wait_end(uint32_t id) {
	struct held *held = held_find(id);
	if (held != NULL && held->waited) {
		held->waited = held->quietly = false;
		tw_agent_window_v1_wait(held->object, 0);
		main_again();
	}
}

/* --- The desktop --------------------------------------------------------------------------------- */

static int picked_x, picked_y;
static uint32_t pick_serial;

static void on_started(void *data, struct tw_agent_v1 *object, uint32_t serial, uint32_t id) {
	answered(0, serial, id, 0);
	if (id == 0) {
		return; /* it does not start anything now */
	}
	app_event("{\"event\":\"window\",\"window\":%u,\"is\":\"opened\"}", id);
}

static void on_picked(void *data, struct tw_agent_v1 *object, uint32_t id, int32_t x, int32_t y) {
	picked_x = x;
	picked_y = y;
	answered(0, pick_serial, id, 0);
}

static void on_summoned(void *data, struct tw_agent_v1 *object, uint32_t id) {
	work_summoned(id);
}

static void on_stopped(void *data, struct tw_agent_v1 *object) {
	stopped = true;
	work_stopped();
}

static bool noting;

static void on_noted(void *data, struct tw_agent_v1 *object, uint32_t what, uint32_t id, int32_t x, int32_t y,
		uint32_t detail, uint32_t modifiers) {
	show_did(what, id, x, y, detail, modifiers);
}

static void on_note_over(void *data, struct tw_agent_v1 *object, uint32_t why) {
	noting = false;
	show_over(why);
}

bool hands_note(unsigned seconds) {
	struct window *windows;
	size_t count;
	if (agent_version < 2) {
		return false;
	}
	noting = seconds > 0;
	tw_agent_v1_note(agent, seconds);
	/* Where it does not begin tw has said so before it answers this. */
	bool answered = windows_now(&windows, &count);
	windows_free(windows, count);
	return seconds == 0 || (answered && noting);
}

static const struct tw_agent_v1_listener agent_events = {
	.started = on_started,
	.picked = on_picked,
	.summoned = on_summoned,
	.stopped = on_stopped,
	.noted = on_noted,
	.note_over = on_note_over,
};

uint32_t hand_start(const char *command, unsigned workspace, int limit, bool *refused) {
	struct answer answer;
	answer_expect(&answer, 0);
	tw_agent_v1_start(agent, answer.serial, command, workspace);
	main_again();
	wait_for(&answer.done, limit);
	answer_drop(&answer);
	*refused = answer.done && answer.status == 0;
	return answer.done ? answer.status : 0;
}

bool hand_arrange(uint32_t id, const char *what, int value) {
	static const char *const names[] = {"focus", "workspace", "width", "fullscreen", "close", "order"};
	for (uint32_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (strcmp(what, names[i]) == 0) {
			tw_agent_v1_arrange(agent, id, i, value);
			main_again();
			return true;
		}
	}
	return false;
}

uint32_t hand_pick(int *x, int *y) {
	struct answer answer;
	answer_expect(&answer, 0);
	pick_serial = answer.serial;
	tw_agent_v1_pick(agent);
	main_again();
	while (!wait_for(&answer.done, 60000) && !halted()) {
		/* as long as the owner takes */
	}
	answer_drop(&answer);
	*x = picked_x;
	*y = picked_y;
	return answer.status;
}

bool hands_stopped(void) {
	return stopped;
}

void hands_resume(void) {
	stopped = false;
	tw_agent_v1_resume(agent);
	main_again();
}

/* --- The connection -------------------------------------------------------------------------------- */

static void on_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
	if (strcmp(interface, tw_agent_v1_interface.name) == 0) {
		agent_version = version < 3 ? version : 3;
		agent = wl_registry_bind(registry, name, &tw_agent_v1_interface, agent_version);
		tw_agent_v1_add_listener(agent, &agent_events, NULL);
	} else if (strcmp(interface, tw_windows_v1_interface.name) == 0) {
		lister = wl_registry_bind(registry, name, &tw_windows_v1_interface, version < 4 ? version : 4);
		tw_windows_v1_add_listener(lister, &windows_events, NULL);
	}
}

static void on_global_gone(void *data, struct wl_registry *registry, uint32_t name) {
}

static const struct wl_registry_listener registry_events = {on_global, on_global_gone};

bool hands_open(void) {
	/* Only over the connection that tw made for it; any other is not shown tw_agent_v1. */
	display = getenv("WAYLAND_SOCKET") != NULL ? wl_display_connect(NULL) : NULL;
	if (display == NULL) {
		return false;
	}
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_events, NULL);
	bool there = wl_display_roundtrip(display) >= 0 && agent != NULL && lister != NULL;
	wl_registry_destroy(registry);
	return there;
}

void hands_close(void) {
	hold_drop_all();
	copy_end();
	text_clear(&copying);
	text_clear(&copied);
	text_clear(&given);
	windows_free(listed, listed_count);
	windows_free(gathering, gathered);
	listed = gathering = NULL;
	if (lister != NULL) {
		tw_windows_v1_destroy(lister);
	}
	if (agent != NULL) {
		tw_agent_v1_destroy(agent);
	}
	if (display != NULL) {
		wl_display_flush(display);
		wl_display_disconnect(display);
	}
	display = NULL;
}

int hands_fd(void) {
	return wl_display_get_fd(display);
}

bool hands_flush(void) {
	while (wl_display_prepare_read(display) != 0) {
		if (wl_display_dispatch_pending(display) < 0) {
			return false;
		}
	}
	return wl_display_flush(display) >= 0 || errno == EAGAIN;
}

bool hands_ready(bool readable) {
	if (!readable) {
		wl_display_cancel_read(display);
		return true;
	}
	return wl_display_read_events(display) >= 0 && wl_display_dispatch_pending(display) >= 0;
}

void hands_fds(struct pollfd *add, size_t *count) {
	if (add == NULL) {
		if (copy_pipe >= 0) {
			copy_read();
		}
	} else if (copy_pipe >= 0) {
		add[(*count)++] = (struct pollfd){.fd = copy_pipe, .events = POLLIN};
	}
}

/*
 * tw-control: what a bar and its menus would give, in one box. The windows
 * and workspaces, the time, Wi-Fi, Bluetooth, volume and where it plays, the
 * microphone, brightness, the battery and the power mode, the monitors, and
 * locking, logging out, restarting and powering off.
 *
 * tw starts it for Mod+Escape; it is gone again on Escape, and the same key
 * closes it. While it is closed nothing of it runs.
 *
 *   tw-control      the box
 *   -d              say what it does, on stderr
 *
 * Keys: Up and Down pick a row, Left and Right change it, Return opens it or
 * does it (the Windows, Wi-Fi and Bluetooth rows open a list of windows and
 * workspaces, networks or devices, where Return goes there or connects and
 * Escape comes back). Logging out, restarting and
 * powering off ask for Return a second time.
 *
 * The windows and workspaces are tw's, asked for over tw_windows_v1 (tw's
 * own protocol) as the box opens and whenever the list is opened.
 *
 * Wi-Fi is iwd's and Bluetooth BlueZ's, asked over the system bus with no
 * library (apps/common/dbus.c); a network's password is typed here, when iwd
 * asks for it. Volume goes through wpctl, the power mode through tw-power and
 * Bluetooth on and off through tw-bluetooth; the screen's light and the
 * battery are read from /sys, and logind is asked to set the light.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

#include "box.h"
#include "config.h"
#include "parse.h"
#include "dbus.h"
#include "light.h"
#include "set.h"
#include "draw.h"
#include "proc.h"
#include "once.h"
#include "say.h"
#include "tw-windows-v1-client-protocol.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))


static void copy(char *to, size_t size, const char *from) {
	snprintf(to, size, "%s", from != NULL ? from : "");
}

/* What the box says on its last line until the next key: a question, or how
 * something went. */
static char status[160];

static void tell(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void tell(const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(status, sizeof(status), format, args);
	va_end(args);
	say("status: %s", status);
	box_redraw();
}

/* --- Programs ---------------------------------------------------------------- */

/*
 * Every program that is asked something or told to do something runs beside the
 * box (proc.h), which goes on taking keys: one that hangs, as wpctl does when
 * PipeWire does, costs its row and not the box. A limit ends it.
 */
enum {
	ask_limit_ms = 3000,     /* a question */
	change_limit_ms = 10000, /* volume, output, light */
	switch_limit_ms = 60000, /* Bluetooth, a power profile: services start */
};

static void command_say(const char *const argv[]) {
	char line[512] = "";
	for (size_t i = 0, at = 0; argv[i] != NULL && at < sizeof(line); i++) {
		at += (size_t)snprintf(line + at, sizeof(line) - at, "%s%s", i > 0 ? " " : "", argv[i]);
	}
	say("run %s", line);
}

/* Runs a program that switches something on or off, which may take a while and
 * is not cut off by the box closing; `done` when it has, if the box is there. */
static bool command_switch(void (*done)(enum proc_end end, const char *output, void *data),
		const char *const argv[]) {
	command_say(argv);
	return proc_run_lasting(argv, switch_limit_ms, done, NULL);
}

/* Whether a command's program is installed. */
static bool installed(const char *command) {
	char program[256];
	snprintf(program, sizeof(program), "%.*s", (int)strcspn(command, " "), command);
	return proc_found(program);
}

/* Starts a command that is to outlive this program: a monitors box, the
 * locker, a restart. */
static void command_leave(const char *command) {
	say("start %s", command);
	static const struct proc_start how = {.output = true};
	if (!proc_spawn((const char *const[]){"/bin/sh", "-c", command, NULL}, &how)) {
		say("cannot start a shell: %s", strerror(errno));
	}
}

/* --- Sound and light --------------------------------------------------------- */

/* Whether a program that was asked about something answered, had nothing to
 * say of it (no microphone, no backlight), or is there and said what could not
 * be read: then the row says so, and does not silently go. Until the answer is
 * in, the row waits for it. */
enum answer { ANSWER_NONE, ANSWER_PENDING, ANSWER_READ, ANSWER_UNREAD };

static struct {
	enum answer speakers, mic;
	int volume;   /* percent */
	bool muted, mic_muted;
	struct sound_output outputs[8];
	size_t output_count;
	int asking; /* questions not answered yet */
	bool again; /* and another look is wanted after them */
} sound;

static struct {
	enum answer state;
	struct light light;
	int percent;
	int setting; /* levels asked of logind and not answered yet */
} screen;

/*
 * Changes asked for, one running at a time, the rest added up meanwhile: a key
 * held while a program is slow does not start one for every repeat, and none of
 * them is lost. The box shows what was asked for at once, and what the programs
 * then say once nothing is left to do.
 */
static struct {
	bool busy;
	bool sound;         /* to be looked at again afterwards */
	int volume, output; /* steps, + up; places along the list */
	bool mute, mic;     /* an odd number of toggles */
} queued;

static void sound_read(void);
static void light_read(void);
static const char *sys_root(void);
static void changes_next(void);

static void sound_answered(void) {
	if (--sound.asking == 0 && sound.again) {
		sound.again = false;
		sound_read();
	}
	box_redraw();
}

/* A volume: nothing printed, or no wpctl, is no such device. */
static void volume_answer(enum proc_end end, const char *text, void *data) {
	bool mic = data != NULL;
	int percent = 0;
	bool muted = false;
	enum answer answer = end == PROC_OVERDUE ? ANSWER_UNREAD :
		end != PROC_OK || text[0] == '\0' ? ANSWER_NONE :
		volume_parse(text, &percent, &muted) ? ANSWER_READ : ANSWER_UNREAD;
	if (answer != ANSWER_READ && !installed("wpctl")) {
		answer = ANSWER_NONE;
	} else if (answer == ANSWER_NONE && !mic) {
		/* The speakers not answering at all, with wpctl there, is PipeWire
		 * gone: worth a row, where a machine with no microphone is not. */
		answer = ANSWER_UNREAD;
	}
	/* What was asked before the last change is old news. */
	if (!(queued.busy && queued.sound)) {
		if (mic) {
			sound.mic = answer;
			sound.mic_muted = muted;
		} else {
			sound.speakers = answer;
			sound.volume = percent;
			sound.muted = muted;
		}
	}
	sound_answered();
}

static void outputs_answer(enum proc_end end, const char *text, void *data) {
	if (!(queued.busy && queued.sound)) {
		sound.output_count = end == PROC_OK ?
			outputs_parse(text, sound.outputs, LENGTH(sound.outputs)) : 0;
	}
	sound_answered();
}

static void sound_read(void) {
	if (sound.asking > 0) {
		sound.again = true;
		return;
	}
	static const char *const speakers[] = {"wpctl", "get-volume", SPEAKERS, NULL};
	static const char *const mic[] = {"wpctl", "get-volume", MICROPHONE, NULL};
	static const char *const status_of[] = {"wpctl", "status", NULL};
	sound.asking += proc_run(speakers, ask_limit_ms, 255, volume_answer, NULL);
	sound.asking += proc_run(mic, ask_limit_ms, 255, volume_answer, &sound);
	/* All of it: the programs come first and can be many, the outputs after. */
	sound.asking += proc_run(status_of, ask_limit_ms, 65535, outputs_answer, NULL);
}

/* The screen's light, from /sys; a machine with no backlight has no row. */
static void light_read(void) {
	/* With a level on its way, what /sys says is old news. */
	if (screen.setting > 0) {
		return;
	}
	enum light_found found = light_find(sys_root(), LIGHT_SCREEN, &screen.light);
	screen.state = found == LIGHT_FOUND ? ANSWER_READ : found == LIGHT_UNREAD ? ANSWER_UNREAD :
		ANSWER_NONE;
	screen.percent = light_percent(&screen.light);
	say("light %s %d%%", screen.light.name, screen.percent);
	box_redraw();
}

static void light_answered(const struct bus_message *reply, void *data) {
	(void)data;
	bool refused = reply == NULL || reply->type != BUS_RETURN;
	if (refused) {
		tell("The brightness could not be set.");
	}
	if (--screen.setting == 0) {
		light_read();
	}
}

static void changed(enum proc_end end, const char *output, void *data) {
	queued.busy = false;
	if (end == PROC_OVERDUE) {
		/* What waits would only wait the same. */
		tell("It did not answer.");
		queued.volume = queued.output = 0;
		queued.mute = queued.mic = false;
	}
	changes_next();
	if (!queued.busy && queued.sound) {
		queued.sound = false;
		sound_read();
	}
}

static void change(const char *const argv[]) {
	command_say(argv);
	queued.busy = proc_run(argv, change_limit_ms, 0, changed, NULL);
}

/* Starts the next change that waits, if none is running. */
static void changes_next(void) {
	if (queued.busy) {
		return;
	}
	char step[16];
	if (queued.volume != 0) {
		snprintf(step, sizeof(step), "%d%%%c", abs(queued.volume) * volume_step,
			queued.volume > 0 ? '+' : '-');
		queued.volume = 0;
		queued.sound = true;
		change((const char *const[]){"wpctl", "set-volume", "-l", "1.0", SPEAKERS, step, NULL});
	} else if (queued.mute) {
		queued.mute = false;
		queued.sound = true;
		change((const char *const[]){"wpctl", "set-mute", SPEAKERS, "toggle", NULL});
	} else if (queued.mic) {
		queued.mic = false;
		queued.sound = true;
		change((const char *const[]){"wpctl", "set-mute", MICROPHONE, "toggle", NULL});
	} else if (queued.output != 0 && sound.output_count > 0) {
		size_t at = 0;
		for (size_t i = 0; i < sound.output_count; i++) {
			at = sound.outputs[i].chosen ? i : at;
		}
		long count = (long)sound.output_count;
		size_t next = (size_t)((((long)at + queued.output) % count + count) % count);
		queued.output = 0;
		queued.sound = true;
		sound.outputs[at].chosen = false;
		sound.outputs[next].chosen = true;
		snprintf(step, sizeof(step), "%d", sound.outputs[next].id);
		change((const char *const[]){"wpctl", "set-default", step, NULL});
	} else {
		queued.output = 0;
	}
}

static int percent_within(int percent, int least) {
	return percent < least ? least : percent > 100 ? 100 : percent;
}

static void volume_change(int by) {
	queued.volume += by;
	sound.volume = percent_within(sound.volume + by * volume_step, 0);
	changes_next();
}

/* Asked of logind at once, however many are still on their way: it takes them
 * in order, and each says the whole level. */
static void light_change(int by) {
	if (screen.state != ANSWER_READ) {
		return;
	}
	char step[16];
	snprintf(step, sizeof(step), "%d%%%c", abs(by) * brightness_step, by > 0 ? '+' : '-');
	long level = light_changed(&screen.light, step, brightness_least);
	if (level < 0 || level == screen.light.now) {
		return;
	}
	if (dbus_fd() < 0) {
		tell("No system bus to set the brightness with.");
		return;
	}
	say("brightness %s %ld", screen.light.name, level);
	screen.light.now = level;
	screen.percent = light_percent(&screen.light);
	screen.setting++;
	light_set(&screen.light, level, light_answered, NULL);
	box_redraw();
}

static void output_change(int by) {
	queued.output += by;
	changes_next();
}

static void mute_toggle(bool mic) {
	if (mic) {
		queued.mic = !queued.mic;
		sound.mic_muted = !sound.mic_muted;
	} else {
		queued.mute = !queued.mute;
		sound.muted = !sound.muted;
	}
	changes_next();
}

/* --- Battery and power mode -------------------------------------------------- */

static const char *sys_root(void) {
	const char *sys = getenv("TW_SYS"); /* the tests point it at a made-up machine */
	return sys != NULL ? sys : "/sys";
}

static bool file_read(const char *path, char *out, size_t size) {
	FILE *stream = fopen(path, "re");
	if (stream == NULL) {
		return false;
	}
	bool got = fgets(out, (int)size, stream) != NULL;
	fclose(stream);
	if (!got) {
		out[0] = '\0';
	}
	out[strcspn(out, "\n")] = '\0';
	return got;
}

static long supply_value(const char *dir, const char *name) {
	char path[4096], text[64];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	return file_read(path, text, sizeof(text)) ? atol(text) : -1;
}

static char battery[96];  /* "74%, 3 h 10 min left"; "" without one */
static char profile[32];  /* "saver"; "" without tw-power */
static bool profile_busy;

static void battery_read(void) {
	battery[0] = '\0';
	char dir_path[4096];
	snprintf(dir_path, sizeof(dir_path), "%s/class/power_supply", sys_root());
	DIR *dir = opendir(dir_path);
	struct dirent *found;
	while (dir != NULL && (found = readdir(dir)) != NULL) {
		char supply[4400], path[4500], type[32], state[32] = "", scope[32] = "";
		snprintf(supply, sizeof(supply), "%s/%s", dir_path, found->d_name);
		snprintf(path, sizeof(path), "%s/type", supply);
		if (found->d_name[0] == '.' || !file_read(path, type, sizeof(type)) ||
				strcmp(type, "Battery") != 0) {
			continue;
		}
		/* A mouse's or a pen's battery is not the machine's. */
		snprintf(path, sizeof(path), "%s/scope", supply);
		if (file_read(path, scope, sizeof(scope)) && strcmp(scope, "Device") == 0) {
			continue;
		}
		long capacity = supply_value(supply, "capacity");
		snprintf(path, sizeof(path), "%s/status", supply);
		file_read(path, state, sizeof(state));
		/* Energy in µWh and power in µW, or charge in µAh and current in µA. */
		long now = supply_value(supply, "energy_now"), full = supply_value(supply, "energy_full");
		long rate = supply_value(supply, "power_now");
		if (now < 0 || rate < 0) {
			now = supply_value(supply, "charge_now");
			full = supply_value(supply, "charge_full");
			rate = supply_value(supply, "current_now");
		}
		long minutes = -1;
		if (rate > 0 && strcmp(state, "Discharging") == 0 && now >= 0) {
			minutes = now * 60 / rate;
		} else if (rate > 0 && strcmp(state, "Charging") == 0 && full > now && now >= 0) {
			minutes = (full - now) * 60 / rate;
		}
		int at = snprintf(battery, sizeof(battery), "%ld%%", capacity < 0 ? 0 : capacity);
		if (minutes >= 0) {
			snprintf(battery + at, sizeof(battery) - (size_t)at, ", %ld h %ld min %s",
				minutes / 60, minutes % 60, strcmp(state, "Charging") == 0 ? "to full" : "left");
		} else if (strcmp(state, "Charging") == 0 || strcmp(state, "Full") == 0 ||
				strcmp(state, "Not charging") == 0) {
			snprintf(battery + at, sizeof(battery) - (size_t)at, ", %s",
				strcmp(state, "Charging") == 0 ? "charging" : "on the charger");
		}
		break;
	}
	if (dir != NULL) {
		closedir(dir);
	}
}

/* tw-power says "Power profile: saver (platform: quiet, CPUs: power)". */
static void profile_answer(enum proc_end end, const char *text, void *data) {
	if (!profile_busy) {
		const char *at = end == PROC_OK ? strstr(text, "profile: ") : NULL;
		profile[0] = '\0';
		if (at != NULL) {
			at += 9;
			snprintf(profile, sizeof(profile), "%.*s", (int)strcspn(at, " \n"), at);
		}
	}
	box_redraw();
}

static void profile_read(void) {
	static const char *const ask[] = {profile_command, NULL};
	if (installed(profile_command)) {
		proc_run(ask, ask_limit_ms, 255, profile_answer, NULL);
	} else {
		profile[0] = '\0';
	}
}

static void profile_done(enum proc_end end, const char *output, void *data) {
	profile_busy = false;
	profile_read();
	if (end != PROC_OK) {
		tell("The power mode could not be changed.");
	}
	box_redraw();
}

static void profile_change(int by) {
	if (profile_busy) {
		return;
	}
	size_t at = LENGTH(profiles);
	for (size_t i = 0; i < LENGTH(profiles); i++) {
		at = strcmp(profiles[i], profile) == 0 ? i : at;
	}
	long next = (long)at + by;
	if (at == LENGTH(profiles) || next < 0 || next >= (long)LENGTH(profiles)) {
		return;
	}
	const char *const argv[] = {profile_command, profiles[next], NULL};
	if (command_switch(profile_done, argv)) {
		profile_busy = true;
		copy(profile, sizeof(profile), profiles[next]);
	}
}

/* --- The language model ------------------------------------------------------ */

static char model[16]; /* "auto"; "" without tw-model or the service */
static char card[16];  /* what the graphics card is wanted for: "taken" */
static bool model_busy;

/* tw-model says "Model: auto (graphics card: free)". */
static void model_answer(enum proc_end end, const char *text, void *data) {
	if (!model_busy) {
		char said[2][16] = {"", ""};
		if (end != PROC_OK ||
				sscanf(text, "Model: %15s (graphics card: %15[a-z])", said[0], said[1]) != 2) {
			said[0][0] = said[1][0] = '\0';
		}
		copy(model, sizeof(model), said[0]);
		copy(card, sizeof(card), said[1]);
	}
	box_redraw();
}

/* The tests have a service of their own. */
static const char *service_path(void) {
	const char *path = getenv("TW_MODEL_SERVICE");
	return path != NULL ? path : model_service;
}

static void model_read(void) {
	static const char *const ask[] = {model_command, NULL};
	if (model[0] != '\0') {
		proc_run(ask, ask_limit_ms, 255, model_answer, NULL);
	}
}

static void model_done(enum proc_end end, const char *output, void *data) {
	model_busy = false;
	model_read();
	if (end != PROC_OK) {
		tell("The model could not be switched.");
	}
	box_redraw();
}

static void model_change(int by) {
	if (model_busy) {
		return;
	}
	size_t at = LENGTH(models);
	for (size_t i = 0; i < LENGTH(models); i++) {
		at = strcmp(models[i], model) == 0 ? i : at;
	}
	long next = (long)at + by;
	if (at == LENGTH(models) || next < 0 || next >= (long)LENGTH(models)) {
		return;
	}
	const char *const argv[] = {model_command, models[next], NULL};
	if (command_switch(model_done, argv)) {
		model_busy = true;
		copy(model, sizeof(model), models[next]);
		card[0] = '\0'; /* not known until it has switched */
	}
}

/* --- Which page, and lists that change while looked at ------------------------ */

enum page { PAGE_MAIN, PAGE_WIFI, PAGE_BLUETOOTH, PAGE_WINDOWS };
static enum page page;
static size_t cursor, first; /* the row picked on this page, the one at the top */

/*
 * A list read again while it is on screen: what was in it keeps its place, what
 * is new goes under it, and the cursor stays on what it was on. A list that
 * sorted itself anew would put another network or device under the cursor, or
 * the pointer, as it was about to be picked.
 */
enum { path_room = 160, list_room = 64 };
struct places {
	char paths[list_room][path_room]; /* of the rows, as they were */
	size_t count;
	char picked[path_room];           /* the one under the cursor, "" if none */
};

/* Item `i` of a list: what begins every one is its object's path. */
static const char *path_of(const void *items, size_t size, size_t i) {
	return (const char *)items + i * size;
}

/* Notes the rows of `list`, if that is the page shown. Row 0 is its switch. */
static void places_note(struct places *places, enum page list, const void *items, size_t size,
		const size_t *order, size_t count) {
	places->count = page == list ? count : 0;
	places->picked[0] = '\0';
	for (size_t i = 0; i < places->count; i++) {
		memcpy(places->paths[i], path_of(items, size, order[i]), path_room);
	}
	if (page == list && cursor > 0 && cursor - 1 < places->count) {
		memcpy(places->picked, places->paths[cursor - 1], path_room);
	}
}

/* Puts the new order of the list back into the places noted. */
static void places_keep(const struct places *places, const void *items, size_t size,
		size_t *order, size_t count) {
	size_t kept[list_room], n = 0;
	bool used[list_room] = {false};
	for (size_t i = 0; i < places->count; i++) {
		for (size_t j = 0; j < count; j++) {
			if (!used[j] && strcmp(path_of(items, size, order[j]), places->paths[i]) == 0) {
				kept[n++] = order[j];
				used[j] = true;
				break;
			}
		}
	}
	for (size_t j = 0; j < count; j++) {
		if (!used[j]) {
			kept[n++] = order[j];
		}
	}
	memcpy(order, kept, n * sizeof(*order));
	for (size_t i = 0; places->picked[0] != '\0' && i < count; i++) {
		if (strcmp(path_of(items, size, order[i]), places->picked) == 0) {
			/* Rows above it have gone: the view goes with the cursor. */
			long at_top = (long)first + (long)(i + 1) - (long)cursor;
			first = at_top > 0 ? (size_t)at_top : 0;
			cursor = i + 1;
		}
	}
}

/* --- Wi-Fi: iwd -------------------------------------------------------------- */

#define IWD "net.connman.iwd"
#define AGENT_PATH "/tw/control"

struct network {
	char path[path_room]; /* first: see path_of() */
	char name[64];
	char type[16];   /* "open", "psk", "8021x" */
	bool connected, known;
	int strength;    /* in hundredths of a dBm */
	bool in_range;   /* in the last scan */
};

static struct {
	bool there;           /* iwd answers */
	bool powered;
	char device[160], station[160];
	char state[32];       /* "connected", "connecting", "disconnected" */
	bool asking, again;   /* a look is under way, and another is wanted */
	bool agent;           /* our agent is registered */
	struct network networks[64];
	size_t network_count;
	size_t order[64];     /* in range, strongest first */
	size_t order_count;
	char connecting[64];  /* the network being connected to */
} wifi;

/* A password iwd is waiting for: the call to answer, and what is typed. */
static struct {
	bool asked;
	uint32_t serial;
	char sender[64];
	char network[64];
	char typed[128];
} secret;

struct object_look {
	const char *path, *interface;
	struct network *network;
};

/* A look under way: what it finds is put aside until it is complete, so that
 * the list on screen is whole all the while. */
static struct network *looked;
static size_t looked_count;

static struct network *network_at(const char *path) {
	if (looked == NULL) {
		return NULL;
	}
	for (size_t i = 0; i < looked_count; i++) {
		if (strcmp(looked[i].path, path) == 0) {
			return &looked[i];
		}
	}
	struct network *network = NULL;
	if (looked_count < LENGTH(wifi.networks)) {
		network = &looked[looked_count++];
	}
	/* Full: the user's own have the place of one that is not. */
	for (size_t i = looked_count; network == NULL && i-- > 0;) {
		if (!looked[i].connected && !looked[i].known) {
			network = &looked[i];
		}
	}
	if (network == NULL) {
		return NULL;
	}
	*network = (struct network){0};
	copy(network->path, sizeof(network->path), path);
	return network;
}

static bool read_bool(const char *type, struct bus_reader *value) {
	return strcmp(type, "b") == 0 && bus_read_u32(value) != 0;
}

static const char *read_text(const char *type, struct bus_reader *value) {
	return strcmp(type, "s") == 0 || strcmp(type, "o") == 0 ? bus_read_string(value) : "";
}

static void iwd_property(const char *name, const char *type, struct bus_reader *value,
		void *data) {
	struct object_look *look = data;
	if (strcmp(look->interface, IWD ".Device") == 0) {
		copy(wifi.device, sizeof(wifi.device), look->path);
		if (strcmp(name, "Powered") == 0) {
			wifi.powered = read_bool(type, value);
		}
	} else if (strcmp(look->interface, IWD ".Station") == 0) {
		copy(wifi.station, sizeof(wifi.station), look->path);
		if (strcmp(name, "State") == 0) {
			copy(wifi.state, sizeof(wifi.state), read_text(type, value));
		}
	} else if (strcmp(look->interface, IWD ".Network") == 0 && look->network != NULL) {
		if (strcmp(name, "Name") == 0) {
			copy(look->network->name, sizeof(look->network->name), read_text(type, value));
		} else if (strcmp(name, "Type") == 0) {
			copy(look->network->type, sizeof(look->network->type), read_text(type, value));
		} else if (strcmp(name, "Connected") == 0) {
			look->network->connected = read_bool(type, value);
		} else if (strcmp(name, "KnownNetwork") == 0) {
			look->network->known = true;
		}
	}
}

/* GetManagedObjects' answer: a{oa{sa{sv}}}, every object with every
 * interface it has and their properties. */
static void objects_read(struct bus_reader *reader,
		void (*property)(const char *, const char *, struct bus_reader *, void *),
		bool (*wanted)(struct object_look *look)) {
	size_t end = bus_read_array(reader, 8);
	while (!reader->failed && reader->pos < end) {
		bus_read_align(reader, 8);
		struct object_look look = {.path = bus_read_string(reader)};
		size_t interfaces_end = bus_read_array(reader, 8);
		while (!reader->failed && reader->pos < interfaces_end) {
			bus_read_align(reader, 8);
			look.interface = bus_read_string(reader);
			look.network = NULL;
			if (wanted(&look)) {
				dbus_properties(reader, property, &look);
			} else {
				bus_skip(reader, "a{sv}");
			}
		}
	}
}

static bool iwd_wanted(struct object_look *look) {
	if (strcmp(look->interface, IWD ".Network") == 0) {
		look->network = network_at(look->path);
	}
	return strncmp(look->interface, IWD ".", sizeof(IWD)) == 0;
}

static void iwd_refresh(void);

static void iwd_finished(void) {
	wifi.asking = false;
	if (wifi.again) {
		wifi.again = false;
		iwd_refresh();
	}
	box_redraw();
}

/* The look is complete: the list is what it found, with the networks in
 * range in the order given, but for the places those on screen already have. */
static void wifi_take(size_t *order, size_t count) {
	struct places places;
	places_note(&places, PAGE_WIFI, wifi.networks, sizeof(wifi.networks[0]), wifi.order,
		wifi.order_count);
	if (looked != NULL) {
		memcpy(wifi.networks, looked, looked_count * sizeof(*looked));
	}
	wifi.network_count = looked != NULL ? looked_count : 0;
	free(looked);
	looked = NULL;
	places_keep(&places, wifi.networks, sizeof(wifi.networks[0]), order, count);
	memcpy(wifi.order, order, count * sizeof(*order));
	wifi.order_count = count;
	iwd_finished();
}

/* GetOrderedNetworks' answer: a(on), the networks in range, strongest first. */
static void iwd_ordered(const struct bus_message *reply, void *data) {
	size_t order[LENGTH(wifi.order)], count = 0;
	if (reply != NULL && reply->type == BUS_RETURN) {
		struct bus_reader reader = reply->body;
		size_t end = bus_read_array(&reader, 8);
		while (!reader.failed && reader.pos < end && count < LENGTH(order)) {
			bus_read_align(&reader, 8);
			const char *path = bus_read_string(&reader);
			int strength = bus_read_i16(&reader);
			for (size_t i = 0; looked != NULL && i < looked_count && !reader.failed; i++) {
				if (strcmp(looked[i].path, path) == 0) {
					looked[i].strength = strength;
					looked[i].in_range = true;
					order[count++] = i;
				}
			}
		}
	}
	wifi_take(order, count);
}

static void iwd_objects(const struct bus_message *reply, void *data) {
	bool had = wifi.there;
	wifi.there = reply != NULL && reply->type == BUS_RETURN;
	wifi.powered = false;
	wifi.device[0] = wifi.station[0] = wifi.state[0] = '\0';
	free(looked);
	looked = calloc(LENGTH(wifi.networks), sizeof(*looked));
	looked_count = 0;
	if (wifi.there) {
		struct bus_reader reader = reply->body;
		objects_read(&reader, iwd_property, iwd_wanted);
	}
	if (had != wifi.there) {
		say("wifi %s", wifi.there ? "there" : "not there");
	}
	if (wifi.station[0] != '\0') {
		dbus_call(IWD, wifi.station, IWD ".Station", "GetOrderedNetworks", NULL);
		dbus_send(iwd_ordered, NULL);
	} else {
		size_t none[1];
		wifi_take(none, 0);
	}
}

/* Asks iwd how everything is: one look at a time, and one more if anything
 * changed meanwhile. */
static void iwd_refresh(void) {
	if (dbus_fd() < 0) {
		return;
	}
	if (wifi.asking) {
		wifi.again = true;
		return;
	}
	wifi.asking = true;
	dbus_call(IWD, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", NULL);
	dbus_send(iwd_objects, NULL);
}

static const struct network *wifi_connected(void) {
	for (size_t i = 0; i < wifi.network_count; i++) {
		if (wifi.networks[i].connected) {
			return &wifi.networks[i];
		}
	}
	return NULL;
}

/* Sets a boolean property (Powered, Trusted) through org.freedesktop.DBus.Properties. */
static void property_set(const char *destination, const char *path, const char *interface,
		const char *name, bool value, dbus_reply reply) {
	struct bus_writer *writer = dbus_call(destination, path, "org.freedesktop.DBus.Properties",
		"Set", "ssv");
	bus_write_string(writer, interface);
	bus_write_string(writer, name);
	bus_write_signature(writer, "b");
	bus_write_u32(writer, value);
	dbus_send(reply, NULL);
}

static void wifi_power(bool on) {
	if (wifi.device[0] != '\0') {
		property_set(IWD, wifi.device, IWD ".Device", "Powered", on, NULL);
	}
}

static void wifi_scan(void) {
	if (wifi.station[0] != '\0') {
		dbus_call(IWD, wifi.station, IWD ".Station", "Scan", NULL);
		dbus_send(NULL, NULL);
	}
}

/* So that iwd asks us for a network's password. */
static void wifi_agent(void) {
	if (!wifi.there || wifi.agent) {
		return;
	}
	wifi.agent = true;
	struct bus_writer *writer = dbus_call(IWD, "/net/connman/iwd", IWD ".AgentManager",
		"RegisterAgent", "o");
	bus_write_string(writer, AGENT_PATH);
	dbus_send(NULL, NULL);
}

/* The answer to Network.Connect: done, or why not. The data is the network's
 * name, this call's own: another may have been picked since. */
static void wifi_connected_reply(const struct bus_message *reply, void *data) {
	char *name = data;
	if (reply != NULL) {
		if (reply->type == BUS_ERROR) {
			/* Its text says why, if it has one. */
			struct bus_reader body = reply->body;
			say("connect failed: %s", reply->signature[0] == 's' ? bus_read_string(&body) : "");
			tell("Could not connect to %s.", name);
		} else {
			tell("Connected to %s.", name);
		}
		iwd_refresh();
	}
	free(name);
}

static void wifi_pick(const struct network *network) {
	if (network->connected) {
		dbus_call(IWD, wifi.station, IWD ".Station", "Disconnect", NULL);
		dbus_send(NULL, NULL);
		tell("Disconnected from %s.", network->name);
		return;
	}
	wifi_agent();
	copy(wifi.connecting, sizeof(wifi.connecting), network->name);
	dbus_call(IWD, network->path, IWD ".Network", "Connect", NULL);
	char *name = strdup(network->name);
	dbus_send(name != NULL ? wifi_connected_reply : NULL, name);
	tell("Connecting to %s…", network->name);
}

/* Answers iwd's RequestPassphrase with what was typed, or says no. */
static void secret_answer(bool give) {
	if (!secret.asked) {
		return;
	}
	/* The call, as much of it as an answer needs. */
	struct bus_message call = {.serial = secret.serial, .sender = secret.sender, .wants_reply = true};
	if (give) {
		bus_write_string(dbus_answer(&call, "s"), secret.typed);
		dbus_send(NULL, NULL);
	} else {
		dbus_answer_error(&call, IWD ".Agent.Error.Canceled", NULL);
	}
	explicit_bzero(secret.typed, sizeof(secret.typed));
	secret.asked = false;
	box_redraw(); /* what the last line said before the question is said again */
}

/* --- Bluetooth: BlueZ -------------------------------------------------------- */

#define BLUEZ "org.bluez"
#define BLUEZ_AGENT_PATH "/tw/control/bluetooth"

struct device {
	char path[path_room]; /* first: see path_of() */
	char name[64];
	bool named;      /* it gave a name, not only its address */
	bool paired, connected;
	int rssi;
	bool near;       /* seen while looking */
};

static struct {
	bool driver;     /* an adapter is there (/sys/class/bluetooth) */
	bool there;      /* BlueZ answers */
	bool powered, discovering;
	char adapter[160];
	bool asking, again, agent, looking;
	bool switching;  /* tw-bluetooth is turning it on or off */
	struct device devices[64];
	size_t device_count;
	size_t order[64];
	size_t order_count;
} bt;

static bool have_bluetooth_command, have_monitors_command;

static bool bluetooth_driver(void) {
	char path[4096];
	snprintf(path, sizeof(path), "%s/class/bluetooth", sys_root());
	DIR *dir = opendir(path);
	bool found = false;
	struct dirent *entry;
	while (dir != NULL && (entry = readdir(dir)) != NULL) {
		found = found || strncmp(entry->d_name, "hci", 3) == 0;
	}
	if (dir != NULL) {
		closedir(dir);
	}
	return found;
}

static int reach(const struct device *device) {
	return device->near ? device->rssi : -200; /* not seen: farther than any */
}

/* The one to give up of a list that is full: a stranger, without a name if
 * there is one, else the farthest. NULL if all are the user's. */
static struct device *device_least(void) {
	struct device *least = NULL;
	for (size_t i = 0; i < bt.device_count; i++) {
		struct device *device = &bt.devices[i];
		if (device->connected || device->paired) {
			continue;
		}
		if (least == NULL || (!device->named && least->named) ||
				(device->named == least->named && reach(device) < reach(least))) {
			least = device;
		}
	}
	return least;
}

static struct device *device_at(const char *path) {
	for (size_t i = 0; i < bt.device_count; i++) {
		if (strcmp(bt.devices[i].path, path) == 0) {
			return &bt.devices[i];
		}
	}
	struct device *device = bt.device_count < LENGTH(bt.devices) ?
		&bt.devices[bt.device_count++] : device_least();
	if (device == NULL) {
		return NULL;
	}
	*device = (struct device){0};
	copy(device->path, sizeof(device->path), path);
	return device;
}

static void bluez_property(const char *name, const char *type, struct bus_reader *value,
		void *data) {
	struct object_look *look = data;
	if (strcmp(look->interface, BLUEZ ".Adapter1") == 0) {
		if (bt.adapter[0] == '\0') {
			copy(bt.adapter, sizeof(bt.adapter), look->path);
		}
		if (strcmp(name, "Powered") == 0) {
			bt.powered = read_bool(type, value);
		} else if (strcmp(name, "Discovering") == 0) {
			bt.discovering = read_bool(type, value);
		}
		return;
	}
	struct device *device = device_at(look->path);
	if (device == NULL) {
		return;
	}
	if (strcmp(name, "Name") == 0) {
		copy(device->name, sizeof(device->name), read_text(type, value));
		device->named = true;
	} else if (strcmp(name, "Alias") == 0 && !device->named) {
		copy(device->name, sizeof(device->name), read_text(type, value));
	} else if (strcmp(name, "Paired") == 0) {
		device->paired = read_bool(type, value);
	} else if (strcmp(name, "Connected") == 0) {
		device->connected = read_bool(type, value);
	} else if (strcmp(name, "RSSI") == 0 && strcmp(type, "n") == 0) {
		device->rssi = bus_read_i16(value);
		device->near = true;
	}
}

static bool bluez_wanted(struct object_look *look) {
	return strcmp(look->interface, BLUEZ ".Adapter1") == 0 ||
		strcmp(look->interface, BLUEZ ".Device1") == 0;
}

/* Connected first, then paired, then the nearest of the rest; a device that
 * gives no name and is not paired is left out. */
static int device_rank(const struct device *device) {
	return device->connected ? 0 : device->paired ? 1 : 2;
}

static int device_order(const void *a, const void *b) {
	const struct device *x = &bt.devices[*(const size_t *)a];
	const struct device *y = &bt.devices[*(const size_t *)b];
	if (device_rank(x) != device_rank(y)) {
		return device_rank(x) - device_rank(y);
	}
	if (x->rssi != y->rssi) {
		return y->rssi - x->rssi;
	}
	return strcasecmp(x->name, y->name);
}

static void bluez_refresh(void);
static void bluetooth_look(bool look);

static void bluez_objects(const struct bus_message *reply, void *data) {
	struct places places;
	places_note(&places, PAGE_BLUETOOTH, bt.devices, sizeof(bt.devices[0]), bt.order,
		bt.order_count);
	bt.there = reply != NULL && reply->type == BUS_RETURN;
	bt.powered = bt.discovering = false;
	bt.adapter[0] = '\0';
	bt.device_count = 0;
	if (bt.there) {
		struct bus_reader reader = reply->body;
		objects_read(&reader, bluez_property, bluez_wanted);
	}
	bt.order_count = 0;
	for (size_t i = 0; i < bt.device_count; i++) {
		if (bt.devices[i].named || bt.devices[i].paired) {
			bt.order[bt.order_count++] = i;
		}
	}
	qsort(bt.order, bt.order_count, sizeof(bt.order[0]), device_order);
	places_keep(&places, bt.devices, sizeof(bt.devices[0]), bt.order, bt.order_count);
	/* Looking stops with the radio, and our agent with BlueZ: with the list
	 * still open, both are asked for again when they can be. */
	bt.agent = bt.agent && bt.there;
	bt.looking = bt.looking && bt.there && bt.powered;
	if (page == PAGE_BLUETOOTH) {
		bluetooth_look(true);
	}
	bt.asking = false;
	if (bt.again) {
		bt.again = false;
		bluez_refresh();
	}
	box_redraw();
}

static void bluez_refresh(void) {
	bt.driver = bluetooth_driver();
	/* With the driver gone BlueZ is not asked: the call would start it. */
	if (!bt.driver || dbus_fd() < 0) {
		bt.there = bt.powered = bt.looking = bt.agent = false;
		bt.device_count = bt.order_count = 0;
		return;
	}
	if (bt.asking) {
		bt.again = true;
		return;
	}
	bt.asking = true;
	dbus_call(BLUEZ, "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", NULL);
	dbus_send(bluez_objects, NULL);
}

/* While the device list is open: our agent, so that pairing needs no PIN
 * typed, and looking for devices. BlueZ stops looking when we go. */
static void bluetooth_look(bool look) {
	if (!bt.there || !bt.powered || bt.adapter[0] == '\0' || look == bt.looking) {
		return;
	}
	if (look && !bt.agent) {
		bt.agent = true;
		struct bus_writer *writer = dbus_call(BLUEZ, "/org/bluez", BLUEZ ".AgentManager1",
			"RegisterAgent", "os");
		bus_write_string(writer, BLUEZ_AGENT_PATH);
		bus_write_string(writer, "NoInputNoOutput");
		dbus_send(NULL, NULL);
	}
	bt.looking = look;
	dbus_call(BLUEZ, bt.adapter, BLUEZ ".Adapter1", look ? "StartDiscovery" : "StopDiscovery",
		NULL);
	dbus_send(NULL, NULL);
}

static void bluetooth_switched(enum proc_end end, const char *output, void *data) {
	bt.switching = false;
	if (end != PROC_OK) {
		tell("Bluetooth could not be switched.");
	}
	bluez_refresh();
	box_redraw();
}

static void bluetooth_switch(bool on) {
	if (bt.switching) {
		return;
	}
	if (have_bluetooth_command) {
		const char *const argv[] = {bluetooth_command, on ? "on" : "off", NULL};
		if (command_switch(bluetooth_switched, argv)) {
			bt.switching = true;
			tell(on ? "Turning Bluetooth on…" : "Turning Bluetooth off…");
		}
	} else if (bt.adapter[0] != '\0') {
		property_set(BLUEZ, bt.adapter, BLUEZ ".Adapter1", "Powered", on, NULL);
	}
}

/* Connecting, pairing first if it is new. The data of those calls is a copy of
 * the device as it was picked, theirs to free: another may be picked while
 * one is under way. */
static void bluetooth_connected(const struct bus_message *reply, void *data) {
	struct device *device = data;
	if (reply != NULL) {
		if (reply->type == BUS_ERROR) {
			tell("Could not connect to %s.", device->name);
		} else {
			tell("Connected to %s.", device->name);
		}
	}
	free(device);
	bluez_refresh();
}

static void bluetooth_paired(const struct bus_message *reply, void *data) {
	struct device *device = data;
	if (reply == NULL || reply->type == BUS_ERROR) {
		if (reply != NULL) {
			tell("Could not pair with %s.", device->name);
		}
		free(device);
		return;
	}
	/* Trusted, so that it may connect again by itself. */
	property_set(BLUEZ, device->path, BLUEZ ".Device1", "Trusted", true, NULL);
	dbus_call(BLUEZ, device->path, BLUEZ ".Device1", "Connect", NULL);
	dbus_send(bluetooth_connected, device);
}

/* Sends the call just made about `device`, for `reply` to hear the answer. */
static void bluetooth_send(dbus_reply reply, const struct device *device) {
	struct device *picked = malloc(sizeof(*picked));
	if (picked != NULL) {
		*picked = *device;
	}
	dbus_send(picked != NULL ? reply : NULL, picked);
}

static void bluetooth_pick(const struct device *device) {
	if (device->connected) {
		dbus_call(BLUEZ, device->path, BLUEZ ".Device1", "Disconnect", NULL);
		dbus_send(NULL, NULL);
		tell("Disconnected from %s.", device->name);
	} else if (device->paired) {
		dbus_call(BLUEZ, device->path, BLUEZ ".Device1", "Connect", NULL);
		bluetooth_send(bluetooth_connected, device);
		tell("Connecting to %s…", device->name);
	} else {
		dbus_call(BLUEZ, device->path, BLUEZ ".Device1", "Pair", NULL);
		bluetooth_send(bluetooth_paired, device);
		tell("Pairing with %s…", device->name);
	}
}

/* --- The bus ----------------------------------------------------------------- */

/* Calls to our agents, and the signals of iwd and BlueZ. */
static void incoming(const struct bus_message *message) {
	if (message->type == BUS_SIGNAL) {
		if (strcmp(message->interface, "org.freedesktop.DBus.Properties") == 0 ||
				strcmp(message->interface, "org.freedesktop.DBus.ObjectManager") == 0) {
			if (strncmp(message->path, "/net/connman/iwd", 16) == 0 ||
					strcmp(message->path, "/") == 0) {
				iwd_refresh();
			}
			if (strncmp(message->path, "/org/bluez", 10) == 0 || strcmp(message->path, "/") == 0) {
				bluez_refresh();
			}
		}
		return;
	}
	if (message->type != BUS_CALL) {
		return;
	}
	if (strcmp(message->path, AGENT_PATH) == 0 && strcmp(message->member, "RequestPassphrase") == 0) {
		/* iwd wants the password of the network being connected to. */
		if (secret.asked) {
			secret_answer(false);
		}
		secret.asked = true;
		secret.serial = message->serial;
		copy(secret.sender, sizeof(secret.sender), message->sender);
		copy(secret.network, sizeof(secret.network), wifi.connecting);
		secret.typed[0] = '\0';
		say("password asked");
		box_redraw();
		return;
	}
	if (strcmp(message->path, AGENT_PATH) == 0 && strcmp(message->member, "Cancel") == 0) {
		secret.asked = false;
		explicit_bzero(secret.typed, sizeof(secret.typed));
		status[0] = '\0';
		box_redraw();
	}
	if (strcmp(message->path, BLUEZ_AGENT_PATH) == 0 &&
			(strcmp(message->member, "RequestPinCode") == 0 ||
			strcmp(message->member, "RequestPasskey") == 0)) {
		dbus_answer_error(message, BLUEZ ".Error.Rejected", NULL);
		return;
	}
	/* Release, Cancel, and BlueZ's questions that need no typing: yes. */
	if (strcmp(message->path, AGENT_PATH) == 0 || strcmp(message->path, BLUEZ_AGENT_PATH) == 0) {
		dbus_answer(message, NULL);
		dbus_send(NULL, NULL);
		return;
	}
	dbus_answer_error(message, "org.freedesktop.DBus.Error.UnknownMethod", NULL);
}

static void bus_ready(void) {
	dbus_read();
}

static void bus_lost(int fd) {
	say("the system bus has gone");
	box_watch(fd, NULL);
	wifi.there = bt.there = false;
	box_redraw();
}

/* --- Windows and workspaces -------------------------------------------------- */

/* What tw says about them (tw_windows_v1), asked for as the box opens and
 * whenever its page is opened, and kept only for as long as the box runs.
 * More than these are not listed. */
enum { MAX_MONITORS = 4, MAX_WINDOWS = 64, MAX_ROWS = MAX_MONITORS * 10 + MAX_WINDOWS };

static struct tw_windows_v1 *windows_proxy;
static struct {
	char name[32];
	unsigned shown;
} monitors[MAX_MONITORS];
static struct window_info {
	uint32_t id;
	char monitor[32];
	unsigned workspace;
	uint32_t flags;
	char app_id[64], title[96];
} windows[MAX_WINDOWS];
static size_t monitor_count, window_count;
static bool windows_filling; /* events of a snapshot are arriving */

/* The list as rows: a workspace (of a monitor with windows on it, or that
 * it shows) and the windows on it. */
static struct window_row {
	bool workspace;
	size_t monitor;   /* of a workspace row */
	unsigned number;  /* of a workspace row */
	size_t window;    /* of a window row */
} window_rows[MAX_ROWS];
static size_t window_row_count;

static void windows_rows(void) {
	window_row_count = 0;
	for (size_t m = 0; m < monitor_count; m++) {
		for (unsigned number = 1; number <= 10; number++) {
			size_t heading = window_row_count;
			window_rows[window_row_count++] = (struct window_row){
				.workspace = true, .monitor = m, .number = number};
			for (size_t w = 0; w < window_count; w++) {
				if (windows[w].workspace == number &&
						strcmp(windows[w].monitor, monitors[m].name) == 0) {
					window_rows[window_row_count++] = (struct window_row){.window = w};
				}
			}
			/* A workspace nobody is on, and that is not shown, is left out. */
			if (window_row_count == heading + 1 && monitors[m].shown != number) {
				window_row_count--;
			}
		}
	}
}

/* The cursor of the windows' page is put where the focus is until it has been
 * moved, or a key or click has acted on it. */
static bool placing;

static void windows_cursor(void) {
	cursor = 0;
	for (size_t row = 0; row < window_row_count; row++) {
		const struct window_row *entry = &window_rows[row];
		if (!entry->workspace && (windows[entry->window].flags & TW_WINDOWS_V1_FLAGS_FOCUSED)) {
			cursor = row;
		}
	}
}

static void windows_begin(void) {
	if (!windows_filling) {
		windows_filling = true;
		monitor_count = window_count = 0;
	}
}

static void windows_monitor(void *data, struct tw_windows_v1 *proxy, const char *name,
		uint32_t shown) {
	windows_begin();
	if (monitor_count < MAX_MONITORS) {
		copy(monitors[monitor_count].name, sizeof(monitors[0].name), name);
		monitors[monitor_count++].shown = shown;
	}
}

static void windows_window(void *data, struct tw_windows_v1 *proxy, uint32_t id,
		const char *monitor, uint32_t workspace, uint32_t flags, const char *app_id,
		const char *title) {
	windows_begin();
	if (window_count < MAX_WINDOWS) {
		windows[window_count].id = id;
		copy(windows[window_count].monitor, sizeof(windows[0].monitor), monitor);
		windows[window_count].workspace = workspace;
		windows[window_count].flags = flags;
		copy(windows[window_count].app_id, sizeof(windows[0].app_id), app_id);
		copy(windows[window_count].title, sizeof(windows[0].title), title);
		window_count++;
	}
}

static void windows_done(void *data, struct tw_windows_v1 *proxy) {
	windows_begin(); /* an empty snapshot */
	windows_filling = false;
	windows_rows();
	say("windows: %zu on %zu monitors", window_count, monitor_count);
	/* The list asked for as the page was opened. */
	if (placing && page == PAGE_WINDOWS) {
		windows_cursor();
	}
	placing = false;
	box_redraw();
}

/* A volume or brightness key: tw handled it, and its command has ended. */
static void windows_levels_changed(void *data, struct tw_windows_v1 *proxy) {
	say("levels changed");
	sound_read();
	light_read();
}

static const struct tw_windows_v1_listener windows_listener = {
	.monitor = windows_monitor,
	.window = windows_window,
	.done = windows_done,
	.levels_changed = windows_levels_changed,
};

static void windows_ask(void) {
	if (windows_proxy != NULL) {
		tw_windows_v1_list(windows_proxy);
	}
}

static void global(struct wl_registry *registry, uint32_t name, const char *interface,
		uint32_t version) {
	if (strcmp(interface, tw_windows_v1_interface.name) == 0) {
		windows_proxy = wl_registry_bind(registry, name, &tw_windows_v1_interface,
			version < 2 ? version : 2);
		tw_windows_v1_add_listener(windows_proxy, &windows_listener, NULL);
	}
}

/* What a program calls itself, short: "firefox" for "org.mozilla.firefox". */
static const char *app_name(const char *app_id) {
	const char *dot = strrchr(app_id, '.');
	return dot != NULL && dot[1] != '\0' ? dot + 1 : app_id;
}

/* --- The pages --------------------------------------------------------------- */


enum item {
	ITEM_WINDOWS, ITEM_WIFI, ITEM_BLUETOOTH, ITEM_VOLUME, ITEM_OUTPUT, ITEM_MIC, ITEM_BRIGHTNESS,
	ITEM_BATTERY, ITEM_PROFILE, ITEM_MODEL, ITEM_MONITORS, ITEM_SESSION, ITEMS
};
static const char *const item_names[ITEMS] = {
	"Windows", "Wi-Fi", "Bluetooth", "Volume", "Output", "Microphone", "Brightness",
	"Battery", "Power mode", "Model", "Monitors", "Session",
};

enum session { SESSION_LOCK, SESSION_LOG_OUT, SESSION_RESTART, SESSION_POWER_OFF };
static const char *const session_names[] = {"Lock", "Log out", "Restart", "Power off"};
static enum session session = SESSION_LOCK;
static bool confirming; /* Return was pressed once on a session action */

static bool item_shown(enum item item) {
	switch (item) {
	case ITEM_WINDOWS:
		return windows_proxy != NULL;
	case ITEM_BLUETOOTH:
		return bt.driver || have_bluetooth_command;
	case ITEM_VOLUME:
		return sound.speakers != ANSWER_NONE;
	case ITEM_OUTPUT:
		return sound.output_count > 1;
	case ITEM_MIC:
		return sound.mic != ANSWER_NONE;
	case ITEM_BRIGHTNESS:
		return screen.state != ANSWER_NONE;
	case ITEM_BATTERY:
		return battery[0] != '\0';
	case ITEM_PROFILE:
		return profile[0] != '\0';
	case ITEM_MODEL:
		return model[0] != '\0';
	case ITEM_MONITORS:
		return have_monitors_command;
	default:
		return true;
	}
}

/* The main page's items in order, the hidden ones left out. */
static size_t items_shown(enum item *items) {
	size_t count = 0;
	for (enum item item = 0; item < ITEMS; item++) {
		if (item_shown(item)) {
			items[count++] = item;
		}
	}
	return count;
}

static size_t page_length(void) {
	enum item items[ITEMS];
	switch (page) {
	case PAGE_WIFI:
		return 1 + (wifi.powered ? wifi.order_count : 0);
	case PAGE_BLUETOOTH:
		return 1 + (bt.powered ? bt.order_count : 0);
	case PAGE_WINDOWS:
		return window_row_count;
	default:
		return items_shown(items);
	}
}

static const char *bars(int strength) {
	/* In hundredths of a dBm: -50 dBm is a strong signal, -80 a weak one. */
	return strength > -6000 ? "▂▄▆█" : strength > -6700 ? "▂▄▆" : strength > -7500 ? "▂▄" : "▂";
}

/* What a row says: its label, its value, whether Left and Right change it,
 * and a note in the hint colour after the value. */
struct line {
	char label[64], value[160], note[64];
	bool changes;
};

static void item_line(enum item item, struct line *line) {
	copy(line->label, sizeof(line->label), item_names[item]);
	const struct network *network;
	switch (item) {
	case ITEM_WINDOWS:
		snprintf(line->value, sizeof(line->value), window_count == 0 ? "none" :
			window_count == 1 ? "1 open" : "%zu open", window_count);
		break;
	case ITEM_WIFI:
		line->changes = wifi.there && wifi.device[0] != '\0';
		network = wifi_connected();
		copy(line->value, sizeof(line->value), !wifi.there ? "not available" :
			!wifi.powered ? "off" : network != NULL ? network->name :
			strcmp(wifi.state, "connecting") == 0 ? "connecting…" : "not connected");
		break;
	case ITEM_BLUETOOTH: {
		line->changes = true;
		size_t connected = 0;
		const char *one = NULL;
		for (size_t i = 0; i < bt.device_count; i++) {
			if (bt.devices[i].connected) {
				connected++;
				one = bt.devices[i].name;
			}
		}
		if (bt.switching) {
			copy(line->value, sizeof(line->value), "switching…");
		} else if (!bt.driver || !bt.powered) {
			copy(line->value, sizeof(line->value), "off");
		} else if (connected == 1) {
			snprintf(line->value, sizeof(line->value), "on, %s", one);
		} else if (connected > 1) {
			snprintf(line->value, sizeof(line->value), "on, %zu connected", connected);
		} else {
			copy(line->value, sizeof(line->value), "on");
		}
		break;
	}
	case ITEM_VOLUME:
		line->changes = true;
		if (sound.speakers != ANSWER_READ) {
			copy(line->value, sizeof(line->value),
				sound.speakers == ANSWER_PENDING ? "reading…" : "cannot read wpctl");
			break;
		}
		snprintf(line->value, sizeof(line->value), "%d%%%s", sound.volume,
			sound.muted ? ", muted" : "");
		break;
	case ITEM_OUTPUT:
		line->changes = true;
		for (size_t i = 0; i < sound.output_count; i++) {
			if (sound.outputs[i].chosen) {
				copy(line->value, sizeof(line->value), sound.outputs[i].name);
			}
		}
		break;
	case ITEM_MIC:
		line->changes = true;
		copy(line->value, sizeof(line->value), sound.mic == ANSWER_PENDING ? "reading…" :
			sound.mic == ANSWER_UNREAD ? "cannot read wpctl" : sound.mic_muted ? "muted" : "on");
		break;
	case ITEM_BRIGHTNESS:
		line->changes = true;
		if (screen.state != ANSWER_READ) {
			copy(line->value, sizeof(line->value), "cannot read the backlight");
			break;
		}
		snprintf(line->value, sizeof(line->value), "%d%%", screen.percent);
		break;
	case ITEM_BATTERY:
		copy(line->value, sizeof(line->value), battery);
		break;
	case ITEM_PROFILE:
		line->changes = true;
		copy(line->value, sizeof(line->value), profile);
		break;
	case ITEM_MODEL:
		line->changes = true;
		copy(line->value, sizeof(line->value), strcmp(model, "auto") == 0 ? "automatic" : model);
		if (strcmp(model, "auto") == 0) {
			copy(line->note, sizeof(line->note), strcmp(card, "taken") == 0 ? "off for a game" :
				strcmp(card, "shared") == 0 ? "only when asked" : "");
		}
		break;
	case ITEM_MONITORS:
		copy(line->value, sizeof(line->value), "open");
		break;
	case ITEM_SESSION:
		line->changes = true;
		copy(line->value, sizeof(line->value), session_names[session]);
		break;
	default:
		break;
	}
}

/* Row `row` of the page now shown. */
static void page_line(size_t row, struct line *line) {
	*line = (struct line){0};
	if (page == PAGE_MAIN) {
		enum item items[ITEMS];
		size_t count = items_shown(items);
		if (row < count) {
			item_line(items[row], line);
		}
		return;
	}
	if (page == PAGE_WINDOWS) {
		if (row >= window_row_count) {
			return;
		}
		const struct window_row *entry = &window_rows[row];
		if (entry->workspace) {
			if (entry->number == 10) {
				copy(line->label, sizeof(line->label), "Scratchpad");
			} else {
				snprintf(line->label, sizeof(line->label), "Workspace %u", entry->number);
			}
			if (monitor_count > 1) {
				copy(line->value, sizeof(line->value), monitors[entry->monitor].name);
			}
			if (monitors[entry->monitor].shown == entry->number) {
				copy(line->note, sizeof(line->note), "shown");
			}
		} else {
			const struct window_info *window = &windows[entry->window];
			copy(line->label, sizeof(line->label), app_name(window->app_id));
			copy(line->value, sizeof(line->value), window->title);
			copy(line->note, sizeof(line->note),
				window->flags & TW_WINDOWS_V1_FLAGS_FOCUSED ? "focused" :
				window->flags & TW_WINDOWS_V1_FLAGS_FLOATING ? "dialog" : "");
		}
		return;
	}
	if (page == PAGE_WIFI) {
		if (row == 0) {
			copy(line->label, sizeof(line->label), "Wi-Fi");
			copy(line->value, sizeof(line->value), wifi.powered ? "on" : "off");
			line->changes = true;
			return;
		}
		const struct network *network = &wifi.networks[wifi.order[row - 1]];
		copy(line->label, sizeof(line->label), bars(network->strength));
		copy(line->value, sizeof(line->value), network->name);
		copy(line->note, sizeof(line->note), network->connected ? "connected" :
			network->known ? "saved" : strcmp(network->type, "open") == 0 ? "open" : "secured");
		return;
	}
	if (row == 0) {
		copy(line->label, sizeof(line->label), "Bluetooth");
		copy(line->value, sizeof(line->value), bt.switching ? "switching…" :
			bt.powered ? "on" : "off");
		line->changes = true;
		return;
	}
	const struct device *device = &bt.devices[bt.order[row - 1]];
	copy(line->value, sizeof(line->value), device->name);
	copy(line->note, sizeof(line->note), device->connected ? "connected" :
		device->paired ? "paired" : "");
}

/* --- Drawing ----------------------------------------------------------------- */

enum { box_height = 2 * border + 2 * padding + row_height * (rows + 2) };

static int text_line(struct picture *picture, int x, int right, int baseline,
		const char *text, uint32_t colour) {
	if (x >= right) {
		return x;
	}
	int width = (right - x) * 64;
	size_t length = text_fit(text, width, false);
	bool cut = text[length] != '\0';
	if (cut) {
		length = text_fit(text, width - text_advance(0x2026), false);
	}
	return text_draw(picture, x, baseline, text, length, cut, colour);
}

/* What each row said when last drawn, so that -d says only what changed. */
static char said[rows][320];

static void draw(struct picture *picture) {
	font_size_set(box_px(font_size));
	int edge = box_px(border), inside = edge + box_px(padding), line_height = box_px(row_height);
	int right = picture->width - inside;
	picture_fill(picture, 0, 0, picture->width, picture->height, colour_border);
	picture_fill(picture, edge, edge, picture->width - 2 * edge, picture->height - 2 * edge,
		colour_background);
	int lift = (line_height - font_line_height()) / 2 + font_ascent();

	/* The top line: the time, or what the page is about. */
	char title[96];
	if (page == PAGE_MAIN) {
		time_t now = time(NULL);
		strftime(title, sizeof(title), clock_format, localtime(&now));
	} else {
		copy(title, sizeof(title), page == PAGE_WIFI ? "Wi-Fi networks" :
			page == PAGE_WINDOWS ? "Windows and workspaces" : "Bluetooth devices");
	}
	text_line(picture, inside, right, inside + lift, title, colour_selected_text);

	size_t length = page_length();
	if (cursor >= length) {
		cursor = length > 0 ? length - 1 : 0;
	}
	if (cursor < first) {
		first = cursor;
	} else if (cursor >= first + rows) {
		first = cursor - rows + 1;
	}
	int top = inside + line_height;
	for (size_t row = first, shown = 0; row < length && shown < rows; row++, shown++) {
		struct line line;
		page_line(row, &line);
		bool here = row == cursor;
		if (here) {
			picture_fill(picture, edge, top, picture->width - 2 * edge, line_height, colour_selected);
		}
		text_line(picture, inside, inside + box_px(label_width), top + lift, line.label,
			colour_label);
		char value[200];
		snprintf(value, sizeof(value), here && line.changes ? "‹ %s ›" : "%s", line.value);
		int end = text_line(picture, inside + box_px(label_width), right, top + lift, value,
			here ? colour_selected_text : colour_text);
		if (line.note[0] != '\0') {
			text_line(picture, end + box_px(10), right, top + lift, line.note, colour_hint);
		}
		top += line_height;
		if (verbose) {
			char text[320];
			snprintf(text, sizeof(text), "%s: %s%s%s", line.label, line.value,
				line.note[0] != '\0' ? " " : "", line.note);
			if (strcmp(said[shown], text) != 0) {
				copy(said[shown], sizeof(said[shown]), text);
				say("row %s", text);
			}
		}
	}

	/* The last line: a question, how something went, or what the keys do. */
	char hint[256];
	if (secret.asked) {
		char dots[128] = "";
		size_t count = 0;
		for (const char *c = secret.typed; *c != '\0' && count < 40; c++) {
			if ((*c & 0xc0) != 0x80) {
				strcat(dots, "•");
				count++;
			}
		}
		snprintf(hint, sizeof(hint), "Password for %s: %s", secret.network, dots);
	} else if (status[0] != '\0') {
		copy(hint, sizeof(hint), status);
	} else {
		copy(hint, sizeof(hint), page == PAGE_MAIN ?
			"Left and Right change, Return opens, Escape leaves" :
			page == PAGE_WINDOWS ? "Return goes there, Escape goes back" :
			"Return connects or disconnects, Escape goes back");
	}
	text_line(picture, inside, right, picture->height - inside - line_height + lift, hint,
		secret.asked ? colour_selected_text : colour_hint);
	static char hint_said[sizeof(hint)];
	if (verbose && strcmp(hint_said, hint) != 0) {
		copy(hint_said, sizeof(hint_said), hint);
		say("hint %s", hint);
	}
}

/* The clock moves on at the start of each minute. */
static void clock_timer(void) {
	time_t now = time(NULL);
	box_timer((int)(60 - now % 60) * 1000 + 50);
}

static void tick(void) {
	battery_read();
	clock_timer();
	box_redraw();
}

/* --- Doing ------------------------------------------------------------------- */

static void session_do(void) {
	box_quit();
	switch (session) {
	case SESSION_LOCK:
		command_leave(lock_command);
		break;
	case SESSION_RESTART:
		command_leave(restart_command);
		break;
	case SESSION_POWER_OFF:
		command_leave(power_off_command);
		break;
	case SESSION_LOG_OUT: {
		/* tw ends the session when told to stop, as Mod+Shift+E does. */
		pid_t compositor = box_compositor_pid();
		say("log out: stopping %d", (int)compositor);
		if (compositor > 0) {
			kill(compositor, SIGTERM);
		}
		break;
	}
	}
}

static void item_change(enum item item, int by) {
	switch (item) {
	case ITEM_WIFI:
		wifi_power(by > 0);
		break;
	case ITEM_BLUETOOTH:
		bluetooth_switch(by > 0);
		break;
	case ITEM_VOLUME:
		volume_change(by);
		break;
	case ITEM_OUTPUT:
		output_change(by);
		break;
	case ITEM_MIC:
		mute_toggle(true);
		break;
	case ITEM_BRIGHTNESS:
		light_change(by);
		break;
	case ITEM_PROFILE:
		profile_change(by);
		break;
	case ITEM_MODEL:
		model_change(by);
		break;
	case ITEM_SESSION:
		session = (enum session)(((int)session + (int)LENGTH(session_names) + (by > 0 ? 1 : -1)) %
			(int)LENGTH(session_names));
		break;
	default:
		break;
	}
}

static void page_open(enum page to) {
	if (page == PAGE_BLUETOOTH && to != PAGE_BLUETOOTH) {
		bluetooth_look(false);
	}
	page = to;
	cursor = first = 0;
	status[0] = '\0';
	if (to == PAGE_WIFI) {
		wifi_agent();
		wifi_scan();
		iwd_refresh();
	} else if (to == PAGE_BLUETOOTH) {
		bluez_refresh();
		bluetooth_look(true);
	} else if (to == PAGE_WINDOWS) {
		windows_ask();
		/* Placed by the list at hand, and again by the one asked for. */
		windows_cursor();
		placing = true;
	}
}

static void item_open(enum item item) {
	switch (item) {
	case ITEM_WINDOWS:
		page_open(PAGE_WINDOWS);
		break;
	case ITEM_WIFI:
		if (wifi.there) {
			page_open(PAGE_WIFI);
		}
		break;
	case ITEM_BLUETOOTH:
		if (!bt.driver || !bt.powered) {
			bluetooth_switch(true);
		} else {
			page_open(PAGE_BLUETOOTH);
		}
		break;
	case ITEM_VOLUME:
		mute_toggle(false);
		break;
	case ITEM_MIC:
		item_change(item, 1);
		break;
	case ITEM_MONITORS:
		command_leave(monitors_command);
		box_quit();
		break;
	case ITEM_SESSION:
		if (session == SESSION_LOCK || confirming) {
			session_do();
		} else {
			confirming = true;
			tell("Return again to %s, Escape not to.", session == SESSION_LOG_OUT ? "log out" :
				session == SESSION_RESTART ? "restart" : "power off");
		}
		break;
	default:
		break;
	}
}

static void row_change(int by) {
	if (page == PAGE_MAIN) {
		enum item items[ITEMS];
		if (cursor < items_shown(items)) {
			item_change(items[cursor], by);
		}
	} else if (page == PAGE_WINDOWS) {
		return;
	} else if (cursor == 0) {
		if (page == PAGE_WIFI) {
			wifi_power(by > 0);
		} else {
			bluetooth_switch(by > 0);
		}
	}
}

static void row_open(void) {
	if (page == PAGE_MAIN) {
		enum item items[ITEMS];
		if (cursor < items_shown(items)) {
			item_open(items[cursor]);
		}
	} else if (page == PAGE_WINDOWS) {
		if (cursor < window_row_count) {
			const struct window_row *entry = &window_rows[cursor];
			if (entry->workspace) {
				tw_windows_v1_show(windows_proxy, monitors[entry->monitor].name, entry->number);
			} else {
				tw_windows_v1_focus(windows_proxy, windows[entry->window].id);
			}
			/* Sent before the box goes, which has the keyboard that the
			 * request is honoured for. */
			box_roundtrip();
			box_quit();
		}
	} else if (page == PAGE_WIFI && cursor > 0 && cursor - 1 < wifi.order_count) {
		wifi_pick(&wifi.networks[wifi.order[cursor - 1]]);
	} else if (page == PAGE_BLUETOOTH && cursor > 0 && cursor - 1 < bt.order_count) {
		bluetooth_pick(&bt.devices[bt.order[cursor - 1]]);
	} else if (cursor == 0) {
		row_change(page == PAGE_WIFI ? (wifi.powered ? -1 : 1) : (bt.powered ? -1 : 1));
	}
}

/* Typing a password: printable keys add to it, BackSpace takes back. */
static void secret_key(xkb_keysym_t sym, const char *text) {
	if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
		tell("Connecting to %s…", secret.network);
		secret_answer(true);
	} else if (sym == XKB_KEY_Escape) {
		secret_answer(false);
		tell("Not connected to %s.", secret.network);
	} else if (sym == XKB_KEY_BackSpace) {
		size_t length = strlen(secret.typed);
		while (length > 0 && (secret.typed[length - 1] & 0xc0) == 0x80) {
			length--;
		}
		secret.typed[length > 0 ? length - 1 : 0] = '\0';
	} else if (text[0] != '\0' && strlen(secret.typed) + strlen(text) < sizeof(secret.typed)) {
		strcat(secret.typed, text);
	}
	box_redraw();
}

static void key(xkb_keysym_t sym, const char *text, bool ctrl, bool alt) {
	/* Return held down is one Return: it must not answer its own question, nor
	 * iwd's for a password, into which a space held is still typed. */
	if (box_repeated() && (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter ||
			(sym == XKB_KEY_space && !secret.asked))) {
		return;
	}
	if (secret.asked) {
		secret_key(sym, text);
		return;
	}
	bool was_confirming = confirming;
	confirming = false;
	placing = false;
	status[0] = '\0';
	box_redraw();
	switch (sym) {
	case XKB_KEY_Escape:
		if (was_confirming) {
			break;
		}
		if (page != PAGE_MAIN) {
			page_open(PAGE_MAIN);
		} else {
			box_quit();
		}
		break;
	case XKB_KEY_Up:
		cursor = cursor > 0 ? cursor - 1 : 0;
		break;
	case XKB_KEY_Down:
		cursor = cursor + 1 < page_length() ? cursor + 1 : cursor;
		break;
	case XKB_KEY_Left:
		row_change(-1);
		break;
	case XKB_KEY_Right:
		row_change(+1);
		break;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
	case XKB_KEY_space:
		confirming = was_confirming;
		row_open();
		break;
	}
}

static void click(int x, int y) {
	int top = border + padding + row_height;
	if (secret.asked || y < top || y >= top + rows * row_height) {
		return;
	}
	size_t row = first + (size_t)((y - top) / row_height);
	if (row < page_length()) {
		confirming = confirming && row == cursor; /* a second click on it answers */
		cursor = row;
		placing = false;
		status[0] = '\0';
		row_open();
		box_redraw();
	}
}

/* On or off, and nothing between: not for a wheel, which goes past. */
static bool switch_item(enum item item) {
	return item == ITEM_WIFI || item == ITEM_BLUETOOTH || item == ITEM_MIC;
}

/* Over a list the wheel goes down it. On the first page it changes what is
 * under the pointer, as Left and Right do, but switches nothing. */
static void scroll(int x, int y, int steps) {
	int top = border + padding + row_height;
	if (secret.asked || y < top || y >= top + rows * row_height) {
		return;
	}
	if (page != PAGE_MAIN) {
		long to = (long)cursor + steps, last = (long)page_length() - 1;
		cursor = to < 0 || last < 0 ? 0 : (size_t)(to > last ? last : to);
		placing = false;
		status[0] = '\0';
		box_redraw();
		return;
	}
	enum item items[ITEMS];
	size_t row = first + (size_t)((y - top) / row_height);
	if (row < items_shown(items)) {
		if (confirming) {
			confirming = false; /* the question was about what the wheel leaves */
			status[0] = '\0';
		}
		cursor = row;
		if (!switch_item(items[row])) {
			row_change(-steps); /* the wheel up raises */
		}
		box_redraw();
	}
}

/* --- Main -------------------------------------------------------------------- */

int main(int argc, char *argv[]) {
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-d") == 0) {
			verbose = true;
		} else {
			fprintf(stderr, "usage: %s [-d]\n"
				"Wi-Fi, Bluetooth, sound, light, battery, power mode and the session,\n"
				"in one box.\n"
				"  -d  say what it does, on stderr\n", argv[0]);
			return 2;
		}
	}
	if (!only_one("tw-control")) {
		return 0;
	}
	have_bluetooth_command = installed(bluetooth_command);
	have_monitors_command = installed(monitors_command);
	proc_at_once(8); /* none of them is heavy, and one that hangs holds its place */
	sound.speakers = sound.mic = installed("wpctl") ? ANSWER_PENDING : ANSWER_NONE;
	copy(profile, sizeof(profile), installed(profile_command) ? "…" : "");
	copy(model, sizeof(model),
		installed(model_command) && access(service_path(), F_OK) == 0 ? "…" : "");
	sound_read();
	light_read();
	battery_read();
	profile_read();
	model_read();
	bt.driver = bluetooth_driver();
	/* Answered as good as always in far less: the box then opens with all of
	 * it there, and with what is slow its row says so until it comes. */
	proc_wait(300);

	static const struct box_app app = {
		.name = "control",
		.width = box_width,
		.height = box_height,
		.font = font,
		.draw = draw,
		.key = key,
		.click = click,
		.scroll = scroll,
		.global = global,
		.timer = tick,
	};
	if (box_connect(&app)) {
		box_watch(proc_fd(), proc_ready);
		windows_ask();
		if (dbus_open(DBUS_SYSTEM, incoming, bus_lost)) {
			box_watch(dbus_fd(), bus_ready);
			dbus_match("type='signal',sender='" IWD "'");
			dbus_match("type='signal',sender='" BLUEZ "'");
			iwd_refresh();
			bluez_refresh();
		} else {
			say("no system bus");
		}
		clock_timer();
		box_open();
		box_run();
	}
	/* A password half typed is said no to; the agents go with the connection. */
	secret_answer(false);
	bluetooth_look(false);
	box_disconnect();
	/* What was last asked for is given a moment to be made: the box has gone
	 * already. */
	if (queued.busy) {
		proc_wait(1000);
	}
	proc_close();
	dbus_close();
	return 0;
}

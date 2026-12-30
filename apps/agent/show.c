/*
 * What the owner shows, and what they wait for. While they show how something is
 * done, what they do comes from tw, and in Firefox from the add-on, as steps for the
 * app (docs/agent.md); tw says when that is over, and nothing is told before or
 * after. And what is waited for in a window or a tab: tw says when a window has come
 * to rest or is closed, and for all else it is looked at now and then, not more often
 * than every few seconds. The model has no part in either: nothing that is read here
 * is told, only that it is so.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon.h>

#include "agent.h"
#include "config.h"
#include "tw-agent-v1-client-protocol.h"

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

static bool fail(char *why, const char *format, ...) __attribute__((format(printf, 2, 3)));

static bool fail(char *why, const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(why, why_most, format, args);
	va_end(args);
	return false;
}

static double get(const struct json *json, const char *key, double fallback) {
	return json_number(json_get(json, key), fallback);
}

/* --- What the owner does ------------------------------------------------------------------- */

/* What was told and is not passed on yet: which app a window is of has to be asked. */
struct did {
	struct did *next;
	struct json page; /* a step in a page, or of no kind: */
	unsigned what;
	uint32_t window, detail, modifiers;
	int x, y;
};

static bool noting;
static long long note_until;
static bool pages_told, passing;     /* the add-on tells of pages; a thread passes on what there is */
static long long pages_tried;
static struct did *dids, **dids_end = &dids;

static void dids_clear(void) {
	while (dids != NULL) {
		struct did *next = dids->next;
		json_free(&dids->page);
		free(dids);
		dids = next;
	}
	dids_end = &dids;
}

static bool pages_begin(char *why) {
	struct text line = {0};
	struct json answer;
	long long left = note_until - now_ms();
	pages_tried = now_ms();
	text_format(&line, "\"do\":\"show\",\"seconds\":%lld", (left + 999) / 1000);
	bool begun = page_ask(&line, answer_limit, &answer, why);
	json_free(&answer);
	pages_told = begun && noting;
	return begun;
}

static void pages_end_run(void *data) {
	struct text line = {0};
	struct json answer;
	char why[why_most];
	text_put(&line, "\"do\":\"show\",\"seconds\":0");
	page_ask(&line, answer_limit, &answer, why);
	json_free(&answer);
}

/* Which buttons and keys, and in which app. Of Firefox there is nothing here: a window of its can be private, and what is done in
 * a page the add-on tells better. */
static void did_put(const struct did *did, const char *app) {
	static const char *const buttons[] = {"click", "menu", "middle"};
	struct text line = {0};
	text_put(&line, "{\"event\":\"noted\",\"step\":{\"do\":");
	if (did->what == TW_AGENT_V1_NOTED_CLICK) {
		uint32_t button = did->detail - 0x110;
		if (button >= LENGTH(buttons)) {
			text_clear(&line);
			return;
		}
		text_format(&line, "\"%s\",\"at\":[%d,%d]", buttons[button], did->x, did->y);
	} else if (did->what == TW_AGENT_V1_NOTED_KEY) {
		static const struct { uint32_t held; const char *name; } held[] = {
			{TW_AGENT_WINDOW_V1_MODIFIER_CTRL, "ctrl+"}, {TW_AGENT_WINDOW_V1_MODIFIER_ALT, "alt+"},
			{TW_AGENT_WINDOW_V1_MODIFIER_SUPER, "super+"}, {TW_AGENT_WINDOW_V1_MODIFIER_SHIFT, "shift+"},
		};
		char name[64], key[128] = "";
		xkb_keysym_get_name(did->detail, name, sizeof(name));
		for (size_t i = 0; i < LENGTH(held); i++) {
			strcat(key, (did->modifiers & held[i].held) != 0 ? held[i].name : "");
		}
		strncat(key, name, sizeof(key) - strlen(key) - 1);
		text_put(&line, "\"key\",\"value\":");
		text_json(&line, key);
	} else {
		text_put(&line, "\"text\"");
	}
	text_format(&line, ",\"window\":%u,\"app\":", did->window);
	text_json(&line, app);
	text_put(&line, "}}");
	app_say(&line);
}

static void pass_run(void *data) {
	while (noting && dids != NULL) {
		struct did *did = dids;
		dids = did->next;
		dids_end = dids != NULL ? dids_end : &dids;
		if (did->page.kind == JSON_OBJECT) {
			struct text line = {0};
			text_put(&line, "{\"event\":\"noted\",\"step\":");
			text_value(&line, &did->page);
			text_put(&line, "}");
			app_say(&line);
		} else {
			char app[256], why[why_most];
			bool terminal, there = work_app(did->window, app, sizeof(app), &terminal);
			if (there && work_is_firefox(did->window)) {
				/* It was started since, or anew. */
				if (!pages_told && noting && now_ms() - pages_tried > 5000) {
					pages_begin(why);
				}
			} else if (there && noting) {
				did_put(did, app);
			}
		}
		json_free(&did->page);
		free(did);
	}
	passing = false;
}

static void did_new(const struct did *given) {
	struct did *did = noting ? calloc(1, sizeof(*did)) : NULL;
	if (did == NULL) {
		return;
	}
	*did = *given;
	did->next = NULL;
	*dids_end = did;
	dids_end = &did->next;
	passing = passing || work_begin(pass_run, NULL);
}

void show_did(unsigned what, uint32_t window, int x, int y, uint32_t detail, uint32_t modifiers) {
	did_new(&(struct did){.what = what, .window = window, .detail = detail, .modifiers = modifiers, .x = x, .y = y});
}

void show_page(struct json *step) {
	if (noting && pages_told && step->kind == JSON_OBJECT) {
		did_new(&(struct did){.page = *step});
	} else {
		json_free(step);
	}
	*step = (struct json){0};
}

void show_over(unsigned why) {
	static const char *const words[] = {"asked", "time", "locked", "stopped", "closed"};
	if (!noting) {
		return;
	}
	noting = false;
	dids_clear();
	if (pages_told && page_here()) {
		work_begin(pages_end_run, NULL);
	}
	pages_told = false;
	app_event("{\"event\":\"noted\",\"over\":\"%s\"}", why < LENGTH(words) ? words[why] : words[0]);
}

bool show_note(const struct json *json, struct text *line, char *why) {
	double seconds = get(json, "for", 0);
	if (!(seconds > 0)) {
		if (noting) {
			/* What was done last is told before the end. */
			for (int i = 0; i < 40 && passing; i++) {
				wait_for(NULL, 25);
			}
			hands_note(0);
		}
		return true;
	}
	if (noting) {
		return fail(why, "what the owner does is noted already");
	}
	seconds = fmin(ceil(seconds), 600);
	noting = true;
	note_until = now_ms() + (long long)seconds * 1000;
	if (!hands_note((unsigned)seconds)) {
		bool old = noting; /* tw has not said that it is over: it does not know of it */
		noting = false;
		return fail(why, old ? "tw is older than tw-agent and cannot show that something is noted: it has to be started anew" :
			"nothing is noted now: the screen is locked, or the window the owner speaks to you in is not there");
	}
	char pages[why_most] = "";
	if (!pages_begin(pages) && noting) {
		text_put(line, ",\"pages\":");
		text_json(line, pages);
	}
	return noting || fail(why, "it was over before it began");
}

/* --- What is waited for ------------------------------------------------------------------------ */

enum { watches_most = 16, looks_kept = 5, soon = 2000 };

enum awaited { TEXT, GONE_TEXT, REST, END, CHANGE };

struct watch {
	unsigned number; /* 0: none */
	enum awaited kind;
	uint32_t window;
	double tab; /* or -1 */
	char *text, *path;
	double n;
	int frame, every, quiet;
	bool anew, checked; /* the page is loaded again; it was looked at once */
	double x, y; /* of a place in a window, in thousandths */
	uint64_t was[looks_kept]; /* what it looked like at first; a cursor blinks */
	size_t looks;
	unsigned different, failed;
	long shell; /* in a terminal: what is run from */
	bool busy;
	long long next; /* 0: tw says when */
};

static struct watch watches[watches_most];
static unsigned watch_count;

static uint64_t hash_of(const char *text) {
	uint64_t hash = 14695981039346656037u;
	for (; *text != '\0'; text++) {
		hash = (hash ^ (unsigned char)*text) * 1099511628211u;
	}
	return hash;
}

/* tw is asked for what those that wait for this window need. */
static void window_kept(uint32_t window) {
	int quiet = 0;
	bool wanted = false;
	for (size_t i = 0; window != 0 && i < watches_most; i++) {
		const struct watch *watch = &watches[i];
		if (watch->number != 0 && watch->window == window && watch->tab < 0) {
			wanted = true;
			quiet = watch->kind == REST && (quiet == 0 || watch->quiet < quiet) ? watch->quiet : quiet;
		}
	}
	if (wanted) {
		hand_wait(window, quiet);
	} else if (window != 0) {
		hand_wait_end(window);
	}
}

static void watch_drop(struct watch *watch) {
	uint32_t window = watch->tab < 0 ? watch->window : 0;
	free(watch->text);
	free(watch->path);
	*watch = (struct watch){0};
	window_kept(window);
}

static void watch_say(struct watch *watch, bool so, const char *why) {
	unsigned number = watch->number;
	watch_drop(watch);
	if (so) {
		app_event("{\"event\":\"watched\",\"watch\":%u,\"is\":\"so\"}", number);
	} else {
		app_event("{\"event\":\"watched\",\"watch\":%u,\"is\":\"over\",\"why\":\"%s\"}", number, why);
	}
}

/* Of the process: its parent's, its own group and the one that has the terminal. */
static bool groups_of(long pid, long *group, long *front) {
	char path[64], line[1024];
	snprintf(path, sizeof(path), "/proc/%ld/stat", pid);
	FILE *stream = fopen(path, "re");
	if (stream == NULL) {
		return false;
	}
	size_t length = fread(line, 1, sizeof(line) - 1, stream);
	fclose(stream);
	line[length] = '\0';
	const char *after = strrchr(line, ')');
	return after != NULL && sscanf(after + 1, " %*c %*d %ld %*d %*d %ld", group, front) == 2;
}

/* What the terminal has started: its shell, if it is one. */
static size_t children_of(long pid, long *first) {
	char path[64];
	snprintf(path, sizeof(path), "/proc/%ld/task", pid);
	DIR *tasks = opendir(path);
	size_t count = 0;
	for (struct dirent *task; tasks != NULL && (task = readdir(tasks)) != NULL;) {
		char name[400];
		long child;
		snprintf(name, sizeof(name), "%s/%s/children", path, task->d_name);
		FILE *stream = task->d_name[0] != '.' ? fopen(name, "re") : NULL;
		while (stream != NULL && fscanf(stream, "%ld", &child) == 1) {
			*first = count++ == 0 ? child : *first;
		}
		if (stream != NULL) {
			fclose(stream);
		}
	}
	if (tasks != NULL) {
		closedir(tasks);
	}
	return count;
}

static bool shell_works(long shell) {
	long group, front;
	return groups_of(shell, &group, &front) && front > 0 && front != group;
}

/* What it looks like there now; 0 if it cannot be seen. */
static uint64_t picture_hash(const struct watch *watch) {
	struct held *held = hold(watch->window);
	if (held == NULL || !held->sized) {
		return 0;
	}
	double width = fmin(240, held->width), height = fmin(80, held->height);
	double x = fmax(0, fmin(watch->x * held->width / 1000 - width / 2, held->width - width));
	double y = fmax(0, fmin(watch->y * held->height / 1000 - height / 2, held->height - height));
	struct text png = {0};
	char why[why_most];
	bool taken = picture_take(watch->window, x, y, width, height, (int)width, (int)height, &png, why);
	uint64_t hash = taken ? hash_of(png.data) : 0;
	text_clear(&png);
	return hash;
}

enum look { NOT_YET, IS_SO, SOONER /* it seems so: once more, before that is said */, FAILED_LOOK, TAB_GONE };

static enum look differs(struct watch *watch, uint64_t now) {
	bool known = false;
	for (size_t i = 0; i < watch->looks; i++) {
		known = known || watch->was[i] == now;
	}
	watch->different = known ? 0 : watch->different + 1;
	return known ? NOT_YET : watch->different >= 2 ? IS_SO : SOONER;
}

/* One look. It waits, so `watch` is taken by its number afterwards. */
static enum look look_page(struct watch *watch, char *why) {
	struct text line = {0};
	struct json answer;
	if (watch->kind == END) {
		text_format(&line, "\"do\":\"about\",\"tab\":%.0f", watch->tab);
	} else {
		text_format(&line, "\"do\":\"await\",\"tab\":%.0f%s", watch->tab, watch->anew && watch->checked ? ",\"anew\":true" : "");
		if (watch->text != NULL) {
			text_put(&line, ",\"text\":");
			text_json(&line, watch->text);
		} else if (watch->path != NULL) {
			text_format(&line, ",\"frame\":%d,\"path\":", watch->frame);
			text_json(&line, watch->path);
		} else {
			text_format(&line, ",\"n\":%.0f", watch->n);
		}
	}
	bool answered = page_ask(&line, load_limit * 2 + answer_limit, &answer, why);
	if (!answered) {
		return strstr(why, "that tab is closed") != NULL ? TAB_GONE : FAILED_LOOK;
	}
	enum look is = NOT_YET;
	bool has = json_true(json_get(&answer, "has"), false);
	if (watch->kind == END || json_true(json_get(&answer, "loading"), false)) {
		is = NOT_YET;
	} else if (watch->kind == TEXT) {
		is = has ? IS_SO : NOT_YET;
	} else if (watch->kind == GONE_TEXT) {
		watch->different = has ? 0 : watch->different + 1;
		is = has ? NOT_YET : watch->different >= 2 ? IS_SO : SOONER;
	} else {
		const char *path = json_string(json_get(&answer, "path"), "");
		uint64_t now = hash_of(json_string(json_get(&answer, "words"), ""));
		if (watch->path == NULL && path[0] != '\0') {
			watch->path = strdup(path);
			watch->frame = (int)get(&answer, "frame", 0);
			watch->was[watch->looks++] = now;
		} else {
			is = differs(watch, now);
		}
	}
	json_free(&answer);
	watch->checked = true;
	return is;
}

static enum look look_window(struct watch *watch) {
	if (watch->kind == END) {
		watch->different = shell_works(watch->shell) ? 0 : watch->different + 1;
		return watch->different == 0 ? NOT_YET : watch->different >= 2 ? IS_SO : SOONER;
	}
	uint64_t now = picture_hash(watch);
	return now == 0 ? NOT_YET /* locked, or stopped: later */ : differs(watch, now);
}

static struct watch *watch_find(unsigned number) {
	for (size_t i = 0; number != 0 && i < watches_most; i++) {
		if (watches[i].number == number) {
			return &watches[i];
		}
	}
	return NULL;
}

static void look_run(void *data) {
	unsigned number = (unsigned)(uintptr_t)data;
	struct watch *watch = watch_find(number);
	if (watch == NULL) {
		return;
	}
	/* It may be dropped while this waits: what is looked with is a copy. */
	struct watch copy = *watch;
	copy.text = copy.text != NULL ? strdup(copy.text) : NULL;
	copy.path = copy.path != NULL ? strdup(copy.path) : NULL;
	char why[why_most] = "";
	enum look is = copy.tab >= 0 ? look_page(&copy, why) : look_window(&copy);
	free(copy.text);
	free(copy.path);
	watch = watch_find(number);
	if (watch == NULL) {
		return;
	}
	watch->busy = false;
	watch->checked = copy.checked;
	watch->different = copy.different;
	watch->failed = is == FAILED_LOOK ? watch->failed + 1 : 0;
	watch->next = now_ms() + (is == SOONER ? soon : watch->every * 1000LL);
	if (is == IS_SO || (is == TAB_GONE && watch->kind == END)) {
		watch_say(watch, true, "");
	} else if (is == TAB_GONE) {
		watch_say(watch, false, "that tab was closed");
	} else if (watch->failed >= 5) {
		watch_say(watch, false, "it could not be looked at any more");
	}
	main_again();
}

int show_turn(void) {
	long long now = now_ms(), next = -1;
	for (size_t i = 0; i < watches_most; i++) {
		struct watch *watch = &watches[i];
		if (watch->number == 0 || watch->next == 0 || watch->busy) {
			continue;
		}
		if (watch->next <= now) {
			watch->busy = work_begin(look_run, (void *)(uintptr_t)watch->number);
			watch->next = watch->busy ? watch->next : now + 1000;
		}
		if (!watch->busy && (next < 0 || watch->next - now < next)) {
			next = watch->next - now;
		}
	}
	return (int)next;
}

void show_rested(uint32_t window) {
	int quiet = 0;
	for (size_t i = 0; i < watches_most; i++) {
		if (watches[i].number != 0 && watches[i].window == window && watches[i].kind == REST && (quiet == 0 || watches[i].quiet < quiet)) {
			quiet = watches[i].quiet;
		}
	}
	for (size_t i = 0; i < watches_most; i++) {
		if (watches[i].number != 0 && watches[i].window == window && watches[i].kind == REST && watches[i].quiet <= quiet) {
			watch_say(&watches[i], true, "");
		}
	}
}

void show_closed(uint32_t window) {
	for (size_t i = 0; i < watches_most; i++) {
		if (watches[i].number != 0 && watches[i].window == window && watches[i].tab < 0) {
			watch_say(&watches[i], watches[i].kind == END, "that window was closed");
		}
	}
}

void show_page_gone(void) {
	pages_told = false;
	pages_tried = 0;
	for (size_t i = 0; i < watches_most; i++) {
		if (watches[i].number != 0 && watches[i].tab >= 0) {
			watch_say(&watches[i], watches[i].kind == END, "Firefox was closed");
		}
	}
}

/* A page of this computer is asked more often than one of somebody else's. */
static bool is_near(const char *address) {
	static const char *const near[] = {"http://localhost", "https://localhost", "http://127.", "https://127.", "http://[::1]", "file:"};
	for (size_t i = 0; i < LENGTH(near); i++) {
		if (strncmp(address, near[i], strlen(near[i])) == 0) {
			return true;
		}
	}
	return false;
}

/* The first look at a page: what is there now, and how often it may be asked. */
static bool page_begin(struct watch *watch, bool *already, char *why) {
	struct text line = {0};
	struct json about;
	text_format(&line, "\"do\":\"about\",\"tab\":%.0f", watch->tab);
	if (!page_ask(&line, answer_limit, &about, why)) {
		return false;
	}
	int least = watch->anew ? 60 : is_near(json_string(json_get(&about, "address"), "")) ? 5 : 30;
	json_free(&about);
	watch->every = watch->every < least ? least : watch->every;
	if (watch->kind == END) {
		return true;
	}
	enum look is = look_page(watch, why);
	if (is == FAILED_LOOK || is == TAB_GONE) {
		return false;
	}
	*already = is == IS_SO;
	if (is == SOONER) {
		return fail(why, "that text is not there now, so it cannot go");
	}
	return watch->kind != CHANGE || watch->path != NULL || fail(why, "that place is not there any more");
}

static bool window_begin(struct watch *watch, bool terminal, const char *app, char *why) {
	struct held *held = hold(watch->window);
	if (held == NULL) {
		return fail(why, "%s", status_words(GONE));
	}
	if (!hand_wait(watch->window, 0)) {
		return fail(why, "tw is older than tw-agent and says nothing of windows that are waited for: it has to be started anew");
	}
	if (watch->kind == TEXT || watch->kind == GONE_TEXT) {
		return fail(why, "in %s no text can be read: wait for rest, for an end, or for a place there to change", app);
	}
	if (watch->kind == CHANGE) {
		for (; watch->looks < looks_kept; watch->looks++) {
			if (watch->looks > 0) {
				wait_for(NULL, 330);
			}
			if ((watch->was[watch->looks] = picture_hash(watch)) == 0) {
				return fail(why, "that window cannot be seen now: the screen is locked, or the owner pressed stop");
			}
		}
	}
	if (watch->kind == END && terminal) {
		long shell = 0;
		int pid = (held = hold(watch->window)) != NULL ? held->pid : 0;
		size_t count = pid > 0 ? children_of(pid, &shell) : 0;
		if (count != 1) {
			return fail(why, "which program runs in that terminal cannot be told: wait for rest there");
		}
		if (!shell_works(shell)) {
			return fail(why, "no program runs in that terminal now");
		}
		watch->shell = shell;
	}
	return true;
}

bool show_watch(const struct json *json, struct text *line, char *why) {
	static const struct { const char *name; enum awaited kind; } kinds[] = {
		{"text", TEXT}, {"gone", GONE_TEXT}, {"rest", REST}, {"end", END}, {"change", CHANGE},
	};
	const char *kind = json_string(json_get(json, "for"), ""), *text = json_string(json_get(json, "text"), NULL);
	struct watch watch = {.window = (uint32_t)get(json, "window", 0), .tab = get(json, "tab", -1), .n = get(json, "n", -1),
		.every = (int)fmax(5, fmin(get(json, "every", 0), 3600)), .quiet = (int)(fmax(1, fmin(get(json, "quiet", 10), 600)) * 1000),
		.anew = json_true(json_get(json, "anew"), false)};
	bool found = false, terminal = false, already = false;
	for (size_t i = 0; i < LENGTH(kinds); i++) {
		if (strcmp(kind, kinds[i].name) == 0) {
			watch.kind = kinds[i].kind;
			found = true;
		}
	}
	if (!found) {
		return fail(why, "\"for\" is \"text\", \"gone\", \"rest\", \"end\" or \"change\"");
	}
	char app[256] = "";
	if (watch.tab < 0) {
		if (!work_app(watch.window, app, sizeof(app), &terminal)) {
			return fail(why, "%s", status_words(GONE));
		}
		if (work_is_own(watch.window)) {
			return fail(why, "that is the window the owner speaks to you in: nothing is waited for there");
		}
		/* A window of Firefox stands for the tab that is in front of it. */
		if (work_is_firefox(watch.window) && watch.kind != REST && watch.kind != END && !work_front_tab(watch.window, &watch.tab, why)) {
			return false;
		}
	} else if (watch.kind == REST) {
		return fail(why, "only a window comes to rest: name that");
	}
	if (watch.kind == TEXT || watch.kind == GONE_TEXT) {
		if (text == NULL || text[0] == '\0' || strlen(text) > 400) {
			return fail(why, "which text? At most 400 bytes");
		}
		watch.text = strdup(text);
	} else if (watch.kind == CHANGE) {
		const struct json *at = json_get(json, "at");
		watch.x = json_number(json_at(at, 0), -1);
		watch.y = json_number(json_at(at, 1), -1);
		if (watch.tab >= 0 ? watch.n < 0 : !(watch.x >= 0 && watch.x <= 1000 && watch.y >= 0 && watch.y <= 1000)) {
			return fail(why, "which place? In a tab the number of it, in a window \"at\"");
		}
	}
	bool good = watch.tab >= 0 ? page_begin(&watch, &already, why) : window_begin(&watch, terminal, app, why);
	struct watch *free_one = NULL;
	for (size_t i = 0; i < watches_most && free_one == NULL; i++) {
		free_one = watches[i].number == 0 ? &watches[i] : NULL;
	}
	if (good && !already && free_one == NULL) {
		good = fail(why, "%d things are waited for already", watches_most);
	}
	if (!good || already) {
		free(watch.text);
		free(watch.path);
		window_kept(watch.tab < 0 ? watch.window : 0);
		text_put(line, good ? ",\"already\":true" : "");
		return good;
	}
	watch.number = ++watch_count;
	watch.next = watch.kind == REST || (watch.kind == END && watch.tab < 0 && !terminal) ? 0 : now_ms() + watch.every * 1000LL;
	*free_one = watch;
	window_kept(watch.tab < 0 ? watch.window : 0);
	text_format(line, ",\"watch\":%u,\"every\":%d", watch.number, watch.next == 0 ? 0 : watch.every);
	main_again();
	return true;
}

bool show_unwatch(const struct json *json, struct text *line, char *why) {
	struct watch *watch = watch_find((unsigned)get(json, "watch", 0));
	if (watch != NULL) {
		watch_drop(watch);
	}
	return true;
}

void show_close(void) {
	noting = false;
	dids_clear();
	for (size_t i = 0; i < watches_most; i++) {
		free(watches[i].text);
		free(watches[i].path);
		watches[i] = (struct watch){0};
	}
}

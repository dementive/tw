/*
 * What the app asks for (docs/agent.md): each request in a thread of its own, those
 * for one window or tab one after the other. Here the parts come together: the page
 * by the add-on (page.c), hands and pictures by tw (hands.c, picture.c), and what may
 * go where (rules.c).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/mime.h"
#include "agent.h"
#include "config.h"
#include "rules.h"
#include "shell.h"

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum {
	views_kept = 64, pages_kept = 32, talks_kept = 8, talk_name_most = 200, pressed_kept = 16, typed_kept = 8,
	left_button = 0x110, right_button = 0x111,
};

/* What a number of a view stands for: a window, or a tab of Firefox's, and which part
 * of it the picture had. For a window in its pixels, also for one of Firefox's when
 * its picture is of all of it; else for a tab in thousandths of what is seen of the
 * page. */
struct view {
	unsigned number;
	uint32_t window;
	double tab; /* or -1 */
	double x, y, width, height;
	bool pictured; /* only then somebody can know a place in it */
	unsigned made;
	double scroll[2], at; /* `at`: when it was taken, by the clock of the page */
	int whole_width, whole_height; /* of the window, if the part is in its pixels; else 0 */
	struct surface_observation surface;
	struct native_view *native;
};

/* What was seen last of a tab, to say what has changed. */
struct page {
	double tab;
	struct json lines;
	char *address;
	double begun; /* when it was loaded: the address is the same when it is loaded again */
	enum privacy privacy;
	uint32_t window;
};

/* A conversation of the app's: what its owner said and what was read in it, for the rules. */
struct talk {
	char name[talk_name_most + 1];
	struct rules *rules;
	uint32_t writer;   /* never reused when a conversation is forgotten */
	unsigned used;     /* the larger, the later */
	unsigned requests; /* under way for it */
	bool forgotten;    /* it goes with the last of them */
};

enum request_control { CONTROL_NONE, CONTROL_STOP, CONTROL_FORGET, CONTROL_STOP_ALL, CONTROL_RESUME };

struct request {
	struct request *next;
	struct json json;
	double id, tab; /* what it is about, or -1, */
	uint32_t window; /* or 0: those about one thing keep their order */
	const char *verb;
	struct talk *talk; /* NULL for what is about no conversation */
	enum request_control control;
	unsigned stop_generation;
	bool running;      /* it has its turn */
	bool asking;       /* the owner; meanwhile others may work in that window */
	bool stopped;      /* the owner stopped its conversation */
	struct text agreed; /* what the owner said yes to in this step, a line each */
	unsigned agreed_count;
	const struct json *absent; /* guarded result while the first step is pending */
	struct native_view *native; /* pins a view while its request gives up the lock */
};

/* The button that was pressed last in a tab: a dialog of the page's own that comes then asks about that. */
struct pressed {
	double tab;
	char *name, *near, *to;
	bool wrote, text, change, link;
	bool agreed;  /* the owner was asked, and said yes */
	bool dialog;  /* the page showed one when it was looked at last */
};

/* What is written in a terminal so far. */
struct typed {
	uint32_t window;
	struct shell_line line;
	bool checked; /* as it is */
	size_t from;  /* in Firefox: how much of it stood there before the cursor went to the line for addresses */
};

static struct talk *talks[talks_kept];
static unsigned talk_uses;
static uint32_t writers;
static _Thread_local struct request *current; /* what this thread is at */
uint32_t work_writer(void) {
	return current != NULL && current->talk != NULL ? current->talk->writer : 0;
}

static struct pressed pressed[pressed_kept];
static unsigned pressed_next;
static struct typed typed[typed_kept];
static unsigned typed_next;
/* Where the text on the agent's clipboard was copied. */
static struct { char *where; enum privacy privacy; unsigned copies; } clip_from;
static struct view views[views_kept];
static unsigned view_count;
static struct page pages[pages_kept];
static unsigned page_next, marks_next;
static unsigned moments; /* of the pictures and of what the agent scrolled, to know which came first */
static struct request *requests; /* the oldest first */
static unsigned requests_done;
static bool controlling;
static unsigned stop_generation;
/* The question to the owner that waits for an answer. */
static unsigned asked;
static struct wait_yes { struct wait_yes *next; unsigned number; bool done, yes; } *questions;

/* --- Answers ------------------------------------------------------------------------------ */

static void line_begin(struct text *line, const struct request *request, bool ok) {
	text_format(line, "{\"id\":%.17g,\"ok\":%s", request->id, ok ? "true" : "false");
}

static void line_string(struct text *line, const char *key, const char *value) {
	text_format(line, ",\"%s\":", key);
	text_json(line, value);
}

static const char stop_words[] = "the owner stopped it";

static void refuse(const struct request *request, const char *why) {
	struct text line = {0};
	line_begin(&line, request, false);
	line_string(&line, "why", request->stopped ? stop_words : why);
	text_put(&line, "}");
	app_say(&line);
}

/* The answer to a request, which is taken over: of one that was stopped nothing is told but that. */
static void answer(const struct request *request, struct text *line) {
	if (request->stopped) {
		text_clear(line);
		refuse(request, stop_words);
	} else {
		app_say(line);
	}
}

static void accept(const struct request *request) {
	struct text line = {0};
	line_begin(&line, request, true);
	text_put(&line, "}");
	answer(request, &line);
}

static bool fail(char *why, const char *format, ...) __attribute__((format(printf, 2, 3)));

static bool fail(char *why, const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(why, why_most, format, args);
	va_end(args);
	return false;
}

/* The extension owns a different browser window and pending events for each
 * conversation. Internal lookups for the user have no scope. */
static void scoped(struct text *line) {
	if (current == NULL) {
		return;
	}
	const char *name = json_string(json_get(&current->json, "talk"), NULL);
	bool tabs = strcmp(current->verb, "tabs") == 0 && !json_true(json_get(&current->json, "owner"), false);
	if (current->talk != NULL || name != NULL || tabs) {
		line_string(line, "scope", name != NULL ? name : "");
	}
}

/* Asks the add-on something; `format` makes the members of the question. */
static bool ask(struct json *answer, char *why, const char *format, ...) __attribute__((format(printf, 3, 4)));

static bool ask(struct json *answer, char *why, const char *format, ...) {
	char words[512];
	va_list args;
	va_start(args, format);
	vsnprintf(words, sizeof(words), format, args);
	va_end(args);
	struct text line = {0};
	text_put(&line, "{");
	text_put(&line, words);
	scoped(&line);
	return page_ask(&line, load_limit + answer_limit, answer, why);
}

/* The same with one more member, a string. */
static bool ask_with(struct json *answer, char *why, const char *key, const char *value, const char *format, ...)
	__attribute__((format(printf, 5, 6)));

static bool ask_with(struct json *answer, char *why, const char *key, const char *value, const char *format, ...) {
	char words[512];
	va_list args;
	va_start(args, format);
	vsnprintf(words, sizeof(words), format, args);
	va_end(args);
	struct text line = {0};
	text_put(&line, "{");
	text_put(&line, words);
	line_string(&line, key, value);
	scoped(&line);
	return page_ask(&line, load_limit + answer_limit, answer, why);
}

static double get(const struct json *json, const char *key, double fallback) {
	return json_number(json_get(json, key), fallback);
}

static const char *words_of(const struct json *json, const char *key) {
	return json_string(json_get(json, key), "");
}

/* --- Conversations --------------------------------------------------------------------------- */

/* The rules of the conversation that this thread works for. */
static struct rules *rules_here(void) {
	return current->talk->rules;
}

static struct talk *talk_find(const char *name) {
	for (size_t i = 0; i < talks_kept; i++) {
		if (talks[i] != NULL && strcmp(talks[i]->name, name) == 0) {
			talks[i]->used = ++talk_uses;
			return talks[i];
		}
	}
	return NULL;
}

static void talk_free(struct talk *talk) {
	rules_free(talk->rules);
	free(talk);
}

static void talk_forget(struct talk *talk) {
	for (size_t i = 0; i < talks_kept; i++) {
		talks[i] = talks[i] == talk ? NULL : talks[i];
	}
	if (talk->requests == 0) {
		talk_free(talk);
	} else {
		talk->forgotten = true;
	}
}

static struct talk *talk_new(const char *name) {
	size_t slot = 0;
	for (size_t i = 0; i < talks_kept; i++) {
		if (talks[i] == NULL || (talks[slot] != NULL && talks[i]->used < talks[slot]->used)) {
			slot = i;
		}
	}
	struct talk *talk = calloc(1, sizeof(*talk));
	if (talk == NULL || (talk->rules = rules_new()) == NULL) {
		free(talk);
		return NULL;
	}
	if (talks[slot] != NULL) {
		talk_forget(talks[slot]);
	}
	snprintf(talk->name, sizeof(talk->name), "%s", name);
	talk->writer = ++writers;
	talk->used = ++talk_uses;
	talks[slot] = talk;
	return talk;
}

/* What is shown to the app itself, the windows and the tabs, any conversation may have been told. */
static void all_read(const char *where, enum privacy privacy, const char *text) {
	for (size_t i = 0; i < talks_kept; i++) {
		if (talks[i] != NULL) {
			rules_read(talks[i]->rules, where, privacy, text);
		}
	}
}

void work_shown(const char *address, const char *text, bool drawn) {
	enum privacy privacy = rules_privacy(address, false, false, true);
	all_read(address, privacy, text != NULL ? text : "");
	for (size_t i = 0; drawn && i < talks_kept; i++) {
		if (talks[i] != NULL) {
			rules_unread(talks[i]->rules, privacy);
		}
	}
}

/* --- Views and pages -------------------------------------------------------------------------- */

static struct view *view_new(uint32_t window, double tab) {
	struct view *view = &views[view_count % views_kept];
	native_view_free(view->native);
	*view = (struct view){.number = ++view_count, .window = window, .tab = tab};
	return view;
}

static struct view *view_find(double number) {
	struct view *view = number >= 1 && number <= view_count ? &views[((unsigned)number - 1) % views_kept] : NULL;
	return view != NULL && view->number == number ? view : NULL;
}

static struct page *page_of(double tab) {
	for (size_t i = 0; i < pages_kept; i++) {
		if (pages[i].address != NULL && pages[i].tab == tab) {
			return &pages[i];
		}
	}
	return NULL;
}

static void page_drop(struct page *page) {
	json_free(&page->lines);
	free(page->address);
	*page = (struct page){0};
}

static struct page *page_new(double tab) {
	struct page *page = page_of(tab);
	if (page == NULL) {
		page = &pages[page_next++ % pages_kept];
	}
	page_drop(page);
	page->tab = tab;
	return page;
}

static struct pressed *pressed_of(double tab) {
	for (size_t i = 0; i < pressed_kept; i++) {
		if (pressed[i].name != NULL && pressed[i].tab == tab) {
			return &pressed[i];
		}
	}
	return NULL;
}

static void pressed_drop(struct pressed *one) {
	free(one->name);
	free(one->near);
	free(one->to);
	*one = (struct pressed){0};
}

/* A number of a view, a tab or an element would stand for something else in the next Firefox. */
void work_page_gone(void) {
	for (size_t i = 0; i < views_kept; i++) {
		if (views[i].number != 0 && views[i].tab >= 0) {
			views[i] = (struct view){0};
		}
	}
	for (size_t i = 0; i < pages_kept; i++) {
		page_drop(&pages[i]);
	}
	for (size_t i = 0; i < pressed_kept; i++) {
		pressed_drop(&pressed[i]);
	}
}

/* What the model is given to read of a page, for the rules: the page itself, and each
 * frame of another site for itself. */
static void sources_read(const struct json *look, bool seen) {
	const struct json *sources = json_get(look, "sources");
	for (size_t i = 0; i < json_count(sources); i++) {
		const struct json *source = &sources->children[i];
		const char *where = words_of(source, "address");
		enum privacy privacy = rules_privacy(where, json_true(json_get(source, "account"), false),
			json_true(json_get(source, "stranger"), false), false);
		rules_read(rules_here(), where, privacy, words_of(source, "text"));
		if (seen && json_true(json_get(source, "drawn"), false)) {
			rules_unread(rules_here(), privacy);
		}
	}
}

/* `seen`: what a picture of it shows, or NULL. */
static enum privacy page_read(const struct json *look, const struct json *seen) {
	const char *address = words_of(look, "address");
	enum privacy privacy = rules_privacy(address, json_true(json_get(look, "account"), false),
		json_true(json_get(look, "stranger"), false), json_true(json_get(look, "cookies"), false));
	struct text all = {0};
	text_put(&all, words_of(look, "title"));
	text_put(&all, "\n");
	text_put(&all, words_of(look, "text"));
	text_put(&all, seen != NULL ? words_of(seen, "text") : "");
	const char *const lists[] = {"lines", "fresh"};
	for (size_t k = 0; k < LENGTH(lists); k++) {
		const struct json *lines = json_get(look, lists[k]);
		for (size_t i = 0; i < json_count(lines); i++) {
			text_put(&all, "\n");
			text_put(&all, json_string(&lines->children[i], ""));
		}
	}
	/* The agent looked there first: a page of the owner's own is what they speak of. */
	if (!json_true(json_get(look, "mine"), false)) {
		rules_began(rules_here(), address, false);
	}
	rules_read(rules_here(), address, privacy, all.data != NULL ? all.data : "");
	text_clear(&all);
	sources_read(look, false);
	if (seen != NULL) {
		sources_read(seen, true);
		if (json_true(json_get(seen, "drawn"), false)) {
			rules_unread(rules_here(), privacy);
		}
	}
	const struct json *links = json_get(look, "links");
	for (size_t i = 0; i < json_count(links); i++) {
		rules_link(rules_here(), json_string(&links->children[i], ""), address);
	}
	return privacy;
}

static void array_put(struct text *line, const char *key, const struct json *array) {
	if (array != NULL && array->kind == JSON_ARRAY) {
		text_format(line, ",\"%s\":", key);
		text_value(line, array);
	}
}

/* The number a line begins with, or 0. */
static double number_of(const char *line) {
	char *end;
	double number = strtod(line, &end);
	return end > line && *end == ' ' ? number : 0;
}

struct page_line {
	size_t at;
	const char *words;
	double number;
};

static int by_number(const void *a, const void *b) {
	const struct page_line *x = a, *y = b;
	return (x->number > y->number) - (x->number < y->number);
}

static int by_line(const void *a, const void *b) {
	const struct page_line *x = a, *y = b;
	int order = by_number(x, y);
	return order ? order : strcmp(x->words, y->words);
}

/* Keep the original order for the report. Each sorted copy also serves for
 * looking up just the number, when the words behind it have changed. */
static void index_lines(struct page_line *index, const struct json *lines) {
	for (size_t i = 0; i < json_count(lines); i++) {
		const struct json *item = &lines->children[i];
		const char *words = json_string(item, "");
		double number = item->kind == JSON_NUMBER ? item->number : number_of(words);
		index[i] = (struct page_line){i, words, isnan(number) ? 0 : number};
	}
	qsort(index, json_count(lines), sizeof(*index), by_line);
}

/* "+" what is new, "~" what says something else now, "-" what is gone, and not only
 * out of view. */
static void changes_put(struct text *line, const struct json *before, const struct json *look) {
	const struct json *after = json_get(look, "lines"), *fresh = json_get(look, "fresh"), *came = json_get(look, "came");
	const struct json *removed = json_get(look, "gone");
	size_t old = json_count(before), now = json_count(after);
	size_t total = old + now + json_count(came) + json_count(removed);
	struct page_line *prior = calloc(total + 1, sizeof(*prior));
	char *change = calloc(old + now + 1, 1);
	if (prior == NULL || change == NULL) {
		free(prior);
		free(change);
		line->failed = true;
		return;
	}
	struct page_line *current_lines = prior + old, *arrived = current_lines + now, *lost = arrived + json_count(came);
	index_lines(prior, before);
	index_lines(current_lines, after);
	index_lines(arrived, came);
	index_lines(lost, removed);
	for (size_t i = 0; i < old; i++) {
		const struct page_line *key = &prior[i];
		if (key->words[0] != '(' && bsearch(key, lost, json_count(removed), sizeof(*key), by_number) &&
				!bsearch(key, current_lines, now, sizeof(*key), by_line)) {
			change[key->at] = '-';
		}
	}
	for (size_t i = 0; i < now; i++) {
		const struct page_line *key = &current_lines[i];
		if ((key->words[0] == '(' && strstr(key->words, " more lines") == NULL) ||
				bsearch(key, prior, old, sizeof(*key), by_line)) {
			continue;
		}
		bool changed = key->number != 0 && bsearch(key, prior, old, sizeof(*key), by_number);
		change[old + key->at] = changed ? '~' : bsearch(key, arrived, json_count(came), sizeof(*key), by_line) ? '>' : '+';
	}
	free(prior);
	size_t count = 0;
	bool told = false;
	text_put(line, ",\"changed\":[");
	/* What is new, what is gone, and at the end what was there all along and is only in view now. */
	for (int round = 0; round < 3; round++) {
		bool gone = round == 1, only = round == 2;
		const struct json *these = gone ? before : after;
		for (size_t i = 0; only && i < json_count(fresh); i++) {
			const char *words = json_string(&fresh->children[i], "");
			struct text one = {0};
			text_format(&one, "%s%s", words[0] == '(' ? "" : "+ ", words);
			text_put(line, count++ > 0 ? "," : "");
			text_json(line, one.data);
			text_clear(&one);
		}
		for (size_t i = 0; i < json_count(these); i++) {
			char how = change[(gone ? 0 : old) + i];
			if (!how || (how == '>') != only) {
				continue;
			}
			const char *words = json_string(&these->children[i], "");
			if (only && !told) {
				text_format(line, "%s\"(not new, but in view now:)\"", count++ > 0 ? "," : "");
				told = true;
			}
			struct text one = {0};
			text_format(&one, "%s%s", gone ? "- " : words[0] == '(' ? "" : how == '~' ? "~ " : "+ ", words);
			text_put(line, count++ > 0 ? "," : "");
			text_json(line, one.data);
			text_clear(&one);
		}
	}
	text_put(line, "]");
	free(change);
}

/* --- Where in Firefox --------------------------------------------------------------------------- */

/* How far the window begins inside of what Firefox draws, which has a shadow around it. */
static double shadow_of(int length, double scale, const struct json *place, const char *outer) {
	return fmax((get(place, outer, 0) / scale - length) / 2, 0);
}

/* How many of the screen's pixels are one of the window's own. tw says it of what the window has drawn, which for one that is
 * out of sight may be of before; Firefox knows it of itself. The one that fits its size is right. */
static double scale_of(const struct held *held, const struct json *place) {
	enum { shadows_most = 200 };
	double told = held->scale / 120.0, zoom = get(place, "zoom", 0), own = zoom > 0 ? get(place, "ratio", 0) / zoom : 0;
	double outer = get(place, "outerWidth", 0), around = outer / told - held->width;
	double around_own = own > 0 ? outer / own - held->width : -shadows_most;
	return (around < -2 || around > shadows_most) && around_own >= -2 && around_own <= shadows_most ? own : told;
}

/* A window's own pixels from those the page counts in, which are the screen's and
 * begin with the shadow that Firefox draws around itself. */
static bool in_window(const struct held *held, const struct json *place, double *x, double *y) {
	double scale = scale_of(held, place);
	*x = get(place, "x", -1) / scale - shadow_of(held->width, scale, place, "outerWidth");
	*y = get(place, "y", -1) / scale - shadow_of(held->height, scale, place, "outerHeight");
	return *x >= 0 && *y >= 0 && *x < held->width && *y < held->height;
}

enum { tab_hidden = -2 };

/* The tab in front in a window of Firefox's, and what is known of it. tab_hidden if the add-on is not shown that window. */
static bool tab_in_front(uint32_t window, double *tab, char *why) {
	struct json answer;
	if (!ask(&answer, why, "\"do\":\"tabs\"")) {
		return false;
	}
	const struct json *tabs = json_get(&answer, "tabs");
	bool found = false;
	for (size_t i = 0; i < json_count(tabs) && !found; i++) {
		const struct json *one = &tabs->children[i];
		if (json_true(json_get(one, "active"), false) && page_window(get(one, "window", -1)) == window) {
			*tab = get(one, "tab", -1);
			found = true;
		}
	}
	json_free(&answer);
	*tab = found ? *tab : tab_hidden;
	return found || fail(why, "that window of Firefox is private, or none that the add-on is shown: it is not looked at");
}

static const char own_words[] = "that is the window the owner speaks to you in: it is not for you to look at or to work in";

static bool is_own(uint32_t window) {
	return window_classify(window, NULL, 0).own;
}

static bool is_firefox(uint32_t window) {
	return window_classify(window, NULL, 0).firefox;
}

/* Bracket the window list with observations so title and app belong to the
 * same revision used to match the accessibility peer. */
static bool native_window(uint32_t id, struct surface_observation *identity, char **title, char where[300], char *why) {
	struct window *windows;
	size_t count;
	*title = NULL;
	if (!native_enabled() || !hand_surface(id, identity, why) || (identity->flags & SURFACE_IDENTIFIABLE) == 0) {
		return fail(why, "the accessibility window cannot be identified uniquely");
	}
	if (!windows_now(&windows, &count, NULL)) {
		return fail(why, "the window list could not be read");
	}
	for (size_t i = 0; i < count; i++) {
		const struct window *window = &windows[i];
		if (window->id == id && window->app != NULL && window->title != NULL &&
				!app_is(window->app, own_apps, LENGTH(own_apps)) && !app_is(window->app, firefox_apps, LENGTH(firefox_apps)) &&
				!app_is(window->app, terminal_apps, LENGTH(terminal_apps)) && rules_native_accessible(window->app)) {
			*title = strdup(window->title);
			snprintf(where, 300, "window:%s", window->app);
			break;
		}
	}
	windows_free(windows, count);
	return *title != NULL || fail(why, "this window cannot be read through native accessibility");
}

static bool look_native(uint32_t window, const char *query, struct native_view **native, struct text *line, char *why) {
	struct surface_observation identity;
	char *title, where[300];
	if (!native_window(window, &identity, &title, where, why)) {
		return false;
	}
	bool read = native_look(window, title, &identity, query, native, line, 0, why);
	free(title);
	if (read) {
		rules_read(rules_here(), where, PRIVATE, native_view_text(*native));
	}
	return read;
}

bool work_front_tab(uint32_t window, double *tab, char *why) {
	return tab_in_front(window, tab, why);
}

bool work_is_own(uint32_t window) {
	return is_own(window);
}

bool work_is_firefox(uint32_t window) {
	return is_firefox(window);
}

bool work_app(uint32_t window, char *app, size_t size, bool *terminal) {
	char where[300];
	struct classification app_info = window_classify(window, where, sizeof(where));
	*terminal = app_info.terminal;
	if (!app_info.found) {
		return false;
	}
	snprintf(app, size, "%s", where + strlen("window:"));
	return true;
}

/* Something to be said beside the answer, once. */
static void note(struct text *notes, const char *words) {
	if (words != NULL && words[0] != '\0' && (notes->data == NULL || strstr(notes->data, words) == NULL)) {
		text_put(notes, notes->length > 0 ? "; " : "");
		text_put(notes, words);
	}
}

static void notes_put(struct text *line, struct text *notes) {
	if (notes->length > 0) {
		line_string(line, "note", notes->data);
	}
	text_clear(notes);
}

/* What to do about a dialog that no add-on can see. */
static const char dialog_words[] = "the page shows a dialog of its own (alert, confirm or prompt): Return says yes to it, Escape no";
static const char print_words[] = "Firefox shows the preview of a print, which the page has asked for: Escape closes it, and Return would print";

static const char *dialog_is(const struct json *json) {
	return json_true(json_get(json, "print"), false) ? print_words : dialog_words;
}

/* --- Looking ------------------------------------------------------------------------------------------ */

struct show {
	bool list, text, picture;
};

static struct show show_of(const struct json *json, bool page) {
	const char *show = json_string(json_get(json, "show"), page ? "list" : "picture");
	return (struct show){strcmp(show, "list") == 0 || strcmp(show, "both") == 0, strcmp(show, "text") == 0,
		strcmp(show, "picture") == 0 || strcmp(show, "both") == 0};
}

static bool part_of(const struct json *json, double part[4], char *why) {
	const struct json *given = json_get(json, "part");
	part[0] = part[1] = 0;
	part[2] = part[3] = 1000;
	if (given == NULL || given->kind == JSON_NULL) {
		return true;
	}
	for (size_t i = 0; i < 4; i++) {
		part[i] = json_number(json_at(given, (double)i), -1);
		if (part[i] < 0 || json_count(given) != 4) {
			return fail(why, "a part is [x, y, width, height] in 0 to 1000");
		}
	}
	return (part[2] > 0 && part[3] > 0) || fail(why, "that part is empty");
}

static void picture_begin(struct text *line, int width, int height, const double part[4]) {
	text_format(line, ",\"picture\":{\"width\":%d,\"height\":%d,\"part\":[%.0f,%.0f,%.0f,%.0f],\"png\":\"", width, height,
		part[0], part[1], part[2], part[3]);
}

static bool picture_end(struct text *line, size_t start, bool taken) {
	if (taken) {
		text_put(line, "\"}");
	} else if (line->data != NULL) {
		line->length = start;
		line->data[start] = '\0';
	}
	return taken && !line->failed;
}

/* A picture of a window or a part of it, and the view that its places belong to. */
static bool window_picture(struct view *view, const double part[4], struct text *line, char *why) {
	struct held *held = hold(view->window);
	if (held == NULL) {
		return fail(why, "%s", status_words(GONE));
	}
	double whole_width = held->width, whole_height = held->height, scale = held->scale / 120.0;
	view->x = fmin(part[0], 1000) * whole_width / 1000;
	view->y = fmin(part[1], 1000) * whole_height / 1000;
	view->width = part[2] * whole_width / 1000;
	view->height = part[3] * whole_height / 1000;
	view->whole_width = held->width;
	view->whole_height = held->height;
	picture_part(whole_width, whole_height, &view->x, &view->y, &view->width, &view->height);
	bool all = part[2] >= 1000 && part[3] >= 1000;
	if (all && held->menus > 0 && (held->menus_width > held->width || held->menus_height > held->height)) {
		/* A menu sticks out: all of it, in the same shape. */
		double grown = fmax(held->menus_width / whole_width, held->menus_height / whole_height);
		view->x = held->menus_x;
		view->y = held->menus_y;
		view->width = whole_width * grown;
		view->height = whole_height * grown;
	}
	int width, height;
	picture_shape(whole_width * scale, whole_height * scale, &width, &height);
	size_t start = line->length;
	picture_begin(line, width, height, (double[]){view->x * 1000 / whole_width, view->y * 1000 / whole_height,
		view->width * 1000 / whole_width, view->height * 1000 / whole_height});
	bool taken = picture_take(view->window, view->x, view->y, view->width, view->height, width, height, line, why);
	if (!picture_end(line, start, taken)) {
		return false;
	}
	view->pictured = true;
	view->made = ++moments;
	return true;
}

/* A picture of what is seen of a page. tw takes it when the tab is in front, with
 * whatever menu hangs over it; else Firefox draws it, and the owner's window stays as
 * it is. */
static bool page_picture(struct view *view, const struct json *look, const double part[4], struct text *line, char *why) {
	double seen_width = get(look, "width", 1), seen_height = get(look, "height", 1), ratio = get(look, "ratio", 1);
	view->x = fmin(part[0], 1000);
	view->y = fmin(part[1], 1000);
	view->width = part[2];
	view->height = part[3];
	picture_part(1000, 1000, &view->x, &view->y, &view->width, &view->height);
	int width, height;
	bool taken = false;
	picture_shape(seen_width * ratio, seen_height * ratio, &width, &height);
	uint32_t window = json_true(json_get(look, "active"), false) ? page_window(get(look, "window", -1)) : 0;
	struct held *held = window != 0 ? hold(window) : NULL;
	double left, top;
	if (held != NULL && held->menus > 0) {
		/* A menu of Firefox's own, or the list of a <select>, reaches out of the page. */
		return window_picture(view, part, line, why);
	}
	const struct json corner[] = {
		{.kind = JSON_NUMBER, .key = (char *)"x", .number = get(look, "left", 0)},
		{.kind = JSON_NUMBER, .key = (char *)"y", .number = get(look, "top", 0)},
		{.kind = JSON_NUMBER, .key = (char *)"outerWidth", .number = get(look, "outerWidth", 0)},
		{.kind = JSON_NUMBER, .key = (char *)"outerHeight", .number = get(look, "outerHeight", 0)},
		{.kind = JSON_NUMBER, .key = (char *)"ratio", .number = ratio}, {.kind = JSON_NUMBER, .key = (char *)"zoom", .number = get(look, "zoom", 0)},
	};
	const struct json place = {.kind = JSON_OBJECT, .children = (struct json *)corner, .count = LENGTH(corner)};
	size_t start = line->length;
	picture_begin(line, width, height, (double[]){view->x, view->y, view->width, view->height});
	if (held != NULL && in_window(held, &place, &left, &top)) {
		double scale = ratio / scale_of(held, look);
		double across = fmin(seen_width * scale, held->width - left), down = fmin(seen_height * scale, held->height - top);
		taken = picture_take(window, left + view->x * across / 1000, top + view->y * down / 1000, view->width * across / 1000,
			view->height * down / 1000, width, height, line, why);
	}
	struct json answer;
	if (!taken && ask(&answer, why, "\"do\":\"picture\",\"tab\":%.0f,\"x\":%.3f,\"y\":%.3f,\"w\":%.3f,\"h\":%.3f,\"width\":%d,"
			"\"height\":%d", view->tab, view->x, view->y, view->width, view->height, width, height)) {
		const char *made = words_of(&answer, "png");
		taken = picture_good(made) || fail(why, "Firefox made no picture of that page");
		if (taken) {
			size_t length = strlen(made);
			if (text_reserve(line, length + 128)) {
				text_add(line, made, length);
			}
		}
		json_free(&answer);
	}
	if (!picture_end(line, start, taken)) {
		return false;
	}
	view->pictured = true;
	return true;
}

/* Looks at a tab and puts what is there into `line`. `after`: how the page was before,
 * to say what changed instead of all of it. `notes`: what else is to be said. False
 * with `why` if it cannot be read. */
static bool look_at_tab(double tab, const struct json *json, struct show show, bool after, struct text *line, struct text *notes,
		char *why) {
	double part[4];
	const char *find = json_string(json_get(json, "find"), NULL);
	bool partly = json_count(json_get(json, "part")) == 4;
	bool preview = json_true(json_get(json, "preview"), false);
	if (!part_of(json, part, why)) {
		return false;
	}
	struct text question = {0};
	text_format(&question, "{\"do\":\"look\",\"tab\":%.0f,\"show\":\"%s\",\"after\":%s,\"fresh\":%s", tab,
		preview ? "none" : show.text ? "text" : "list", after ? "true" : "false", after && !show.text ? "true" : "false");
	if (preview) {
		text_put(&question, ",\"preview\":true");
	}
	if (partly && find == NULL) {
		text_format(&question, ",\"part\":[%.17g,%.17g,%.17g,%.17g]", part[0], part[1], part[2], part[3]);
	}
	if (find != NULL) {
		line_string(&question, "find", find);
	}
	if (show.text) {
		text_format(&question, ",\"from\":%.0f", fmax(0, get(json, "from", 0)));
	}
	const struct page *before = page_of(tab);
	if (after && before != NULL) {
		size_t had = 0;
		text_put(&question, ",\"had\":[");
		for (size_t i = 0; i < json_count(&before->lines); i++) {
			double line_number = number_of(json_string(&before->lines.children[i], ""));
			if (line_number != 0) {
				text_format(&question, "%s%.0f", had++ > 0 ? "," : "", line_number);
			}
		}
		text_put(&question, "]");
	}
	struct json look;
	scoped(&question);
	if (!page_ask(&question, load_limit + answer_limit, &look, why)) {
		return false;
	}
	/* What a picture shows can be read too, so the rules have to know it. */
	struct json words = {0};
	if (show.picture) {
		char ignored[why_most];
		ask(&words, ignored, "\"do\":\"look\",\"tab\":%.0f,\"show\":\"text\",\"preview\":true,\"part\":[0,0,1000,1000]", tab);
	}
	enum privacy privacy = page_read(&look, show.picture ? &words : NULL);
	json_free(&words);

	/* Refreshing the pane must not evict a working view, even in another conversation. */
	struct view temporary = {.tab = tab};
	struct view *view = preview ? &temporary : view_new(0, tab);
	view->x = view->y = 0;
	view->width = view->height = 1000;
	const struct json *scroll = json_get(&look, "scroll");
	view->scroll[0] = json_number(json_at(scroll, 0), 0);
	view->scroll[1] = json_number(json_at(scroll, 1), 0);
	view->at = get(&look, "at", 0);
	uint32_t window = page_window(get(&look, "window", -1));
	view->window = window;
	unsigned number = view->number;
	text_format(line, ",\"view\":%u,\"tab\":%.0f,\"window\":%u", number, tab, window);
	line_string(line, "title", words_of(&look, "title"));
	line_string(line, "address", words_of(&look, "address"));
	if (show.list && !preview) {
		/* An older add-on cannot vouch for coverage of a filtered list. */
		const struct json *modal = json_get(&look, "modal");
		bool incomplete = modal == NULL || modal->kind != JSON_BOOL || json_true(json_get(&look, "incomplete"), true);
		text_format(line, ",\"modal\":%s,\"incomplete\":%s",
			json_true(modal, false) || json_true(json_get(&look, "dialog"), false) ? "true" : "false",
			incomplete ? "true" : "false");
	}

	before = page_of(tab);
	size_t path = strcspn(words_of(&look, "address"), "?#");
	bool same_address = before != NULL && before->lines.kind == JSON_ARRAY && strcspn(before->address, "?#") == path &&
		strncmp(before->address, words_of(&look, "address"), path) == 0;
	double begun = json_number(json_get(&look, "begun"), 0);
	bool again = same_address && before->begun != begun;
	if (show.text) {
		line_string(line, "text", words_of(&look, "text"));
		if (words_of(&look, "more")[0] != '\0') {
			line_string(line, "more", words_of(&look, "more"));
		}
	} else if (after && same_address && !again) {
		changes_put(line, &before->lines, &look);
	} else {
		if (after) {
			struct text another = {0};
			text_format(&another, "another page: %s%s", words_of(&look, "title"), again ? " (loaded again, with new numbers)" : "");
			text_put(line, ",\"changed\":[");
			text_json(line, another.data);
			text_put(line, "]");
			text_clear(&another);
		}
		if (show.list || after) {
			array_put(line, "lines", json_get(&look, "lines"));
		}
	}
	const struct json *opened = json_get(&look, "opened"), *downloads = json_get(&look, "downloads");
	if (json_count(downloads) > 0) {
		array_put(line, "downloads", downloads);
	}
	for (size_t i = 0; i < json_count(downloads); i++) {
		rules_read(rules_here(), "window:firefox", PRIVATE, words_of(&downloads->children[i], "file"));
	}
	if (after) {
		text_put(line, ",\"opened\":[");
		for (size_t i = 0; i < json_count(opened); i++) {
			const struct json *one = &opened->children[i];
			text_format(line, "%s{\"tab\":%.0f,\"window\":%u", i > 0 ? "," : "", get(one, "tab", -1),
				page_window(get(one, "window", -1)));
			line_string(line, "title", words_of(one, "title"));
			line_string(line, "address", words_of(one, "address"));
			text_put(line, "}");
			rules_read(rules_here(), words_of(one, "address"), rules_privacy(words_of(one, "address"), false, false, true),
				words_of(one, "title"));
		}
		text_put(line, "]");
	}
	bool dialog = json_true(json_get(&look, "dialog"), false);
	if (dialog) {
		note(notes, dialog_is(&look));
	}
	if (!preview && pressed_of(tab) != NULL) {
		pressed_of(tab)->dialog = dialog;
	}
	if (show.picture) {
		view = preview ? &temporary : view_find(number);
		if (view != NULL && !page_picture(view, &look, part, line, why)) {
			note(notes, why);
		}
	}
	/* A tab and its outer window have independent histories. A failed or
	 * unsupported observation still leaves the page fully usable. */
	if (!preview && window != 0 && hand_surface_supported()) {
		struct surface_observation observed;
		char ignored[why_most];
		if (hand_surface(window, &observed, ignored) && (view = view_find(number)) != NULL) {
			view->surface = observed;
		}
	}
	/* The lines are kept for the next time; those of a part or a search are not the page. */
	if (!show.text && find == NULL && !partly && !preview) {
		struct page *page = page_new(tab);
		page->address = strdup(words_of(&look, "address"));
		page->begun = begun;
		page->window = window;
		page->privacy = privacy;
		for (size_t i = 0; i < look.count; i++) {
			if (strcmp(look.children[i].key, "lines") == 0) {
				page->lines = look.children[i];
				look.children[i] = (struct json){.key = page->lines.key};
				page->lines.key = NULL;
			}
		}
	}
	json_free(&look);
	return true;
}

/* `tab`: the one in front, if it is a window of Firefox's, or -1. */
static bool look_at_window_since(uint32_t window, double tab, const struct json *json, struct text *line,
		const struct view *before, char *why) {
	double part[4];
	if (!part_of(json, part, why)) {
		return false;
	}
	/* A page of which there is only a picture, of a PDF too. */
	struct json about;
	char ignored[why_most];
	if (tab >= 0 && ask(&about, ignored, "\"do\":\"about\",\"tab\":%.0f,\"cookies\":true", tab)) {
		rules_unread(rules_here(), rules_privacy(words_of(&about, "address"), false, false, json_true(json_get(&about, "cookies"), false)));
		json_free(&about);
	}
	struct view view = {.window = window, .tab = tab};
	struct show show = show_of(json, false);
	if (tab < 0 && native_enabled() && json_get(json, "show") == NULL && json_get(json, "part") == NULL &&
			(before == NULL || before->native != NULL)) {
		show = (struct show){.list = true};
	}
	size_t start = line->length;
	bool seen = false;
	char missing[why_most] = "";
	if (tab < 0 && native_enabled() && (show.list || show.text)) {
		seen = look_native(window, words_of(json, "find"), &view.native, line, missing);
		if (seen) {
			view.surface = native_view_surface(view.native);
			view.made = ++moments;
		}
		if (seen && show.text) {
			line_string(line, "text", native_view_text(view.native));
		}
	}
	if (tab < 0 && hand_surface_supported()) {
		if (!seen && !hand_surface(window, &view.surface, why)) {
			native_view_free(view.native);
			return false;
		}
		hand_surface_put(line, &view.surface, before != NULL && before->surface.revision != 0 ? &before->surface : NULL);
	}
	bool fallback = !seen && (show.list || show.text);
	if (show.picture || fallback || tab >= 0) {
		if (!window_picture(&view, part, line, why) && !seen) {
			line->length = start;
			if (line->data != NULL) {
				line->data[start] = '\0';
			}
			return false;
		}
		if (fallback) {
			line_string(line, "accessibilityUnavailable", *missing != '\0' ? missing : "native accessibility is disabled");
		}
	}
	if (json_true(json_get(json, "preview"), false)) {
		native_view_free(view.native);
	} else {
		struct view *saved = view_new(window, tab);
		view.number = saved->number;
		*saved = view;
	}
	text_format(line, ",\"view\":%u,\"window\":%u", view.number, window);
	return true;
}

static bool look_at_window(uint32_t window, double tab, const struct json *json, struct text *line, char *why) {
	return look_at_window_since(window, tab, json, line, NULL, why);
}

static void do_look(struct request *request) {
	const struct json *json = &request->json;
	char why[why_most] = "";
	double tab = get(json, "tab", -1), window = get(json, "window", -1);
	struct text line = {0}, notes = {0};
	line_begin(&line, request, true);
	struct classification info = {0};
	if (tab < 0 && window >= 0) {
		info = window_classify((uint32_t)window, NULL, 0);
	}
	bool ok;
	if (tab < 0 && window < 0) {
		ok = fail(why, "look at which? A window or a tab has to be named");
	} else if (info.own) {
		ok = fail(why, "%s", own_words);
	} else {
		ok = false;
		bool page = tab >= 0;
		if (!page && info.firefox) {
			page = tab_in_front((uint32_t)window, &tab, why);
		}
		struct show show = show_of(json, page);
		if (page) {
			ok = look_at_tab(tab, json, show, false, &line, &notes, why);
		}
		/* A page that no add-on may read is a window like any other. */
		if (!ok && window >= 0 && tab != tab_hidden && (!page || show.picture)) {
			ok = look_at_window((uint32_t)window, tab, json, &line, why);
		} else if (!ok && window < 0 && show.picture) {
			struct json about;
			char ignored[why_most];
			if (ask(&about, ignored, "\"do\":\"about\",\"tab\":%.0f", tab)) {
				uint32_t shown = json_true(json_get(&about, "active"), false) ? page_window(get(&about, "window", -1)) : 0;
				ok = shown != 0 && look_at_window(shown, tab, json, &line, why);
				json_free(&about);
			}
		}
	}
	if (ok) {
		text_put(&line, ",\"inspect\":true");
		notes_put(&line, &notes);
		text_put(&line, "}");
		answer(request, &line);
	} else {
		text_clear(&notes);
		text_clear(&line);
		refuse(request, why);
	}
}

/* --- Steps ----------------------------------------------------------------------------------------------- */

struct row {
	struct view view;
	double tab;         /* -1: a window without a page */
	uint32_t window;
	char where[256];    /* "window:APP" */
	bool terminal;
	double frame;       /* the frame the last step was in */
	const char *rest;
	unsigned took;
	bool moved;         /* another page came */
	bool unheard;       /* nothing of the last click came to the page */
	bool closed;        /* the tab is gone, as was asked */
	bool fronted;       /* the tab was not in front, and had to be brought there */
	bool wrote;         /* into a field, which the page may change again */
	bool begun;         /* a step was looked at */
	bool stuck;         /* the page shows a dialog of its own: nothing can be asked of it */
	char judged[256];   /* the site that what is typed next was let through for */
	struct text notes;
};

/* `other` is about the same as `request`, and what the two do would mix. */
static bool in_the_way(const struct request *request, const struct request *other) {
	return other != request && other->control == CONTROL_NONE && ((request->tab >= 0 && other->tab == request->tab) ||
		(request->window != 0 && other->window == request->window && !other->asking) ||
		(strcmp(request->verb, "pick") == 0 && strcmp(other->verb, "pick") == 0));
}

/* Only a complete, settled search can establish absence. Use the same Firefox
 * predicate on either side of a click, including text absent from numbered lines. */
enum presence { UNKNOWN_TEXT, PRESENT_TEXT, ABSENT_TEXT };

static bool page_text(double tab, const char *text, enum presence *state, char *why) {
	struct json result;
	if (!ask_with(&result, why, "text", text, "\"do\":\"has\",\"tab\":%.0f", tab)) {
		return false;
	}
	const struct json *has = json_get(&result, "has");
	*state = UNKNOWN_TEXT;
	if (json_true(has, false)) {
		*state = PRESENT_TEXT;
	} else if (!json_true(has, true) && !json_true(json_get(&result, "busy"), true) &&
			!json_true(json_get(&result, "incomplete"), true)) {
		*state = ABSENT_TEXT;
	}
	json_free(&result);
	return true;
}

static bool guarded(const char *what) {
	return strcmp(what, "appearsAfter") == 0 || strcmp(what, "addressAfter") == 0 || strcmp(what, "titleAfter") == 0;
}

/* Compare the whole value in Firefox, before it is shortened for display. */
static bool page_result(double tab, const struct json *expect, enum presence *state, char *why) {
	const char *what = words_of(expect, "what"), *text = words_of(expect, "text");
	if (strcmp(what, "addressAfter") != 0 && strcmp(what, "titleAfter") != 0) {
		return page_text(tab, text, state, why);
	}
	struct json result;
	if (!ask_with(&result, why, "text", text, "\"do\":\"matches\",\"tab\":%.0f,\"kind\":\"%s\"", tab,
			strcmp(what, "titleAfter") == 0 ? "title" : "address")) {
		return false;
	}
	const struct json *matches = json_get(&result, "matches");
	*state = json_true(matches, false) ? PRESENT_TEXT : json_true(matches, true) ? UNKNOWN_TEXT : ABSENT_TEXT;
	json_free(&result);
	return true;
}

static bool require_absent(double tab, const struct json *expect, char *why) {
	enum presence state;
	if (!page_result(tab, expect, &state, why)) {
		return false;
	}
	return state == ABSENT_TEXT || fail(why, "%s", state == PRESENT_TEXT ?
		"The expected result was already there. Nothing was done." :
		"Firefox could not confirm the result was absent. Nothing was done.");
}

/* One key of the owner's, as long as they take. */
static bool ask_owner(const char *what) {
	struct wait_yes question = {.next = questions, .number = ++asked};
	questions = &question;
	struct text line = {0};
	text_format(&line, "{\"event\":\"ask\",\"ask\":%u", question.number);
	line_string(&line, "talk", current->talk != NULL ? current->talk->name : "");
	text_format(&line, ",\"request\":%.0f", current->id);
	line_string(&line, "what", what);
	line_string(&line, "action", current->verb);
	if (current->window != 0) {
		text_format(&line, ",\"window\":%u", current->window);
	}
	if (current->tab >= 0) {
		text_format(&line, ",\"tab\":%.0f", current->tab);
	}
	text_put(&line, "}");
	app_say(&line);
	current->asking = true;
	while (!question.done && !hands_stopped() && !halted()) {
		wait_for(&question.done, 60000);
	}
	/* Those who began meanwhile come to their end first. */
	for (bool turn = false; !turn && !hands_stopped() && !halted();) {
		turn = true;
		for (const struct request *other = requests; other != NULL; other = other->next) {
			turn = turn && !(other->running && in_the_way(current, other));
		}
		if (!turn) {
			wait_above(&requests_done, requests_done, 1000);
		}
	}
	current->asking = false;
	struct wait_yes **at = &questions;
	while (*at != &question) {
		at = &(*at)->next;
	}
	*at = question.next;
	return question.yes && !halted() && !hands_stopped();
}

/* The owner takes a while to say yes, and a page may be another by then: whoever asks looks and judges again after
 * it, when `agreed_count` has grown. The same question passes then, and another one is asked. */
static bool allowed(enum verdict verdict, const char *words, char *why) {
	if (verdict == ASK) {
		char what[why_most + 2];
		snprintf(what, sizeof(what), "\n%s\n", words);
		if (current->agreed.data != NULL && strstr(current->agreed.data, what) != NULL) {
			return true;
		}
		snprintf(what, sizeof(what), "%s", words);
		if (!ask_owner(what)) {
			return fail(why, halted() || hands_stopped() ? "the owner pressed stop" : "the owner said no to: %s", what);
		}
		/* A previous submission can finish while the owner is deciding. */
		if (current->absent != NULL && !require_absent(current->tab, current->absent, why)) {
			return false;
		}
		text_format(&current->agreed, "\n%s\n", what);
		current->agreed_count++;
		return true;
	}
	return verdict == PASS || fail(why, "%s", words);
}

/* Whether a button may be pressed, by what the page says about it. */
static bool press_allowed(double tab, const struct json *place, char *why) {
	const struct press press = {
		.where = words_of(place, "address"), .name = words_of(place, "name"), .near = words_of(place, "near"), .to = words_of(place, "to"),
		.sum = words_of(place, "sum"),
		.wrote_to = json_true(json_get(place, "wrote"), false), .text = json_true(json_get(place, "text"), false),
		.password = json_true(json_get(place, "change"), false), .link = words_of(place, "link")[0] != '\0',
	};
	char words[why_most];
	enum verdict verdict = rules_press(rules_here(), &press, words, sizeof(words));
	if (!allowed(verdict, words, why) || rules_tap(rules_here(), press.where, press.name, words_of(place, "link"), why, why_most) != PASS) {
		return false;
	}
	struct pressed *kept = pressed_of(tab);
	if (kept == NULL) {
		kept = &pressed[pressed_next++ % pressed_kept];
	}
	pressed_drop(kept);
	*kept = (struct pressed){.tab = tab, .name = strdup(press.name), .near = strdup(press.near), .to = strdup(press.to),
		.wrote = press.wrote_to, .text = press.text, .change = press.password, .link = press.link, .agreed = verdict == ASK};
	return true;
}

/* A dialog of the page's own, which no add-on can read, is about what was pressed before. */
static bool dialog_allowed(struct row *row, const char *address, char *why) {
	struct pressed *before = pressed_of(row->tab);
	if (before == NULL || before->agreed) {
		return true;
	}
	const struct press press = {
		.where = address, .name = before->name, .near = before->near, .to = before->to, .wrote_to = before->wrote,
		.text = before->text, .password = before->change, .link = before->link, .dialog = true,
	};
	char words[why_most];
	return allowed(rules_press(rules_here(), &press, words, sizeof(words)), words, why);
}

/* Whether the page shows one now. */
static bool dialog_there(struct row *row) {
	struct json about;
	char ignored[why_most];
	bool there = row->stuck;
	if (!there && ask(&about, ignored, "\"do\":\"asks\",\"tab\":%.0f", row->tab)) {
		there = json_true(json_get(&about, "dialog"), false);
		json_free(&about);
	}
	return there;
}

static bool good(enum status status, char *why) {
	return status == DONE || fail(why, "%s", status_words(status));
}

/* Waits for a page or a window to come to rest after a step. */
static bool settle(struct row *row, bool quick, bool clicked, char *why) {
	if (row->tab < 0) {
		return good(hand_settle(row->window, rest_quiet, rest_first, rest_limit, &row->rest, &row->took), why);
	}
	struct json answer;
	if (!ask(&answer, why, "\"do\":\"rest\",\"tab\":%.0f,\"frame\":%.0f,\"quiet\":%d,\"first\":%d,\"limit\":%d,\"load\":%d",
			row->tab, row->frame, quick ? 30 : rest_quiet, quick ? 30 : rest_first, rest_limit, load_limit)) {
		return false;
	}
	static const char *const rests[] = {"quiet", "unchanged", "restless", "gone", "dialog"};
	const char *rest = words_of(&answer, "rest");
	if (strcmp(rest, "closed") == 0) {
		/* A page that lets no add-on in: what tw sees of its window has to do. */
		row->moved = row->moved || json_true(json_get(&answer, "moved"), false);
		json_free(&answer);
		return row->window == 0 || good(hand_settle(row->window, rest_quiet, rest_first, rest_limit, &row->rest, &row->took), why);
	}
	row->rest = "gone";
	for (size_t i = 0; i < LENGTH(rests); i++) {
		row->rest = strcmp(rest, rests[i]) == 0 ? rests[i] : row->rest;
	}
	row->took += (unsigned)get(&answer, "took", 0);
	bool moved = json_true(json_get(&answer, "moved"), false);
	row->moved = row->moved || moved;
	double file = get(&answer, "file", -1);
	if (file >= 0) {
		char words[why_most];
		snprintf(words, sizeof(words), "the page asks for a file: [\"file\", %.0f, its path] gives it one", file);
		note(&row->notes, words);
	}
	if (strcmp(row->rest, "restless") == 0 && json_true(json_get(&answer, "loading"), false)) {
		note(&row->notes, "the page is still loading: what is seen may be the one before it, or a part");
	}
	const struct json *heard = json_get(&answer, "heard");
	bool right = true;
	if (strcmp(row->rest, "dialog") == 0) {
		row->stuck = true;
		note(&row->notes, dialog_is(&answer));
	} else if (clicked && heard != NULL && heard->kind == JSON_STRING) {
		right = fail(why, "the click landed on %s instead", heard->string);
	} else if (clicked && (heard == NULL || heard->kind == JSON_NULL) && !moved && strcmp(row->rest, "unchanged") == 0) {
		row->unheard = true;
		right = fail(why, "the click was sent, but the page did not get it and nothing changed");
	}
	json_free(&answer);
	return right;
}

struct target {
	bool given, number;
	double n, x, y; /* of the view: 0 to 1000 */
};

static struct target target_of(const struct json *json) {
	struct target target = {0};
	if (json != NULL && json->kind == JSON_NUMBER) {
		target = (struct target){.given = true, .number = true, .n = json->number};
	} else if (json_count(json) == 2) {
		target = (struct target){.given = true, .x = json_number(json_at(json, 0), -1), .y = json_number(json_at(json, 1), -1)};
		target.given = target.x >= 0 && target.y >= 0 && target.x <= 1000 && target.y <= 1000;
	}
	return target;
}

/* The owner has the keyboard in this window: what they do there may come before what the agent does. */
static bool owner_in(uint32_t window) {
	struct window *windows;
	size_t count;
	bool is = false;
	windows_now(&windows, &count, NULL);
	for (size_t i = 0; i < count; i++) {
		is = is || (windows[i].id == window && windows[i].focused);
	}
	windows_free(windows, count);
	return is;
}

static const char no_picture[] = "view %u has no picture, so no place in it is known: name a number of its list, look with \"show\": \"picture\", or "
	"name the view in whose picture you saw that place";

/* Where a target of a page is, in the pixels of its window, once it is in front and in
 * view. `place` is what the page says about it, to be freed when this is true. */
static bool page_place(struct row *row, struct target target, struct json *place, double *x, double *y, char *why) {
	struct held *held = NULL;
	if (!target.number && !row->view.pictured) {
		return fail(why, no_picture, row->view.number);
	}
	for (int round = 0; round < 2; round++) {
		if (target.number) {
			if (!ask(place, why, "\"do\":\"where\",\"tab\":%.0f,\"n\":%.0f", row->tab, target.n)) {
				return false;
			}
		} else {
			/* A place in a picture is only good while the page is where it was. */
			struct json now;
			if (!ask(&now, why, "\"do\":\"look\",\"tab\":%.0f,\"show\":\"none\"", row->tab)) {
				return false;
			}
			const struct json *scroll = json_get(&now, "scroll");
			bool same = fabs(json_number(json_at(scroll, 0), 0) - row->view.scroll[0]) < 2 &&
				fabs(json_number(json_at(scroll, 1), 0) - row->view.scroll[1]) < 2;
			double across = get(&now, "width", 0), down = get(&now, "height", 0);
			json_free(&now);
			if (!same) {
				return fail(why, "the page has been scrolled since view %u: look again", row->view.number);
			}
			if (!ask(place, why, "\"do\":\"where\",\"tab\":%.0f,\"since\":%.0f,\"x\":%.2f,\"y\":%.2f", row->tab, row->view.at,
					(row->view.x + target.x * row->view.width / 1000) * across / 1000,
					(row->view.y + target.y * row->view.height / 1000) * down / 1000)) {
				return false;
			}
		}
		row->frame = get(place, "inFrame", 0);
		row->window = page_window(get(place, "window", -1));
		if (json_true(json_get(place, "active"), false)) {
			break;
		}
		json_free(place);
		row->fronted = true;
		struct json front;
		/* The owner may be typing in another tab of that window: the rest of it would land in this one. */
		if (round == 0 && owner_in(row->window) && !good(hand_still(row->window), why)) {
			return false;
		}
		if (round > 0 || !ask(&front, why, "\"do\":\"front\",\"tab\":%.0f", row->tab)) {
			return round > 0 ? fail(why, "the tab does not come to the front of its window") : false;
		}
		json_free(&front);
		/* It is drawn before it can be hit. */
		const char *rest;
		unsigned took;
		hand_settle(row->window, rest_quiet, rest_first, 1500, &rest, &took);
	}
	held = row->window != 0 ? hold(row->window) : NULL;
	if (held == NULL || !in_window(held, place, x, y)) {
		json_free(place);
		return fail(why, held == NULL ? "a real click cannot be had: tw does not show the window of this tab" :
			"a real click cannot be had: that place is outside its window");
	}
	return true;
}

/* Where the agent has scrolled: a picture of before shows other things at its places. */
static struct { uint32_t window; unsigned when; } scrolled[32];
static unsigned scrolled_next;

static bool not_scrolled(const struct row *row, char *why) {
	for (size_t i = 0; i < LENGTH(scrolled); i++) {
		if (scrolled[i].window == row->window && scrolled[i].when > row->view.made) {
			return fail(why, "the window was scrolled since view %u: look again", row->view.number);
		}
	}
	return true;
}

static bool window_place(struct row *row, struct target target, double *x, double *y, char *why) {
	if (!target.given || target.number) {
		return fail(why, "in this window a target is [x, y] in 0 to 1000 of the picture");
	}
	struct held *held = hold(row->window);
	if (held == NULL) {
		return fail(why, "%s", status_words(GONE));
	}
	if (!row->view.pictured) {
		return fail(why, no_picture, row->view.number);
	}
	if (held->width != row->view.whole_width || held->height != row->view.whole_height) {
		return fail(why, "the window has another size than in view %u: look again", row->view.number);
	}
	*x = row->view.x + fmin(target.x * row->view.width / 1000, row->view.width - 1);
	*y = row->view.y + fmin(target.y * row->view.height / 1000, row->view.height - 1);
	return true;
}

static const char owner_words[] = "the owner is at work in that window of Firefox and keeps another tab in front; try again";

/* The same as page_place(), but for something that is done there: the tab is in front, seen when the owner had been still for a
 * moment, and tw sends nothing of what follows once they have done something in that window. Theirs goes first, may turn to
 * another tab, and what comes next here would land in that. */
static bool place_ready(struct row *row, struct target target, struct json *place, double *x, double *y, char *why) {
	for (int tries = 0; tries < 8; tries++) {
		uint32_t window = row->window;
		row->fronted = false;
		if ((window != 0 && !good(hand_guard(window), why)) || !page_place(row, target, place, x, y, why)) {
			return false;
		}
		if (row->window == window && !row->fronted) {
			return true;
		}
		json_free(place);
	}
	return fail(why, "%s", owner_words);
}

/* The same for keys, which go to whatever has the cursor. */
static bool in_front(struct row *row, char *why) {
	for (int tries = 0; tries < 8 && row->tab >= 0; tries++) {
		uint32_t window = row->window;
		struct json about;
		if ((window != 0 && !good(hand_guard(window), why)) || !ask(&about, why, "\"do\":\"about\",\"tab\":%.0f", row->tab)) {
			return false;
		}
		bool active = json_true(json_get(&about, "active"), false);
		row->window = page_window(get(&about, "window", -1));
		json_free(&about);
		if (row->window == 0) {
			return fail(why, "tw does not show the window of this tab");
		}
		if (active && row->window == window) {
			return true;
		}
		if (!active) {
			const char *rest;
			unsigned took;
			if ((owner_in(row->window) && !good(hand_still(row->window), why)) || !ask(&about, why, "\"do\":\"front\",\"tab\":%.0f", row->tab)) {
				return false;
			}
			json_free(&about);
			hand_settle(row->window, rest_quiet, rest_first, 1500, &rest, &took);
		}
	}
	return row->tab < 0 || fail(why, "%s", owner_words);
}

enum { came_most = 5 }; /* so often something is tried again before which the owner came */

static bool key(struct row *row, const char *name, char *why) {
	enum status status = CAME;
	for (int tries = 0; status == CAME && tries < came_most; tries++) {
		if (!in_front(row, why)) {
			return false;
		}
		status = hand_key(row->window, name);
	}
	return good(status, why);
}

/* --- What is written, and where ---------------------------------------------------------------- */

static struct typed *typed_in(uint32_t window) {
	for (size_t i = 0; i < typed_kept; i++) {
		if (typed[i].window == window) {
			return &typed[i];
		}
	}
	struct typed *one = &typed[typed_next++ % typed_kept];
	shell_line_clear(&one->line);
	*one = (struct typed){.window = window};
	return one;
}

/* The command that stands in a terminal, all of it. */
static bool line_allowed(struct typed *line, char *why) {
	char words[why_most];
	if (line->checked || line->line.text.length == 0) {
		return true;
	}
	char *command = strdup(line->line.text.data);
	bool fine = command != NULL && allowed(rules_outside(rules_here(), command, false, words, sizeof(words)), words, why) &&
		allowed(rules_command(rules_here(), command, words, sizeof(words)), words, why);
	line->checked = fine && line->line.text.data != NULL && strcmp(line->line.text.data, command) == 0;
	free(command);
	return fine;
}

/* `place`: what the page says about where it goes, NULL in a window. */
static bool write_allowed(struct row *row, const struct json *place, const char *text, char *why) {
	if (row->tab < 0 && row->terminal) {
		struct typed *line = typed_in(row->window);
		struct shell_line before = {.at = line->line.at};
		text_put(&before.text, line->line.text.data != NULL ? line->line.text.data : "");
		shell_line_write(&line->line, text);
		line->checked = false;
		bool fine = line_allowed(line, why);
		if (fine || line->window != row->window) {
			text_clear(&before.text);
			return fine;
		}
		/* It is not written. */
		text_clear(&line->line.text);
		line->line.text = before.text;
		line->line.at = before.at;
		return false;
	}
	if (row->tab < 0) {
		return rules_write(rules_here(), row->where, false, text, why, why_most) == PASS;
	}
	rules_site(words_of(place, "address"), row->judged, sizeof(row->judged));
	return rules_write(rules_here(), words_of(place, "address"), json_true(json_get(place, "password"), false), text, why, why_most) == PASS;
}

/* Just before the keys go out: a page can give the cursor to a frame of somebody else's after its text was judged. */
static bool same_place(struct row *row, char *why) {
	struct json focus;
	char site[256];
	if (row->tab < 0) {
		return true;
	}
	if (!ask(&focus, why, "\"do\":\"focus\",\"tab\":%.0f", row->tab)) {
		return false;
	}
	rules_site(words_of(&focus, "address"), site, sizeof(site));
	json_free(&focus);
	return strcmp(site, row->judged) == 0 || fail(why, "not written: the page gave the cursor to a frame of %s, and the text was for %s",
		site[0] != '\0' ? site : "nobody", row->judged[0] != '\0' ? row->judged : "another");
}

/* The tab is in front and the cursor where it was judged. The tab is looked at last, as nothing may come between that and the
 * keys, and both again if that took a while. */
static bool ready_to_type(struct row *row, char *why) {
	for (int tries = 0; tries < 8; tries++) {
		if (!same_place(row, why)) {
			return false;
		}
		long long began = now_ms();
		if (!in_front(row, why)) {
			return false;
		}
		if (now_ms() - began <= 50) {
			return true;
		}
	}
	return fail(why, "%s", owner_words);
}

/* Whether a word is an address as people type one, and no part of a program. */
static bool is_typed_address(const char *word, size_t length) {
	if (length > 8 && (strncasecmp(word, "http://", 7) == 0 || strncasecmp(word, "https://", 8) == 0)) {
		return true;
	}
	size_t host = strspn(word, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.:");
	for (size_t i = host; i < length; i++) {
		if (strchr("'\"`([.,;", word[i]) != NULL) {
			return false;
		}
	}
	return host > 0 && host < length && word[host] == '/';
}

/* A line for Firefox's console, which can send what a page says without having it in it: something is called or set, and
 * a part of something or a text is spoken of. A search has seldom both. */
static bool is_program(const char *text) {
	bool does = false, names = false;
	for (const char *s = text; *s != '\0'; s++) {
		size_t length = strcspn(s, " \t\n");
		if ((s == text || strchr(" \t\n", s[-1]) != NULL) && length > 0 && is_typed_address(s, length)) {
			s += length - 1;
			continue;
		}
		does = does || strchr("=(`", *s) != NULL;
		names = names || strchr("[`", *s) != NULL || (*s == '.' && s > text && (isalpha((unsigned char)s[1]) || strchr("_$", s[1]) != NULL) &&
			s[1] != '\0' && (isalnum((unsigned char)s[-1]) || strchr("_$)]", s[-1]) != NULL)) ||
			(strchr("'\"/", *s) != NULL && s > text && strchr("=(+", s[-1]) != NULL);
	}
	return does && names;
}

/* The page does not have the focus: it may be the line for addresses that is written into, a letter at a time too. An
 * address is looked for in all that came since the last Return and in each word of it. Keys that go about in the line or
 * take something away change nothing here: what they really did is not known. */
static bool bar_allowed(struct row *row, const char *text, bool inside, char *why) {
	struct typed *stands = typed_in(row->window);
	struct text *line = &stands->line.text;
	size_t before = line->length, from = stands->from < before ? stands->from : before;
	text_put(line, text);
	char *all = line->data != NULL ? strdup(line->data) : NULL;
	bool script = all != NULL && (strcasestr(all, "javascript:") != NULL || strcasestr(all, "data:text") != NULL);
	script = script || (inside && all != NULL && is_program(all + from));
	bool fine = script ? fail(why, "no script is written there: only an address or a search, for which there is \"go\"") : all != NULL && rules_go(rules_here(), all, why, why_most) == PASS;
	char *rest = all;
	for (char *word; fine && (word = strtok_r(rest, " \t\n", &rest)) != NULL;) {
		fine = strpbrk(word, "./:?#") == NULL || rules_go(rules_here(), word, why, why_most) == PASS;
		/* "view-source:https://...", "x:y@evil.example/". */
		for (const char *s = word; fine && (s = strchr(s, ':')) != NULL;) {
			fine = rules_go(rules_here(), ++s, why, why_most) == PASS;
		}
	}
	free(all);
	if (!fine && line->length > before) {
		/* It is not written. */
		line->length = before;
		line->data[before] = '\0';
	}
	return fine;
}

/* What has the cursor in the page. It may be Firefox's own line for addresses, of which no page knows:
 * then the text has to be good for both. */
static bool focus_allowed(struct row *row, const char *text, char *why) {
	struct json focus;
	if (row->tab < 0) {
		return write_allowed(row, NULL, text, why);
	}
	if (!ask(&focus, why, "\"do\":\"focus\",\"tab\":%.0f", row->tab)) {
		return false;
	}
	bool fine = write_allowed(row, &focus, text, why) && (json_true(json_get(&focus, "page"), false) ||
		bar_allowed(row, text, json_true(json_get(&focus, "inside"), false), why));
	json_free(&focus);
	return fine;
}

/* Remembers where something was copied, after whatever may have done it. */
static void copy_note(struct row *row) {
	if (hands_copies() == clip_from.copies || hands_clip_owner(false) != work_writer() ||
			hands_copy_window() != row->window) {
		return;
	}
	unsigned copies = hands_copies();
	clip_from.copies = copies;
	free(clip_from.where);
	clip_from.where = NULL;
	clip_from.privacy = PRIVATE;
	struct json focus;
	char ignored[why_most];
	if (row->tab >= 0 && ask(&focus, ignored, "\"do\":\"focus\",\"tab\":%.0f", row->tab)) {
		if (copies != hands_copies()) {
			json_free(&focus);
			return;
		}
		const struct page *page = page_of(row->tab);
		free(clip_from.where);
		clip_from.where = strdup(words_of(&focus, "address"));
		clip_from.privacy = page != NULL && clip_from.where != NULL && strcmp(page->address, clip_from.where) == 0 ? page->privacy :
			rules_privacy(words_of(&focus, "address"), false, false, true);
		json_free(&focus);
	} else if (row->tab < 0) {
		clip_from.where = strdup(row->where);
	}
}

/* Whatever the agent would paste now is written like any other text. */
static bool paste_allowed(struct row *row, char *why) {
	copy_note(row);
	struct clip clip = hands_clip();
	if (clip.data == NULL) {
		return true;
	}
	if (hands_clip_owner(clip.given) != work_writer() || (!clip.given && hands_copies() != clip_from.copies)) {
		return fail(why, "the agent clipboard changed in another conversation: copy again");
	}
	/* Another thread may copy something while this one waits. */
	unsigned version = hands_clip_version();
	enum privacy privacy = clip_from.privacy;
	char *text = strdup(clip.data), *from = strdup(clip_from.where != NULL ? clip_from.where : "window:");
	bool fine = text != NULL && from != NULL;
	if (fine && clip.text) {
		if (!clip.given) {
			rules_read(rules_here(), from, privacy, text);
		}
		fine = focus_allowed(row, text, why);
	} else if (fine) {
		/* A picture, or more than is looked through. */
		struct json focus = {0};
		char words[why_most], there[256], here[256];
		if (row->tab >= 0 && !ask(&focus, why, "\"do\":\"focus\",\"tab\":%.0f", row->tab)) {
			free(text);
			free(from);
			return false;
		}
		const char *where = row->tab >= 0 ? words_of(&focus, "address") : row->where;
		rules_site(where, here, sizeof(here));
		snprintf(row->judged, sizeof(row->judged), "%s", here);
		rules_site(from, there, sizeof(there));
		fine = strcmp(here, there) == 0 || privacy == OPEN || (row->tab < 0 && !row->terminal) ||
			allowed(rules_file(rules_here(), where, "that was copied", NULL, words, sizeof(words)), words, why);
		json_free(&focus);
	}
	free(text);
	free(from);
	return fine && (version == hands_clip_version() || fail(why, "the agent clipboard changed: copy again"));
}

/* A menu is open, in which "Paste" may be what is chosen. */
static bool menu_open(uint32_t window) {
	const struct held *held = window != 0 ? hold(window) : NULL;
	return held != NULL && held->menus > 0;
}

/* What the page has at a place of its window; false if it has nothing there or does not
 * answer, with `why` if it is no longer what the picture had. */
static bool page_under(struct row *row, double x, double y, struct json *place, char *why) {
	struct json now;
	char ignored[why_most];
	why[0] = '\0';
	*place = (struct json){0};
	if (!ask(&now, ignored, "\"do\":\"look\",\"tab\":%.0f,\"show\":\"none\"", row->tab)) {
		return false;
	}
	struct held *held = hold(row->window);
	bool there = false;
	if (held != NULL) {
		double scale = scale_of(held, &now), ratio = get(&now, "ratio", 1);
		x = ((x + shadow_of(held->width, scale, &now, "outerWidth")) * scale - get(&now, "left", 0)) / ratio;
		y = ((y + shadow_of(held->height, scale, &now, "outerHeight")) * scale - get(&now, "top", 0)) / ratio;
		there = x >= 0 && y >= 0 && x < get(&now, "width", 0) && y < get(&now, "height", 0) &&
			ask(place, why, "\"do\":\"where\",\"tab\":%.0f,\"since\":%.0f,\"x\":%.2f,\"y\":%.2f", row->tab,
				menu_open(row->window) ? 0 : row->view.at, x, y);
	}
	json_free(&now);
	return there;
}

/* Where a target is that something is dragged from or to, or scrolled at: of the page, or in a picture of all of Firefox. In that
 * `place` stays empty where the page has nothing. */
static bool either_place(struct row *row, struct target target, struct json *place, double *x, double *y, char *why) {
	if (target.number || row->view.whole_width == 0) {
		return page_place(row, target, place, x, y, why);
	}
	return window_place(row, target, x, y, why) && not_scrolled(row, why) && in_front(row, why) &&
		(page_under(row, *x, *y, place, why) || why[0] == '\0' || menu_open(row->window));
}

static void scrolled_now(const struct row *row) {
	scrolled[scrolled_next].window = row->window;
	scrolled[scrolled_next].when = ++moments;
	scrolled_next = (scrolled_next + 1) % LENGTH(scrolled);
}

static bool click(struct row *row, struct target target, uint32_t button, unsigned count, bool quick, char *why) {
	double x, y;
	unsigned agreed = current->agreed_count;
	if (row->tab < 0) {
		if (target.number && row->view.native != NULL) {
			if (button != left_button || count != 1 || target.n < 1 || target.n > UINT_MAX || trunc(target.n) != target.n) {
				return fail(why, "an accessibility reference supports a single click");
			}
			struct surface_observation identity;
			char *title, where[300];
			if (!not_scrolled(row, why) || !good(hand_guard(row->window), why) ||
					!native_window(row->window, &identity, &title, where, why)) {
				return false;
			}
			bool found = native_place(row->window, title, &identity, row->view.native, (unsigned)target.n, &x, &y, why);
			free(title);
			return found && good(hand_click(row->window, x, y, button, count, 0), why) && settle(row, quick, false, why);
		}
		bool may = window_place(row, target, &x, &y, why) && not_scrolled(row, why) && (count == 0 || !menu_open(row->window) || paste_allowed(row, why));
		return may && good(hand_click(row->window, x, y, button, count, 0), why) && settle(row, quick, false, why);
	}
	struct json place;
	if (!target.number && row->view.whole_width > 0) {
		/* In a picture of all of Firefox, a menu or a dialog of its own among it. What lies
		 * under that place in the page is asked for all the same. */
		if (!window_place(row, target, &x, &y, why) || !not_scrolled(row, why) || (count > 0 && !in_front(row, why))) {
			return false;
		}
		bool may = true;
		if (count > 0 && dialog_there(row)) {
			struct json about;
			may = ask(&about, why, "\"do\":\"about\",\"tab\":%.0f", row->tab) && dialog_allowed(row, words_of(&about, "address"), why);
			json_free(&about);
		} else if (count > 0) {
			bool under = page_under(row, x, y, &place, why);
			may = (under || why[0] == '\0' || menu_open(row->window)) && (button != left_button || !under || press_allowed(row->tab, &place, why)) &&
				(!menu_open(row->window) || paste_allowed(row, why));
			json_free(&place);
		}
		if (may && current->agreed_count != agreed) {
			return click(row, target, button, count, quick, why);
		}
		return may && good(hand_click(row->window, x, y, button, count, 0), why) && settle(row, quick, false, why);
	}
	const struct pressed *before = pressed_of(row->tab);
	bool dialog = count > 0 && (row->stuck || (before != NULL && before->dialog)) && dialog_there(row);
	if (!(count > 0 ? place_ready : page_place)(row, target, &place, &x, &y, why)) {
		return false;
	}
	long long began = now_ms();
	bool fine = (!dialog || dialog_allowed(row, words_of(&place, "address"), why)) &&
		(count == 0 || button != left_button || press_allowed(row->tab, &place, why)) &&
		(count == 0 || !menu_open(row->window) || paste_allowed(row, why));
	json_free(&place);
	if (fine && current->agreed_count != agreed) {
		return click(row, target, button, count, quick, why);
	}
	/* The page may have moved or a tab of the owner's come to the front meanwhile: looked at again. */
	if (fine && now_ms() - began > 20) {
		fine = place_ready(row, target, &place, &x, &y, why);
		if (fine) {
			json_free(&place);
		}
	}
	/* Firefox takes no clicks for a page it has only just drawn, and one that closes a
	 * list of its own is not handed on. If the page has heard nothing it is safe to try again. */
	for (int tries = 0, came = 0; fine; tries++) {
		row->unheard = false;
		/* The pointer comes first, and the page says what it is over: only then something is pressed. */
		if (count > 0 && target.number && tries == 0 && good(hand_click(row->window, x, y, button, 0, 0), why)) {
			struct json under;
			char ignored[why_most];
			if (ask(&under, ignored, "\"do\":\"under\",\"tab\":%.0f,\"frame\":%.0f", row->tab, row->frame)) {
				const char *other = json_string(json_get(&under, "under"), NULL);
				fine = other == NULL || fail(why, "nothing was pressed: %s lies over %.0f now", other, target.n);
				json_free(&under);
				if (!fine) {
					return false;
				}
			}
		}
		enum status status = hand_click(row->window, x, y, button, count, 0);
		if (status == CAME && came++ < came_most) {
			fine = place_ready(row, target, &place, &x, &y, why);
			if (fine) {
				json_free(&place);
			}
			tries--;
			continue;
		}
		if (good(status, why) && settle(row, quick, count > 0 && target.number, why)) {
			return true;
		}
		/* Something of Firefox's own lies over it, such as the list of downloads that opens by itself. */
		if (row->unheard && target.number && menu_open(row->window) && good(hand_key(row->window, "Escape"), why)) {
			const char *rest;
			unsigned took;
			hand_settle(row->window, rest_quiet, rest_first, 1000, &rest, &took);
		}
		fine = row->unheard && tries < 2 && place_ready(row, target, &place, &x, &y, why);
		if (fine) {
			json_free(&place);
		}
	}
	return false;
}

/* Text for whatever has the cursor: with more than one line as something to paste, for
 * in many an editor the key Return sends what is there. */
static bool type_text(struct row *row, const char *text, char *why) {
	if (strchr(text, '\n') != NULL && row->tab >= 0) {
		enum status status = CAME;
		for (int tries = 0; status == CAME && tries < came_most; tries++) {
			if (!ready_to_type(row, why)) {
				return false;
			}
			status = hand_paste(row->window, text);
		}
		return good(status, why);
	}
	int came = 0;
	/* So much at a time as goes in one message to tw: the owner may turn to another tab meanwhile. */
	while (*text != '\0') {
		char piece[2000];
		size_t length = strnlen(text, sizeof(piece) - 1);
		while (text[length] != '\0' && ((unsigned char)text[length] & 0xc0) == 0x80) {
			length--;
		}
		snprintf(piece, sizeof(piece), "%.*s", (int)length, text);
		if (!ready_to_type(row, why)) {
			return false;
		}
		enum status status = hand_text(row->window, piece);
		if (status == CAME && came++ < came_most) {
			continue;
		}
		/* An X11 program that has no keys for some of the letters takes them from the clipboard. */
		if (!good(status == FAILED ? hand_paste(row->window, piece) : status, why)) {
			return false;
		}
		text += length;
	}
	if (row->terminal) {
		/* What stands behind the last newline is not run yet. */
		struct typed *line = typed_in(row->window);
		const char *last = line->line.text.data != NULL ? strrchr(line->line.text.data, '\n') : NULL;
		if (last != NULL) {
			char *rest = strdup(last + 1);
			line->line.at = line->line.text.length;
			shell_line_run(&line->line);
			if (line->line.text.length == 0) {
				shell_line_write(&line->line, rest != NULL ? rest : "");
			}
			free(rest);
		}
	}
	return true;
}

/* The address and the kind of the field that a number stands for, or of the page without one. */
static bool field_ask(struct row *row, struct target target, struct json *about, char *why) {
	return target.number ? ask(about, why, "\"do\":\"what\",\"tab\":%.0f,\"n\":%.0f", row->tab, target.n) :
		ask(about, why, "\"do\":\"about\",\"tab\":%.0f", row->tab);
}

/* --- Sliders and spin buttons that a page has made itself */

/* There is no telling which keys one listens to, how far a key takes it, or whether it is
 * the bar or the handle that hears the mouse: tried, and what it says after decides. */
struct dial {
	double now, min, max;
	double step; /* what one key does; 0: not known */
	bool spin, typed, cursor, bounded;
	char words[200];
	long long until;
};

static bool dial_ask(struct row *row, struct target target, bool focus, struct dial *dial, char *why) {
	struct json answer;
	if (!ask(&answer, why, "\"do\":\"dial\",\"tab\":%.0f,\"n\":%.0f,\"focus\":%s", row->tab, target.n, focus ? "true" : "false")) {
		return false;
	}
	dial->now = get(&answer, "now", NAN);
	dial->min = get(&answer, "min", NAN);
	dial->max = get(&answer, "max", NAN);
	dial->bounded = dial->max > dial->min;
	dial->spin = json_true(json_get(&answer, "spin"), false);
	dial->typed = json_true(json_get(&answer, "typed"), false);
	dial->cursor = json_true(json_get(&answer, "cursor"), false);
	snprintf(dial->words, sizeof(dial->words), "%s", words_of(&answer, "words"));
	json_free(&answer);
	return true;
}

static bool dial_there(const struct dial *dial, double to) {
	return fabs(dial->now - to) <= 1e-6 * fmax(1, fabs(to));
}

/* What it says once the page has had time to follow. */
static bool dial_read(struct row *row, struct target target, struct dial *dial, char *why) {
	double before = dial->now;
	if (!settle(row, true, false, why) || !dial_ask(row, target, false, dial, why)) {
		return false;
	}
	for (int round = 0; round < 3 && dial->now == before; round++) {
		wait_for(NULL, 50);
		if (!dial_ask(row, target, false, dial, why)) {
			return false;
		}
	}
	return true;
}

static bool dial_keys(struct row *row, struct target target, double to, struct dial *dial, bool far, char *why) {
	static const char *const pairs[2][2] = {{"Right", "Left"}, {"Up", "Down"}};
	for (int pair = dial->spin ? 1 : 0, tried = 0; tried < 2; tried++, pair = !pair) {
		bool up = to > dial->now;
		int times = 1;
		for (int round = 0; round < 40 && !dial_there(dial, to) && now_ms() < dial->until && !hands_stopped(); round++) {
			double before = dial->now;
			for (int i = 0; i < times; i++) {
				if (!key(row, pairs[pair][up ? 0 : 1], why)) {
					return false;
				}
			}
			if (!dial_read(row, target, dial, why)) {
				return false;
			}
			double went = dial->now - before;
			if (went == 0 || isnan(went)) {
				break; /* it does not hear this key, or that is its end */
			}
			dial->step = fabs(went) / times;
			/* On a page from right to left the keys may be the other way round. */
			up = (to > dial->now) == ((went > 0) == up);
			double left = fabs(dial->now - to) / dial->step;
			if (left <= 0.5 || (left > 60 && far)) {
				return true; /* no nearer by keys, or nearer by the mouse first */
			}
			times = (int)fmin(fmax(1, floor(left + 0.01)), 50);
		}
		if (dial->step != 0) {
			return true;
		}
	}
	return true;
}

static bool dial_place(struct row *row, struct target target, double aim, double *x, double *y, char *why) {
	struct json place;
	if (!ask(&place, why, "\"do\":\"where\",\"tab\":%.0f,\"n\":%.0f,\"aim\":%.9g", row->tab, target.n, aim)) {
		return false;
	}
	struct held *held = hold(row->window);
	bool fine = held != NULL && in_window(held, &place, x, y);
	json_free(&place);
	return fine || fail(why, "%s is not all in view", "its bar");
}

/* A click on the bar, and if that does nothing the handle dragged there; both again, each
 * time by how far it was off. */
static bool dial_mouse(struct row *row, struct target target, double to, struct dial *dial, char *why) {
	double range = dial->max - dial->min, aim = (to - dial->min) / range, x, y, from_x, from_y;
	bool drag = false;
	for (int round = 0; round < 6 && !dial_there(dial, to) && now_ms() < dial->until && !hands_stopped(); round++) {
		double before = dial->now;
		if (!in_front(row, why) || !dial_place(row, target, aim, &x, &y, why) || (drag && !dial_place(row, target, -1, &from_x, &from_y, why)) ||
				!good(drag ? hand_drag(row->window, from_x, from_y, x, y) : hand_click(row->window, x, y, left_button, 1, 0), why) ||
				!dial_read(row, target, dial, why)) {
			return false;
		}
		if (dial->now == before) {
			if (drag) {
				return true;
			}
			drag = true;
			continue;
		}
		if (round > 0 && fabs(dial->now - to) >= fabs(before - to) && fabs(before - to) < range / 20) {
			return true;
		}
		aim = fmin(1, fmax(0, aim + (to - dial->now) / range));
	}
	return true;
}

static bool dial_step(struct row *row, struct target target, double to, char *why) {
	struct json place;
	struct dial dial = {.until = now_ms() + dial_limit};
	double x, y;
	/* In front and in view, and not under something else. */
	if (!place_ready(row, target, &place, &x, &y, why)) {
		return false;
	}
	json_free(&place);
	if (!dial_ask(row, target, true, &dial, why)) {
		return false;
	}
	if (isnan(dial.now)) {
		return fail(why, "%s does not say what it is set to: use keys or drag it, and look at a picture", dial.words);
	}
	double began = dial.now;
	if (!dial_there(&dial, to) && !dial.cursor && (dial.spin || !dial.bounded) &&
			(!click(row, target, left_button, 1, true, why) || !dial_ask(row, target, true, &dial, why))) {
		return false;
	}
	if (!dial_there(&dial, to) && dial.typed && dial.cursor) {
		char number[40];
		snprintf(number, sizeof(number), "%.10g", to);
		if (!type_text(row, number, why) || !dial_read(row, target, &dial, why)) {
			return false;
		}
	}
	bool bar = !dial.spin && dial.bounded;
	if (dial.cursor && !dial_keys(row, target, to, &dial, bar, why)) {
		return false;
	}
	bool near = dial.step > 0 && fabs(dial.now - to) <= dial.step / 2;
	if (bar && !near && !dial_there(&dial, to)) {
		/* The mouse is tried when it can be had: the keys may have done some of it. */
		char no_mouse[why_most];
		dial_mouse(row, target, to, &dial, no_mouse);
		if (!dial_there(&dial, to) && (!dial_ask(row, target, true, &dial, why) ||
				(dial.cursor && !dial_keys(row, target, to, &dial, false, why)))) {
			return false;
		}
	}
	if (hands_stopped()) {
		return fail(why, "%s", status_words(STOPPED));
	}
	if (dial_there(&dial, to)) {
		return true;
	}
	double off = fabs(dial.now - to);
	if (off <= fmax(dial.step, bar ? (dial.max - dial.min) / 50 : 0)) {
		char words[why_most];
		snprintf(words, sizeof(words), "%.0f now says %.10g: it takes nothing nearer to %.10g", target.n, dial.now, to);
		note(&row->notes, words);
		return true;
	}
	return dial.now == began ? fail(why, "%s stays at %.10g: neither the arrow keys nor the mouse move it", dial.words, dial.now) :
		fail(why, "%s got no nearer to %.10g than %.10g, by keys and by the mouse", dial.words, to, dial.now);
}

static bool write_step(struct row *row, struct target target, const char *text, bool add, char *why) {
	struct json answer, about = {0};
	if (row->tab >= 0 && target.number) {
		/* A field is set where it is, without the cursor and without the tab in front. */
		if (!field_ask(row, target, &about, why)) {
			return false;
		}
		bool fine = write_allowed(row, &about, text, why);
		json_free(&about);
		if (!fine || !ask_with(&answer, why, "text", text, "\"do\":\"set\",\"tab\":%.0f,\"n\":%.0f,\"add\":%s", row->tab,
				target.n, add ? "true" : "false")) {
			return false;
		}
		bool editor = json_true(json_get(&answer, "editor"), false), dial = json_true(json_get(&answer, "dial"), false);
		double to = get(&answer, "to", 0);
		note(&row->notes, words_of(&answer, "note"));
		json_free(&answer);
		if (dial) {
			return dial_step(row, target, to, why);
		}
		if (!editor) {
			if (!settle(row, true, false, why)) {
				return false;
			}
			if (row->moved || row->stuck) {
				return true;
			}
			/* A page may take it back, and may only keep what was left. */
			row->wrote = true;
			char other[why_most];
			fine = ask(&answer, other, "\"do\":\"kept\",\"tab\":%.0f,\"n\":%.0f", row->tab, target.n);
			json_free(&answer);
			return (fine || strstr(other, "did not keep") == NULL || fail(why, "%s", other)) && settle(row, true, false, why);
		}
		if (!click(row, target, left_button, 1, true, why) ||
				!key(row, add ? "ctrl+End" : "ctrl+a", why) ||
				(!add && text[0] == '\0' && !key(row, "BackSpace", why)) || !type_text(row, text, why) ||
				!settle(row, true, false, why)) {
			return false;
		}
		/* An editor may refuse without a word: what it holds now decides. */
		if (!ask_with(&answer, why, "text", text, "\"do\":\"reads\",\"tab\":%.0f,\"n\":%.0f", row->tab, target.n)) {
			return row->moved;
		}
		const struct json *reads = json_get(&answer, "reads");
		fine = json_true(reads, false) || fail(why, "the editor did not keep it: it says \"%s\"", json_string(reads, ""));
		json_free(&answer);
		return fine;
	}
	if (row->tab >= 0) {
		/* By its place: a drawn page, or a part of Firefox itself. */
		if (target.given && !click(row, target, left_button, 1, true, why)) {
			return false;
		}
		if (!focus_allowed(row, text, why)) {
			return false;
		}
	} else {
		if (row->terminal && !add) {
			/* It takes the place of what stands there. */
			struct typed *line = typed_in(row->window);
			shell_line_key(&line->line, "ctrl+e");
			shell_line_key(&line->line, "ctrl+u");
		}
		if (!write_allowed(row, NULL, text, why) || (target.given && !click(row, target, left_button, 1, true, why))) {
			return false;
		}
	}
	if (!add && row->terminal) {
		/* What a shell clears its line with. */
		return good(hand_key(row->window, "ctrl+e"), why) && good(hand_key(row->window, "ctrl+u"), why) &&
			type_text(row, text, why) && settle(row, true, false, why);
	}
	return (add || key(row, "ctrl+a", why)) &&
		(add || text[0] != '\0' || key(row, "BackSpace", why)) && type_text(row, text, why) &&
		settle(row, true, false, why);
}

static bool pick_step(struct row *row, struct target target, const char *option, char *why) {
	struct json answer;
	size_t digits = 0;
	for (const char *s = option; *s != '\0'; s++) {
		digits += isdigit((unsigned char)*s) != 0;
	}
	/* A list can have an entry for each digit, or for each number there is. */
	if (!field_ask(row, target, &answer, why)) {
		return false;
	}
	bool fine = rules_tap(rules_here(), words_of(&answer, "address"), option, "", why, why_most) == PASS &&
		(digits < 4 || write_allowed(row, &answer, option, why));
	json_free(&answer);
	if (!fine) {
		return false;
	}
	if (!ask_with(&answer, why, "option", option, "\"do\":\"choose\",\"tab\":%.0f,\"n\":%.0f", row->tab, target.n)) {
		return false;
	}
	bool open = json_true(json_get(&answer, "open"), false), field = json_true(json_get(&answer, "field"), false);
	bool expanded = json_true(json_get(&answer, "expanded"), false);
	json_free(&answer);
	if (!open) {
		return settle(row, true, false, why);
	}
	/* A list that the page draws: opened, and the entry clicked. */
	if (!expanded && !click(row, target, left_button, 1, false, why)) {
		return false;
	}
	/* The entries may come from somewhere far away. */
	bool wrote = false;
	for (long long began = now_ms();;) {
		if (!ask_with(&answer, why, "option", option, "\"do\":\"options\",\"tab\":%.0f,\"n\":%.0f", row->tab, target.n)) {
			return false;
		}
		double found = get(&answer, "option", -1);
		char names[500];
		snprintf(names, sizeof(names), "%s", words_of(&answer, "names"));
		json_free(&answer);
		if (found >= 0) {
			return click(row, (struct target){.given = true, .number = true, .n = found}, left_button, 1, false, why);
		}
		long long took = now_ms() - began;
		if (field && !wrote && (names[0] != '\0' || took > 500)) {
			/* One that shows what fits what is written. */
			if (!write_step(row, target, option, false, why) || !settle(row, false, false, why)) {
				return false;
			}
			wrote = true;
			began = now_ms();
		} else if (took < (names[0] == '\0' || wrote ? list_limit : 0) && !hands_stopped()) {
			wait_for(NULL, 50);
		} else {
			return fail(why, names[0] != '\0' ? "%.0f has no \"%s\": it has %s" : "%.0f opened no list with \"%s\"%s", target.n,
				option, names);
		}
	}
}

static bool tick_step(struct row *row, struct target target, bool on, char *why) {
	struct json answer;
	if (!field_ask(row, target, &answer, why)) {
		return false;
	}
	bool fine = rules_tap(rules_here(), words_of(&answer, "address"), words_of(&answer, "name"), "", why, why_most) == PASS;
	json_free(&answer);
	if (!fine) {
		return false;
	}
	if (!ask(&answer, why, "\"do\":\"tick\",\"tab\":%.0f,\"n\":%.0f,\"on\":%s", row->tab, target.n, on ? "true" : "false")) {
		return false;
	}
	bool must_click = json_true(json_get(&answer, "click"), false);
	json_free(&answer);
	if (!must_click) {
		return settle(row, true, false, why);
	}
	bool before = row->moved;
	row->moved = false;
	bool clicked = click(row, target, left_button, 1, false, why), went = clicked && row->moved;
	row->moved = row->moved || before;
	if (!clicked || !ask(&answer, why, "\"do\":\"on\",\"tab\":%.0f,\"n\":%.0f", row->tab, target.n)) {
		return went; /* it led to another page */
	}
	bool is = json_true(json_get(&answer, "on"), false);
	json_free(&answer);
	return is == on || fail(why, "%.0f was clicked and is still %s", target.n, is ? "ticked" : "off");
}

/* The names of the keys that paste. In a terminal that is what was copied for shift+ctrl+v, and what was selected
 * for shift+Insert, which nobody hears of. */
static bool is_paste(const char *name) {
	return strcmp(name, "ctrl+v") == 0 || strcmp(name, "ctrl+shift+v") == 0 || strcmp(name, "shift+Insert") == 0 ||
		strcmp(name, "ctrl+alt+v") == 0 || strstr(name, "XF86Paste") != NULL;
}

static bool key_in_terminal(struct row *row, const char *name, const char *letter, char *why) {
	struct typed *line = typed_in(row->window);
	if (strcmp(name, "shift+Insert") == 0) {
		return fail(why, "what shift+Insert pastes here is not known: write the text, or copy it and press ctrl+shift+v");
	}
	if (strcmp(name, "ctrl+shift+v") == 0 || strstr(name, "XF86Paste") != NULL || menu_open(row->window)) {
		return paste_allowed(row, why);
	}
	if (letter[0] != '\0') {
		shell_line_write(&line->line, letter);
		line->checked = false;
	} else if (shell_line_key(&line->line, name)) {
		if (!line_allowed(line, why)) {
			return false;
		}
		shell_line_run(&line->line);
		line->checked = false;
	} else if (strcmp(name, "ctrl+c") != 0) {
		line->checked = false;
	}
	return true;
}

/* What Firefox shows of itself: its settings and logins, files, the source of a page. */
static bool is_inside(const char *address) {
	static const char *const schemes[] = {"file:", "view-source:", "chrome:", "resource:", "moz-extension:", "jar:"};
	static const char *const open[] = {"about:blank", "about:newtab", "about:home", "about:privatebrowsing", "about:reader", "about:neterror", "about:certerror"};
	for (size_t i = 0; i < LENGTH(schemes); i++) {
		if (strncasecmp(address, schemes[i], strlen(schemes[i])) == 0) {
			return true;
		}
	}
	bool about = strncasecmp(address, "about:", 6) == 0;
	for (size_t i = 0; i < LENGTH(open); i++) {
		about = about && strncasecmp(address, open[i], strlen(open[i])) != 0;
	}
	return about;
}

/* The page in front of the window, and the newest tab there is. */
static bool front_page(struct row *row, double *tab, double *newest, bool *inside) {
	struct json answer;
	char ignored[why_most];
	*tab = *newest = -1;
	*inside = false;
	if (!ask(&answer, ignored, "\"do\":\"tabs\"")) {
		return false;
	}
	const struct json *tabs = json_get(&answer, "tabs");
	for (size_t i = 0; i < json_count(tabs); i++) {
		const struct json *one = &tabs->children[i];
		*newest = fmax(*newest, get(one, "tab", -1));
		if (json_true(json_get(one, "active"), false) && page_window(get(one, "window", -1)) == row->window) {
			*tab = get(one, "tab", -1);
			*inside = is_inside(words_of(one, "address"));
		}
	}
	json_free(&answer);
	return true;
}

/* The keys that open Firefox's tools for developers: a line in their console sends anything anywhere. */
static bool opens_tools(const char *name) {
	static const char *const keys[] = {"F12", "ctrl+shift+k", "ctrl+shift+i", "ctrl+shift+j", "ctrl+shift+c", "ctrl+shift+e", "ctrl+shift+m",
		"ctrl+shift+z", "ctrl+alt+shift+i", "shift+F5", "shift+F7", "shift+F8", "shift+F9", "shift+F12"};
	return app_is(name, keys, LENGTH(keys));
}

static bool key_step(struct row *row, const char *given, char *why) {
	struct json answer;
	unsigned agreed = current->agreed_count;
	char name[80], letter[8];
	if (!key_told(given, name, letter)) {
		return fail(why, "there is no key \"%s\"", given);
	}
	const char *last = strrchr(name, '+');
	last = last != NULL ? last + 1 : name;
	bool enters = strcmp(last, "Return") == 0 || strcmp(last, "KP_Enter") == 0, watched = false, was_inside = false, now_inside;
	double before, newest, after, ignored;
	if (opens_tools(name) && (row->tab >= 0 || is_firefox(row->window))) {
		return fail(why, "%s opens Firefox's tools for developers, which are not for this: use the page itself", name);
	}
	if (row->tab >= 0) {
		if (!in_front(row, why)) {
			return false;
		}
		/* Return may be the button that sends or pays, and so may the letter that a page has given to one. */
		bool access = strncmp(name, "alt+", 4) == 0 && last[0] != '\0' && last[1] == '\0';
		if (enters || strcmp(last, "space") == 0 || access) {
			bool dialog = dialog_there(row), fine = true;
			if (ask(&answer, why, "\"do\":\"%s\",\"tab\":%.0f,\"modified\":%s,\"access\":\"%s\"", dialog ? "about" : "enter", row->tab,
					last != name ? "true" : "false", access && last[0] != '"' && last[0] != '\\' ? last : "")) {
				const struct json *press = json_get(&answer, "press");
				fine = dialog ? dialog_allowed(row, words_of(&answer, "address"), why) :
					press == NULL || press->kind != JSON_OBJECT || press_allowed(row->tab, press, why);
				json_free(&answer);
			}
			if (!fine) {
				return false;
			}
			if (current->agreed_count != agreed) {
				return key_step(row, given, why);
			}
		}
		/* What the line for addresses holds is not known for sure: where it leads is looked at after. */
		if ((enters && !menu_open(row->window)) || strcmp(name, "ctrl+u") == 0) {
			bool page = !enters;
			if (enters && !row->stuck && ask(&answer, why, "\"do\":\"focus\",\"tab\":%.0f", row->tab)) {
				page = json_true(json_get(&answer, "page"), false);
				json_free(&answer);
			}
			watched = (!page || !enters) && front_page(row, &before, &newest, &was_inside);
		}
	}
	if (row->tab >= 0 && enters) {
		shell_line_clear(&typed_in(row->window)->line);
		typed_in(row->window)->from = 0;
	} else if (row->tab >= 0 && app_is(name, (const char *const[]){"ctrl+l", "alt+d", "ctrl+k", "ctrl+t"}, 4)) {
		typed_in(row->window)->from = typed_in(row->window)->line.text.length;
	}
	/* In a menu any key but these may choose what pastes. */
	bool chooses = menu_open(row->window) && strcmp(last, "Escape") != 0 && strcmp(last, "Up") != 0 && strcmp(last, "Down") != 0;
	if (row->terminal ? !key_in_terminal(row, name, letter, why) : (is_paste(name) || chooses) ? !paste_allowed(row, why) :
			letter[0] != '\0' && !row->stuck && !focus_allowed(row, letter, why)) {
		return false;
	}
	if (row->tab >= 0 && !row->stuck && ask(&answer, why, "\"do\":\"begin\",\"tab\":%.0f", row->tab)) {
		json_free(&answer);
	}
	bool writes = row->tab >= 0 && !row->terminal && !row->stuck && (letter[0] != '\0' || is_paste(name));
	enum status status = CAME;
	for (int tries = 0; status == CAME && tries < came_most; tries++) {
		status = (writes ? ready_to_type(row, why) : in_front(row, why)) ? hand_key(row->window, given) : SILENT;
	}
	row->stuck = false;
	bool fine = (status != FAILED || fail(why, "there is no key \"%s\"", given)) && (status == SILENT ? false : good(status, why)) &&
		settle(row, false, false, why);
	if (watched && !was_inside && front_page(row, &after, &ignored, &now_inside) && now_inside && (after == before || after > newest)) {
		if (ask(&answer, why, after == before ? "\"do\":\"back\",\"tab\":%.0f" : "\"do\":\"go\",\"tab\":%.0f,\"address\":\"about:blank\"", after)) {
			json_free(&answer);
		}
		return fail(why, "that opened a page of Firefox's own or a file, and it was closed again: only addresses that begin with https:// or http:// are opened");
	}
	return fine;
}

/* Down until a text is there: pages that grow as one scrolls have it only then. */
static bool scroll_to(struct row *row, struct target target, const char *text, char *why) {
	char number[40] = "";
	if (row->tab < 0) {
		return fail(why, "in this window only so many notches can be scrolled, not to a text");
	}
	if (text[0] == '\0') {
		return fail(why, "\"scroll\" needs a text to go to, or how many notches");
	}
	if (target.given) {
		if (!target.number) {
			return fail(why, "to a text \"scroll\" goes in the page or in the number of a line, not at a place");
		}
		snprintf(number, sizeof(number), ",\"n\":%.0f", target.n);
	}
	double end = -1;
	bool first = true;
	for (long long until = now_ms() + grow_limit; now_ms() < until && !hands_stopped();) {
		struct json answer;
		if (!ask_with(&answer, why, "text", text, "\"do\":\"seek\",\"tab\":%.0f,\"first\":%s%s", row->tab, first ? "true" : "false", number)) {
			return false;
		}
		first = false;
		bool has = json_true(json_get(&answer, "has"), false), moved = json_true(json_get(&answer, "moved"), false);
		double height = get(&answer, "height", 0);
		json_free(&answer);
		if (has) {
			return settle(row, true, false, why);
		}
		/* At the end what the page asks for now is waited for. */
		if (!settle(row, moved, false, why)) {
			return false;
		}
		if (row->stuck) {
			return fail(why, "%s", dialog_words);
		}
		if (!moved && height == end) {
			return fail(why, "\"%s\" is not there: this is the end of it, and no more comes", text);
		}
		if (!moved) {
			end = height;
			wait_for(NULL, 300);
		}
	}
	return hands_stopped() ? fail(why, "%s", status_words(STOPPED)) :
		fail(why, "\"%s\" did not come in %d seconds of scrolling down, and there is still more: the same step goes on from here", text, grow_limit / 1000);
}

static bool scroll_step(struct row *row, const struct json *step, char *why) {
	const struct json *last = json_at(step, json_count(step) - 1.0);
	if (json_count(step) > 1 && last->kind == JSON_STRING) {
		return scroll_to(row, json_count(step) > 2 ? target_of(json_at(step, 1)) : (struct target){0}, last->string, why);
	}
	struct target target = target_of(json_at(step, 1));
	/* Down is more, as on a page. */
	double notches = json_number(json_at(step, target.given || json_count(step) > 2 ? 2 : 1), 3);
	if (json_count(step) == 2 && target.number) {
		notches = target.n; /* a number alone: the page, so far */
		target.given = false;
	}
	int down = (int)fmax(-100, fmin(100, notches));
	double x, y;
	if (row->tab < 0) {
		if (!target.given) {
			target = (struct target){.given = true, .x = 500, .y = 500};
		}
		if (!window_place(row, target, &x, &y, why) || !good(hand_scroll(row->window, x, y, 0, down), why)) {
			return false;
		}
		scrolled_now(row);
		return settle(row, false, false, why);
	}
	struct json answer;
	if (target.given && !target.number) {
		/* What is drawn, a map, hears only a real wheel. */
		if (!either_place(row, target, &answer, &x, &y, why)) {
			return false;
		}
		json_free(&answer);
		if (!good(hand_scroll(row->window, x, y, 0, down), why)) {
			return false;
		}
		scrolled_now(row);
		return settle(row, false, false, why);
	}
	char number[40] = "";
	if (target.given) {
		snprintf(number, sizeof(number), ",\"n\":%.0f", target.n);
	}
	if (!ask(&answer, why, "\"do\":\"scroll\",\"tab\":%.0f,\"down\":%d,\"right\":0%s", row->tab, down, number)) {
		/* A page that lets no add-on in, seen in a picture of all of Firefox: the wheel, in the middle of it. */
		target = (struct target){.given = true, .x = 500, .y = 500};
		if (number[0] != '\0' || row->view.whole_width == 0 || !window_place(row, target, &x, &y, why) || !in_front(row, why) ||
				!good(hand_scroll(row->window, x, y, 0, down), why)) {
			return false;
		}
		scrolled_now(row);
		return settle(row, false, false, why);
	}
	note(&row->notes, words_of(&answer, "note"));
	json_free(&answer);
	return settle(row, false, false, why);
}

static bool drag_step(struct row *row, struct target from, struct target to, char *why) {
	double x, y, to_x, to_y;
	unsigned agreed = current->agreed_count;
	if (row->tab < 0) {
		return not_scrolled(row, why) && window_place(row, from, &x, &y, why) && window_place(row, to, &to_x, &to_y, why) &&
			good(hand_drag(row->window, x, y, to_x, to_y), why) && settle(row, false, false, why);
	}
	/* The second first: going to it may scroll the page. */
	struct json place;
	if (!either_place(row, to, &place, &to_x, &to_y, why)) {
		return false;
	}
	json_free(&place);
	if (!either_place(row, from, &place, &x, &y, why)) {
		return false;
	}
	/* It begins with a press, and where it ends is let go what was dragged: text that is selected, or a link. */
	char *from_address = strdup(words_of(&place, "address"));
	struct text dragged = {0};
	bool fine = press_allowed(row->tab, &place, why);
	if (fine && current->agreed_count != agreed) {
		json_free(&place);
		free(from_address);
		return drag_step(row, from, to, why);
	}
	text_put(&dragged, words_of(&place, "link"));
	struct json picked;
	if (fine && ask(&picked, why, "\"do\":\"selected\",\"tab\":%.0f,\"frame\":%.0f", row->tab, get(&place, "inFrame", 0))) {
		text_put(&dragged, " ");
		text_put(&dragged, words_of(&picked, "selected"));
		json_free(&picked);
	}
	json_free(&place);
	double again_x, again_y;
	if (!fine || !(to.number || row->view.whole_width == 0 ? place_ready : either_place)(row, to, &place, &again_x, &again_y, why)) {
		free(from_address);
		text_clear(&dragged);
		return false;
	}
	char here[256], there[256];
	rules_site(from_address != NULL ? from_address : "", here, sizeof(here));
	rules_site(words_of(&place, "address"), there, sizeof(there));
	if (strcmp(here, there) != 0 && dragged.length > 1) {
		const struct page *page = page_of(row->tab);
		rules_read(rules_here(), from_address != NULL ? from_address : "", page != NULL ? page->privacy : PRIVATE, dragged.data);
		fine = write_allowed(row, &place, dragged.data, why);
	}
	json_free(&place);
	free(from_address);
	text_clear(&dragged);
	if (!fine) {
		return false;
	}
	if (fabs(again_x - to_x) > 2 || fabs(again_y - to_y) > 2) {
		return fail(why, "the two are too far apart to be seen at once");
	}
	enum status status = hand_drag(row->window, x, y, to_x, to_y);
	return (status != FAILED || fail(why, "text and pictures cannot be dragged here: copy and paste them")) && good(status, why) &&
		settle(row, false, false, why);
}

/* An address in full: "example.org" is on the web. NULL if it is of no kind that is opened. */
static char *address_whole(const char *address, char *why) {
	while (*address == ' ') {
		address++;
	}
	char *whole = NULL;
	const char *colon = strchr(address, ':');
	size_t name = strcspn(address, "/?#:.");
	if (strncasecmp(address, "http://", 7) == 0 || strncasecmp(address, "https://", 8) == 0 || strcmp(address, "about:blank") == 0) {
		whole = strdup(address);
	} else if (colon != NULL && address + name == colon && (colon[1] < '0' || colon[1] > '9')) {
		fail(why, "only addresses that begin with https:// or http:// are opened");
		return NULL;
	} else if (asprintf(&whole, "https://%s", address) < 0) {
		whole = NULL;
	}
	return whole;
}

/* Made up, but there is a link to it on a page that is open. */
static bool address_allowed(const char *address, char *why) {
	if (rules_go(rules_here(), address, why, why_most) == PASS) {
		return true;
	}
	struct json answer = {0};
	char ignored[why_most];
	bool link = page_here() && ask_with(&answer, ignored, "address", address, "\"do\":\"link\"") &&
		json_true(json_get(&answer, "link"), false);
	if (link) {
		rules_link(rules_here(), address, words_of(&answer, "from"));
	}
	json_free(&answer);
	return link;
}

static bool go_step(struct row *row, const char *address, char *why) {
	char *whole = address_whole(address, why);
	struct json answer;
	bool fine = whole != NULL && address_allowed(whole, why) &&
		ask_with(&answer, why, "address", whole, "\"do\":\"go\",\"tab\":%.0f", row->tab);
	free(whole);
	if (fine) {
		json_free(&answer);
		row->moved = true;
	}
	return fine && settle(row, false, false, why);
}

static bool back_step(struct row *row, char *why) {
	struct json answer;
	if (!ask(&answer, why, "\"do\":\"back\",\"tab\":%.0f", row->tab)) {
		return false;
	}
	json_free(&answer);
	return settle(row, false, false, why);
}

static bool close_step(struct row *row, char *why) {
	struct json answer;
	bool fine = ask(&answer, why, "\"do\":\"close\",\"tab\":%.0f", row->tab);
	bool asks = fine && json_true(json_get(&answer, "asks"), false);
	json_free(&answer);
	/* With its last tab Firefox goes, and says nothing any more. */
	if (!fine && page_here()) {
		return false;
	}
	if (asks) {
		row->rest = "dialog";
		row->stuck = true;
		return fail(why, "the page asks whether it may be left: Return says yes to it, Escape no");
	}
	struct page *page = page_of(row->tab);
	if (page != NULL) {
		page_drop(page);
	}
	row->closed = true;
	row->rest = "gone";
	return true;
}

static bool file_step(struct row *row, struct target target, const char *path, char *why) {
	struct json answer;
	if (!field_ask(row, target, &answer, why)) {
		return false;
	}
	char words[why_most], link[64], real[4096];
	unsigned agreed = current->agreed_count;
	struct stat info;
	/* Opened before it is judged, so that what is behind a link is the same afterwards. */
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	ssize_t length = fd >= 0 ? readlink(link, real, sizeof(real) - 1) : -1;
	real[length > 0 ? length : 0] = '\0';
	bool fine = allowed(rules_file(rules_here(), words_of(&answer, "address"), path, length > 0 ? real : NULL, words, sizeof(words)), words, why);
	json_free(&answer);
	if (!fine || current->agreed_count != agreed) {
		if (fd >= 0) {
			close(fd);
		}
		return fine && file_step(row, target, path, why);
	}
	if (fd < 0 || fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size > file_most) {
		close(fd);
		return fail(why, "%s cannot be read, or is larger than %d MB", path, file_most / 1024 / 1024);
	}
	enum { piece = 3 * 200 * 1024 };
	unsigned char *bytes = malloc(piece);
	const char *name = strrchr(path, '/');
	name = name != NULL ? name + 1 : path;
	bool first = true, last = false;
	while (fine && !last) {
		size_t have = 0;
		ssize_t got;
		while (bytes != NULL && have < piece && (got = read(fd, bytes + have, piece - have)) > 0) {
			have += (size_t)got;
		}
		last = have < piece;
		struct text line = {0};
		text_format(&line, "{\"do\":\"file\",\"tab\":%.0f,\"n\":%.0f,\"first\":%s,\"last\":%s", row->tab, target.n,
			first ? "true" : "false", last ? "true" : "false");
		line_string(&line, "name", name);
		line_string(&line, "type", mime_of_name(name));
		scoped(&line);
		text_put(&line, ",\"data\":\"");
		add_base64(&line, bytes, have);
		text_put(&line, "\"");
		fine = page_ask(&line, load_limit, &answer, why);
		json_free(&answer);
		first = false;
	}
	free(bytes);
	close(fd);
	return fine && settle(row, false, false, why);
}

/* As it stands in a shell: "~/receipt.pdf". */
static bool file_named(struct row *row, struct target target, const char *path, char *why) {
	size_t begins = strncmp(path, "~/", 2) == 0 ? 1 : strncmp(path, "$HOME/", 6) == 0 ? 5 : 0;
	const char *home = begins > 0 ? getenv("HOME") : NULL;
	char whole[4096];
	snprintf(whole, sizeof(whole), "%s%s", home != NULL ? home : "", home != NULL ? path + begins : path);
	return file_step(row, target, whole, why);
}

static bool wait_step(struct row *row, const struct json *what, char *why) {
	const char *text = json_string(what, NULL);
	if (text == NULL) {
		wait_for(NULL, (int)fmax(0, fmin(json_number(what, 500), 30000)));
		return true;
	}
	if (row->tab < 0) {
		return fail(why, "in this window only a time can be waited for");
	}
	double changes = -1;
	bool still = true, below = false;
	long long began = now_ms(), now = began, busy = began - still_limit;
	/* What it has asked for may come late: a page that waits for something is not still. */
	for (; now - began < load_limit && !(still && now - began >= still_limit && now - busy > 500) && !hands_stopped(); now = now_ms()) {
		struct json answer;
		if (!ask_with(&answer, why, "text", text, "\"do\":\"has\",\"tab\":%.0f", row->tab)) {
			return false;
		}
		bool has = json_true(json_get(&answer, "has"), false);
		double changed = get(&answer, "changes", changes);
		busy = json_true(json_get(&answer, "busy"), false) ? now_ms() : busy;
		still = still && (changes < 0 || changed == changes);
		changes = changed;
		below = json_true(json_get(&answer, "below"), below);
		json_free(&answer);
		if (has) {
			return true;
		}
		wait_for(NULL, 100);
	}
	if (hands_stopped()) {
		return fail(why, "%s", status_words(STOPPED));
	}
	return fail(why, "\"%s\" did not come in %d seconds%s%s", text, (int)((now - began) / 1000), still ? ", and nothing on the page changes" : "",
		below ? ": it may be further down, where [\"scroll\", that text] goes" : "");
}

/* With `why`, that nothing else can be done now. */
static bool dialog_open(struct row *row, char *why) {
	struct json about;
	char ignored[why_most];
	if (!ask(&about, ignored, "\"do\":\"asks\",\"tab\":%.0f", row->tab)) {
		return false;
	}
	bool open = json_true(json_get(&about, "dialog"), false) && !json_true(json_get(&about, "busy"), false);
	if (open) {
		row->stuck = true;
		fail(why, "not done: %s. Only \"key\" goes there", dialog_is(&about));
	}
	json_free(&about);
	return open;
}

static bool step_do(struct row *row, const struct json *step, char *why) {
	const char *verb = json_string(json_at(step, 0), "");
	struct target target = target_of(json_at(step, 1));
	const char *text = json_string(json_at(step, 2), NULL);
	static const char *const known_verbs[] = {"click", "double", "right", "hover", "fill", "write", "pick", "tick", "key", "scroll",
		"drag", "go", "back", "close", "file", "wait"};
	if (row->closed) {
		return fail(why, "the tab was closed by the step before");
	}
	if (!app_is(verb, known_verbs, LENGTH(known_verbs))) {
		return fail(why, "there is no step \"%s\"", verb);
	}
	/* It answers all the same, but nothing it does about that happens. A place in a picture of the whole window may be a button there. */
	bool in_picture = strcmp(verb, "click") == 0 && target.given && !target.number && row->view.whole_width > 0;
	if (row->tab >= 0 && strcmp(verb, "key") != 0 && !in_picture && (row->stuck || !row->begun) && dialog_open(row, why)) {
		return false;
	}
	row->begun = true;
	hand_unguard();
	if (strcmp(verb, "key") == 0) {
		return key_step(row, json_string(json_at(step, json_count(step) - 1.0), ""), why);
	}
	if (strcmp(verb, "scroll") == 0) {
		return scroll_step(row, step, why);
	}
	if (strcmp(verb, "wait") == 0) {
		return wait_step(row, json_at(step, 1), why);
	}
	bool page = strcmp(verb, "go") == 0 || strcmp(verb, "back") == 0 || strcmp(verb, "close") == 0;
	bool numbered = strcmp(verb, "pick") == 0 || strcmp(verb, "tick") == 0 || strcmp(verb, "file") == 0;
	if ((page || numbered) && row->tab < 0) {
		return fail(why, "\"%s\" is only for a page in Firefox", verb);
	}
	if (page) {
		return verb[0] == 'b' ? back_step(row, why) : verb[0] == 'c' ? close_step(row, why) : go_step(row, json_string(json_at(step, 1), ""), why);
	}
	bool writing = strcmp(verb, "fill") == 0 || strcmp(verb, "write") == 0;
	if (!target.given || (numbered && !target.number)) {
		return fail(why, numbered ? "\"%s\" needs the number of a line" : "\"%s\" needs a target: the number of a line, or [x, y] in "
			"0 to 1000", verb);
	}
	char number[40];
	if (text == NULL && json_at(step, 2) != NULL && json_at(step, 2)->kind == JSON_NUMBER) {
		snprintf(number, sizeof(number), "%.15g", json_at(step, 2)->number);
		text = number;
	}
	if (writing || strcmp(verb, "pick") == 0 || strcmp(verb, "file") == 0) {
		if (text == NULL) {
			return fail(why, "\"%s\" needs what to put there", verb);
		}
		return writing ? write_step(row, target, text, verb[0] == 'w', why) : verb[0] == 'p' ?
			pick_step(row, target, text, why) : file_named(row, target, text, why);
	}
	if (strcmp(verb, "tick") == 0) {
		return tick_step(row, target, json_true(json_at(step, 2), true), why);
	}
	if (strcmp(verb, "drag") == 0) {
		struct target to = target_of(json_at(step, 2));
		return to.given ? drag_step(row, target, to, why) : fail(why, "\"drag\" needs two targets");
	}
	return click(row, target, strcmp(verb, "right") == 0 ? right_button : left_button,
		strcmp(verb, "hover") == 0 ? 0 : strcmp(verb, "double") == 0 ? 2 : 1, false, why);
}

/* Checks are read-only. Timeouts never replay any part of the preceding row. */
static bool valid_expect(const struct json *expect, double tab, char *why) {
	const char *what = words_of(expect, "what");
	double ms = get(expect, "timeout_ms", 3000);
	bool text = json_string(json_get(expect, "text"), NULL) != NULL;
	double on = get(expect, "on", 0);
	bool target = on > 0 && on == trunc(on) && on <= 9007199254740991.0;
	if ((json_get(expect, "timeout_ms") != NULL && json_get(expect, "timeout_ms")->kind != JSON_NUMBER) ||
			ms < 0 || ms > 15000 || ms != trunc(ms)) {
		return fail(why, "timeout_ms must be between 0 and 15000");
	}
	if (strcmp(what, "stable") == 0) {
		return true;
	}
	if (tab < 0) {
		return ((strcmp(what, "appears") == 0 || strcmp(what, "disappears") == 0) && text &&
				words_of(expect, "text")[0] != '\0') || fail(why, "expect in this window needs stable, appears, or disappears with text");
	}
	return ((strcmp(what, "appears") == 0 || guarded(what) ||
			strcmp(what, "disappears") == 0 || strcmp(what, "address") == 0) &&
			text && words_of(expect, "text")[0] != 0) ||
		(target && ((strcmp(what, "equals") == 0 && text) || strcmp(what, "enabled") == 0 ||
			strcmp(what, "checked") == 0 || strcmp(what, "unchecked") == 0)) ||
		fail(why, "expect needs what and the text or line number to check");
}

static bool verify_native(uint32_t window, const char *text, bool gone, long long end, bool once, char *why) {
	bool previous_missing = false, complete = false, matched = false;
	do {
		struct surface_observation identity;
		char *title, where[300];
		struct native_view *native = NULL;
		bool found = false;
		bool known = native_window(window, &identity, &title, where, why) &&
			native_look(window, title, &identity, text, &native, NULL, once ? 0 : end, why) &&
			native_matches(native, text, &found);
		free(title);
		native_view_free(native);
		complete |= known;
		bool missing = known && !found;
		matched = known && (gone ? previous_missing && missing : found);
		if (matched) {
			break;
		}
		previous_missing = missing;
		long long left = end - now_ms();
		if (once || left <= 0 || halted() || hands_stopped()) {
			break;
		}
		wait_for(NULL, (int)fmin(left, 120));
	} while (now_ms() < end && !halted() && !hands_stopped());
	return matched || fail(why, "%s", complete ? "expected result was not observed" :
		"the accessibility tree could not be verified");
}

static bool verify_row(const struct row *row, const struct json *expect, char *why) {
	const char *what = words_of(expect, "what"), *text = words_of(expect, "text");
	int ms = (int)get(expect, "timeout_ms", 3000);
	if (row->closed || row->stuck) {
		return fail(why, "the tab is closed or a dialog is open");
	}
	if (strcmp(what, "stable") == 0) {
		const char *rest = "";
		unsigned took = 0;
		if (row->window != 0 && hand_settle(row->window, rest_quiet, rest_first, ms, &rest, &took) == DONE &&
				(strcmp(rest, "quiet") == 0 || strcmp(rest, "unchanged") == 0)) {
			return true;
		}
		return fail(why, "the window did not settle");
	}
	long long end = now_ms() + ms;
	bool gone = strcmp(what, "disappears") == 0;
	if (row->tab < 0) {
		return verify_native(row->window, text, gone, end, ms == 0, why);
	}
	bool absent = false;
	while (!halted() && !hands_stopped()) {
		struct json result = {0};
		bool ok;
		if (gone || strcmp(what, "appears") == 0 || guarded(what)) {
			enum presence state;
			if (!page_result(row->tab, expect, &state, why)) {
				return false;
			}
			ok = gone ? state == ABSENT_TEXT && absent : state == PRESENT_TEXT;
			absent = state == ABSENT_TEXT;
		} else if (strcmp(what, "address") == 0) {
			if (!ask(&result, why, "\"do\":\"about\",\"tab\":%.0f", row->tab)) {
				return false;
			}
			ok = strcmp(words_of(&result, "address"), text) == 0;
		} else if (strcmp(what, "equals") == 0) {
			/* Compare in Firefox. The value in an inspection report is shortened for display. */
			if (!ask_with(&result, why, "equals", text, "\"do\":\"inspect\",\"kind\":\"state\",\"tab\":%.0f,\"n\":%.0f",
					row->tab, get(expect, "on", 0))) {
				return false;
			}
			ok = json_true(json_get(&result, "equals"), false);
		} else {
			if (!ask(&result, why, "\"do\":\"inspect\",\"kind\":\"state\",\"tab\":%.0f,\"n\":%.0f", row->tab, get(expect, "on", 0))) {
				return false;
			}
			bool checked = strcmp(what, "checked") == 0;
			ok = strcmp(what, "enabled") == 0 ? json_true(json_get(&result, "enabled"), false) :
				json_true(json_get(&result, "checked"), !checked) == checked;
		}
		json_free(&result);
		if (ok) {
			return true;
		}
		long long left = end - now_ms();
		if (left <= 0) {
			break;
		}
		wait_for(NULL, (int)fmin(left, 100));
	}
	return fail(why, "expected result was not observed");
}

static void do_act(struct request *request) {
	const struct json *json = &request->json, *steps = json_get(json, "steps");
	const struct view *view = view_find(get(json, "view", -1));
	char why[why_most] = "";
	size_t count = json_count(steps), done = 0;
	const struct json *expect = json_get(json, "expect");
	if (view == NULL || count == 0 || count > steps_most) {
		refuse(request, view == NULL ? "there is no such view any more: look again" : count == 0 ? "there are no steps" :
			"that are too many steps at once");
		return;
	}
	if (expect != NULL && !valid_expect(expect, view->tab, why)) {
		refuse(request, why);
		return;
	}
	if (expect != NULL && view->tab < 0 && view->native == NULL && strcmp(words_of(expect, "what"), "stable") != 0) {
		refuse(request, "a native text check needs a list of accessible controls first");
		return;
	}
	struct row row = {.view = *view, .tab = view->tab, .window = view->window, .rest = "unchanged"};
	if (expect != NULL && guarded(words_of(expect, "what"))) {
		request->absent = expect;
		if (!require_absent(row.tab, request->absent, why)) {
			refuse(request, why);
			return;
		}
	}
	if (row.tab < 0) {
		struct classification info = window_classify(row.window, row.where, sizeof(row.where));
		if (!info.found || info.own) {
			refuse(request, info.own ? own_words : status_words(GONE));
			return;
		}
		row.terminal = info.terminal;
	}
	struct held *held = row.tab < 0 ? hold(row.window) : NULL;
	unsigned opened = held != NULL ? held->opened_count : 0;
	bool fine = true;
	while (fine && done < count) {
		if (hands_stopped() || halted()) {
			fine = fail(why, "%s", status_words(STOPPED));
			break;
		}
		row.took = 0; /* of the last one it is told */
		text_clear(&current->agreed);
		fine = step_do(&row, &steps->children[done], why);
		request->absent = NULL;
		copy_note(&row);
		done += fine;
	}
	if (halted()) {
		text_clear(&row.notes);
		refuse(request, stop_words);
		return;
	}
	if (row.closed) {
		/* There is nothing to wait for or to look at. */
	} else if (fine && row.tab >= 0 && !row.stuck && strcmp(row.rest, "quiet") != 0) {
		settle(&row, false, false, why);
	} else if (fine && row.tab >= 0 && !row.stuck) {
		/* The last step waited only for a moment. */
		char ignored[why_most];
		settle(&row, false, false, ignored);
	}
	struct json lost;
	char unasked[why_most];
	if (row.wrote && !row.closed && !row.stuck && !row.moved && ask(&lost, unasked, "\"do\":\"lost\",\"tab\":%.0f,\"frame\":%.0f", row.tab, row.frame)) {
		note(&row.notes, words_of(&lost, "lost"));
		json_free(&lost);
	}
	struct text line = {0};
	line_begin(&line, request, true);
	text_format(&line, ",\"done\":%zu,\"of\":%zu,\"rest\":\"%s\",\"took\":%u", done, count, row.rest, row.took);
	if (expect != NULL) {
		char reason[why_most] = "";
		bool verified = fine && verify_row(&row, expect, reason);
		text_format(&line, ",\"verified\":%s", verified ? "true" : "false");
		if (!verified && fine) {
			note(&row.notes, reason);
		}
	}
	if (!fine) {
		struct text stopped = {0};
		text_format(&stopped, "step %zu: %s", done + 1, why);
		line_string(&line, "stopped", stopped.data);
		text_clear(&stopped);
	}
	bool looked = row.closed;
	if (row.closed) {
		text_put(&line, ",\"changed\":[\"the tab is closed\"]");
	} else if (row.tab >= 0 && !row.stuck) {
		looked = look_at_tab(row.tab, json, show_of(json, true), true, &line, &row.notes, why);
		if (!looked) {
			note(&row.notes, why);
		}
	}
	if (!looked) {
		/* A window, or a page of which only a picture is to be had. */
		if (row.tab >= 0 && row.window == 0) {
			struct json about;
			if (field_ask(&row, (struct target){0}, &about, why)) {
				row.window = page_window(get(&about, "window", -1));
				json_free(&about);
			}
		}
		if (row.tab < 0) {
			text_format(&line, ",\"changed\":[\"%s\"]", strcmp(row.rest, "unchanged") == 0 ? "nothing was drawn anew" :
				"the window was drawn anew");
			held = hold(row.window);
			text_put(&line, ",\"opened\":[");
			unsigned most = LENGTH(held->opened), now = held != NULL ? held->opened_count : opened;
			for (unsigned i = now - opened > most ? now - most : opened, first = i; i < now; i++) {
				text_format(&line, "%s{\"window\":%u}", i > first ? "," : "", held->opened[i % most]);
			}
			text_put(&line, "]");
		}
		const char *show = json_string(json_get(json, "show"), "picture");
		if (row.tab >= 0 || strcmp(show, "picture") == 0 || strcmp(show, "both") == 0 ||
				strcmp(show, "list") == 0 || strcmp(show, "text") == 0) {
			if (!look_at_window_since(row.window, row.tab, json, &line, &row.view, why)) {
				note(&row.notes, why);
			}
		} else {
			struct surface_observation now;
			if (hand_surface_supported() && hand_surface(row.window, &now, why)) {
				hand_surface_put(&line, &now, row.view.surface.revision != 0 ? &row.view.surface : NULL);
				row.view.surface = now;
			}
			struct view *next = view_new(row.window, -1);
			unsigned number = next->number;
			*next = row.view;
			next->number = number;
			next->native = native_view_keep(row.view.native);
			text_format(&line, ",\"view\":%u", number);
		}
	}
	notes_put(&line, &row.notes);
	text_put(&line, "}");
	answer(request, &line);
}

/* --- The rest of what can be asked -------------------------------------------------------------------- */

static void inspect_native(struct request *request, const struct view *view, const char *kind) {
	char why[why_most] = "";
	struct text line = {0};
	line_begin(&line, request, true);
	bool accessibility = strcmp(kind, "accessibility") == 0, changes = strcmp(kind, "changes") == 0;
	if (accessibility) {
		struct native_view *native = NULL;
		if (view->tab >= 0 || !look_native(view->window, words_of(&request->json, "query"), &native, &line, why)) {
			text_clear(&line);
			refuse(request, *why != '\0' ? why : "this window does not have native accessibility");
			return;
		}
		struct view *next = view_new(view->window, -1);
		unsigned number = next->number;
		*next = *view;
		next->native = native;
		next->number = number;
		next->surface = native_view_surface(native);
		next->made = ++moments;
		line_string(&line, "text", native_view_text(native));
		text_format(&line, ",\"view\":%u", number);
	} else {
		struct surface_observation now;
		double ms = get(&request->json, "wait_ms", 0);
		if (ms < 0 || ms > 15000 || (ms > 0 && !changes)) {
			text_clear(&line);
			refuse(request, "wait_ms is for changes, from 0 to 15000");
			return;
		}
		if ((!changes && strcmp(kind, "surface") != 0) ||
				(ms > 0 && view->surface.revision != 0 && !hand_change(view->window, &view->surface, (int)ms, why)) ||
				!hand_surface(view->window, &now, why)) {
			text_clear(&line);
			refuse(request, *why != '\0' ? why : "this inspection is unavailable for native windows");
			return;
		}
		hand_surface_put(&line, &now, changes ? &view->surface : NULL);
		text_format(&line, ",\"view\":%u", view->number);
	}
	text_format(&line, ",\"window\":%u}", view->window);
	answer(request, &line);
}

static void do_inspect(struct request *request) {
	const struct json *json = &request->json;
	const struct view *view = view_find(get(json, "view", -1));
	const char *kind = words_of(json, "kind");
	if (view == NULL) {
		refuse(request, "there is no such view any more: look again");
		return;
	}
	struct view seen = *view;
	if (seen.window == 0 || is_own(seen.window) || hands_locked(seen.window) || hands_stopped()) {
		refuse(request, "that window is unavailable for inspection");
		return;
	}
	if (seen.tab < 0 || strcmp(kind, "surface") == 0 || strcmp(kind, "changes") == 0) {
		inspect_native(request, &seen, kind);
		return;
	}
	struct text message = {0};
	text_format(&message, "{\"do\":\"inspect\",\"tab\":%.0f", seen.tab);
	line_string(&message, "kind", kind);
	if (get(json, "on", 0) > 0) {
		text_format(&message, ",\"n\":%.0f", get(json, "on", 0));
	}
	line_string(&message, "query", words_of(json, "query"));
	scoped(&message);
	struct json result;
	char why[why_most] = "";
	if (!page_ask(&message, load_limit + answer_limit, &result, why)) {
		refuse(request, why);
		return;
	}
	const char *text = words_of(&result, "text"), *address = words_of(&result, "address");
	if (!*text) {
		refuse(request, "no inspection result: check the Firefox add-on version");
	} else {
		rules_read(rules_here(), *address ? address : "window:firefox", PRIVATE, text);
		struct text line = {0};
		line_begin(&line, request, true);
		line_string(&line, "text", text);
		line_string(&line, "address", address);
		text_put(&line, "}");
		answer(request, &line);
	}
	json_free(&result);
}

static void do_windows(struct request *request) {
	struct window *windows;
	size_t count;
	unsigned shown;
	if (!windows_now(&windows, &count, &shown)) {
		refuse(request, status_words(SILENT));
		return;
	}
	struct text line = {0};
	line_begin(&line, request, true);
	/* Updating a workspace badge should not read every window title. */
	if (json_get(&request->json, "workspaceOf") != NULL) {
		double id = get(&request->json, "workspaceOf", -1);
		text_put(&line, ",\"windows\":[");
		for (size_t i = 0; i < count; i++) {
			if (windows[i].id == id) {
				text_format(&line, "{\"window\":%u,\"workspace\":%u}", windows[i].id, windows[i].workspace);
				break;
			}
		}
		windows_free(windows, count);
		text_put(&line, "]}");
		answer(request, &line);
		return;
	}
	text_format(&line, ",\"observe\":%s,\"inputScopes\":%s,\"shown\":%u,\"windows\":[",
		hand_surface_supported() ? "true" : "false", hand_input_scopes_supported() ? "true" : "false", shown);
	for (size_t i = 0; i < count; i++) {
		const struct window *window = &windows[i];
		bool own = app_is(window->app, own_apps, LENGTH(own_apps));
		text_format(&line, "%s{\"window\":%u%s,\"workspace\":%u,\"focused\":%s,\"seen\":%s,\"list\":%s", i > 0 ? "," : "", window->id,
			own ? ",\"own\":true" : "", window->workspace, window->focused ? "true" : "false", window->seen ? "true" : "false",
			app_is(window->app, firefox_apps, LENGTH(firefox_apps)) ? "true" : "false");
		line_string(&line, "app", window->app);
		line_string(&line, "title", window->title);
		line_string(&line, "monitor", window->monitor);
		text_put(&line, "}");
		/* Titles are read like everything else: that of a mail is its subject. */
		char where[256];
		snprintf(where, sizeof(where), "window:%s", window->app);
		if (!own) {
			all_read(where, PRIVATE, window->title);
		}
	}
	windows_free(windows, count);
	text_put(&line, "]}");
	answer(request, &line);
}

static void do_tabs(struct request *request) {
	struct json all;
	char why[why_most];
	if (!ask(&all, why, "\"do\":\"tabs\"")) {
		refuse(request, why);
		return;
	}
	struct text line = {0};
	const struct json *tabs = json_get(&all, "tabs");
	line_begin(&line, request, true);
	text_format(&line, ",\"scoped\":%s,\"tabs\":[", json_true(json_get(&all, "scoped"), false) ? "true" : "false");
	for (size_t i = 0; i < json_count(tabs); i++) {
		const struct json *tab = &tabs->children[i];
		text_format(&line, "%s{\"tab\":%.0f,\"window\":%u,\"active\":%s,\"mine\":%s", i > 0 ? "," : "", get(tab, "tab", -1),
			page_window(get(tab, "window", -1)), json_true(json_get(tab, "active"), false) ? "true" : "false",
			json_true(json_get(tab, "mine"), false) ? "true" : "false");
		line_string(&line, "title", words_of(tab, "title"));
		line_string(&line, "address", words_of(tab, "address"));
		text_put(&line, "}");
		all_read(words_of(tab, "address"), rules_privacy(words_of(tab, "address"), false, false, true), words_of(tab, "title"));
	}
	json_free(&all);
	text_put(&line, "]}");
	answer(request, &line);
}

static const char not_started[] = "nothing was started: the screen is locked, or the owner pressed stop";

static bool open_address(const struct json *json, const char *address, struct text *line, char *why) {
	char *whole = address_whole(address, why);
	struct json answer;
	unsigned workspace = (unsigned)get(json, "workspace", 0);
	if (whole == NULL || !address_allowed(whole, why)) {
		free(whole);
		return false;
	}
	/* Firefox itself first, if it does not run. */
	bool started = false;
	struct window *windows;
	size_t count;
	if (!windows_now(&windows, &count, NULL)) {
		free(whole);
		return fail(why, "could not check whether Firefox is running");
	}
	bool runs = false;
	for (size_t i = 0; i < count; i++) {
		runs = runs || app_is(windows[i].app, firefox_apps, LENGTH(firefox_apps));
	}
	windows_free(windows, count);
	if (!runs) {
		bool refused;
		uint32_t first = hand_start(firefox_command, workspace, load_limit * 2, &refused);
		started = first != 0;
		if (!started) {
			free(whole);
			return fail(why, refused ? not_started : "Firefox did not start");
		}
		const char *rest;
		unsigned took;
		hand_settle(first, 500, 3000, load_limit, &rest, &took);
	}
	bool own = json_true(json_get(json, "new"), true);
	struct json tabs;
	uint32_t theirs = 0;
	windows_now(&windows, &count, NULL);
	for (size_t i = 0; i < count; i++) {
		theirs = windows[i].focused && app_is(windows[i].app, firefox_apps, LENGTH(firefox_apps)) ? windows[i].id : theirs;
	}
	windows_free(windows, count);
	if (own && !started && ask(&tabs, why, "\"do\":\"tabs\"")) {
		/* A window that comes right after the agent's input is the agent's: tw lets it come
		 * up without the focus. */
		if (current->talk->name[0] && !json_true(json_get(&tabs, "scoped"), false)) {
			json_free(&tabs);
			free(whole);
			return fail(why, "restart Firefox with the updated add-on before using separate workspaces");
		}
		const struct json *home = json_get(&tabs, "home");
		if (home == NULL || home->kind != JSON_NUMBER) {
			page_call(why);
			theirs = 0;
		} else if (page_window(home->number) != theirs) {
			theirs = 0;
		}
		json_free(&tabs);
	}
	/* A tab that comes to the front of the window they type in would get the rest of it. */
	if (theirs != 0 && !started) {
		hand_still(theirs);
	}
	for (int tries = 0;; tries++) {
		/* A Firefox that has just come may not have its add-ons yet. */
		if (ask_with(&answer, why, "address", whole, "\"do\":\"open\",\"own\":%s,\"adopt\":%s", own ? "true" : "false",
				started ? "true" : "false")) {
			break;
		}
		if (!started || page_here() || tries == 3) {
			free(whole);
			return false;
		}
		page_expect();
	}
	free(whole);
	double tab = get(&answer, "tab", -1);
	uint32_t window = page_window(get(&answer, "window", -1));
	bool made = json_true(json_get(&answer, "made"), false);
	json_free(&answer);
	if (window != 0 && workspace >= 1 && workspace <= 9 && own && !started &&
			(!current->talk->name[0] || made)) {
		hand_arrange(window, "workspace", (int)workspace);
	}
	if (window != 0) {
		hold(window);
	}
	struct row row = {.tab = tab, .window = window, .rest = "quiet"};
	char ignored[why_most];
	settle(&row, false, false, ignored);
	if (look_at_tab(tab, json, show_of(json, true), false, line, &row.notes, why)) {
		text_format(line, ",\"rest\":\"%s\"", row.rest);
	} else {
		/* It is open all the same, and that is said. */
		note(&row.notes, why);
		text_format(line, ",\"tab\":%.0f", tab);
		if (window == 0 || !look_at_window(window, tab, json, line, why)) {
			note(&row.notes, why);
		}
	}
	notes_put(line, &row.notes);
	return true;
}

static bool open_command(const struct json *json, const char *command, struct text *line, char *why) {
	char words[why_most];
	if (!allowed(rules_outside(rules_here(), command, true, words, sizeof(words)), words, why) ||
			!allowed(rules_command(rules_here(), command, words, sizeof(words)), words, why)) {
		return false;
	}
	bool refused;
	uint32_t window = hand_start(command, (unsigned)get(json, "workspace", 0), load_limit, &refused);
	if (refused) {
		return fail(why, "%s", not_started);
	}
	if (window == 0) {
		return fail(why, "it was started, but no window came in %d seconds", load_limit / 1000);
	}
	const char *rest;
	unsigned took;
	hand_settle(window, 300, 1000, rest_limit, &rest, &took);
	return look_at_window(window, -1, json, line, why);
}

static void do_open(struct request *request) {
	const struct json *json = &request->json;
	const char *address = json_string(json_get(json, "address"), NULL), *command = json_string(json_get(json, "command"), NULL);
	struct text line = {0};
	char why[why_most] = "";
	line_begin(&line, request, true);
	if (hands_stopped()) {
		text_clear(&line);
		refuse(request, status_words(STOPPED));
		return;
	}
	text_put(&line, ",\"inspect\":true");
	if (address != NULL ? open_address(json, address, &line, why) : command != NULL ?
			open_command(json, command, &line, why) : fail(why, "open what? An address or a command")) {
		text_put(&line, "}");
		answer(request, &line);
	} else {
		text_clear(&line);
		refuse(request, why);
	}
}

/* Whether an address may be fetched by the app itself. */
static void do_may(struct request *request) {
	const struct json *json = &request->json;
	const char *address = json_string(json_get(json, "address"), NULL);
	char why[why_most] = "";
	char *whole = address != NULL ? address_whole(address, why) : NULL;
	bool fine = address != NULL ? whole != NULL && address_allowed(whole, why) : fail(why, "may what? An address");
	free(whole);
	if (fine) {
		accept(request);
	} else {
		refuse(request, why);
	}
}

static void do_arrange(struct request *request) {
	const struct json *value = json_get(&request->json, "value");
	const char *what = words_of(&request->json, "what");
	uint32_t id = (uint32_t)get(&request->json, "window", 0);
	bool given = value != NULL && (value->kind == JSON_NUMBER || value->kind == JSON_BOOL), focus = strcmp(what, "focus") == 0;
	int number = given && value->kind == JSON_BOOL ? value->number != 0 : (int)fmax(-100000, fmin(100000, json_number(value, 1)));
	char why[why_most] = "";
	struct classification info = window_classify(id, NULL, 0);
	bool own = info.own, fine = info.found || fail(why, "there is no window %u", id);
	fine = fine && (!own || focus || fail(why, "%s", own_words));
	fine = fine && ((strcmp(what, "workspace") != 0 || (given && number >= 1 && number <= 9)) || fail(why, "which workspace? \"value\" is one of 1 to 9"));
	fine = fine && ((strcmp(what, "width") != 0 || (given && number >= 10 && number <= 1000)) ||
		fail(why, "how wide? \"value\" is in thousandths of the monitor: 500 is half of it"));
	fine = fine && ((strcmp(what, "order") != 0 || (given && number != 0)) || fail(why, "where to? \"value\" is how many places to the right, or less than nothing to the left"));
	/* tw does not answer this one, and does nothing while the screen is locked or the agent stopped. */
	fine = fine && (own || !hands_stopped() || fail(why, "%s", status_words(STOPPED)));
	fine = fine && (own || !hands_locked(id) || fail(why, "%s", status_words(LOCKED)));
	fine = fine && (!halted() || fail(why, "%s", stop_words));
	fine = fine && (hand_arrange(id, what, number) || fail(why, "a window can be given focus, workspace, width, fullscreen, close or order"));
	if (fine) {
		accept(request);
	} else {
		refuse(request, why);
	}
}

/* Shows the owner a place: an element, a box in a view, or a whole window. */
static void do_mark(struct request *request) {
	const struct json *json = &request->json, *at = json_get(json, "at");
	const struct view *view = view_find(get(json, "view", -1));
	struct view saved;
	if (view != NULL) {
		saved = *view;
		view = &saved;
	}
	uint32_t window = view != NULL ? view->window : (uint32_t)get(json, "window", 0);
	char why[why_most] = "";
	if (hands_stopped()) {
		refuse(request, status_words(STOPPED));
		return;
	}
	if (json_true(json_get(json, "clear"), false)) {
		hands_unmark(window);
		accept(request);
		return;
	}
	bool fine = window != 0 || fail(why, "mark what? A window or a view has to be named");
	fine = fine && (!is_own(window) || fail(why, "%s", own_words));
	struct held *held = fine ? hold(window) : NULL;
	double box[4] = {0, 0, held != NULL ? held->width : 0, held != NULL ? held->height : 0};
	fine = fine && (held != NULL || fail(why, "%s", status_words(GONE)));
	struct json shown;
	if (fine && view != NULL && view->tab >= 0) {
		/* What is marked is the window, so another tab in front would have the mark. */
		fine = ask(&shown, why, "\"do\":\"about\",\"tab\":%.0f", view->tab);
		fine = fine && (json_true(json_get(&shown, "active"), false) || fail(why, "that tab is not in front of its window, so nothing in it can be marked"));
		json_free(&shown);
		held = hold(window);
		fine = fine && (held != NULL || fail(why, "%s", status_words(GONE)));
	}
	if (fine && at != NULL && at->kind == JSON_NUMBER && view != NULL && view->tab >= 0) {
		struct json place;
		fine = ask(&place, why, "\"do\":\"where\",\"tab\":%.0f,\"n\":%.0f", view->tab, at->number);
		held = fine ? hold(window) : NULL;
		if (held != NULL) {
			struct json corner = {.kind = JSON_NULL};
			const struct json *left = json_get(&place, "at");
			fine = in_window(held, left != NULL ? left : &corner, &box[0], &box[1]) || fail(why, "it is not in view");
			box[2] = get(&place, "width", 0) / scale_of(held, &place);
			box[3] = get(&place, "height", 0) / scale_of(held, &place);
		}
		json_free(&place);
	} else if (fine && at != NULL && at->kind == JSON_NUMBER && view != NULL && view->native != NULL) {
		fine = (at->number >= 1 && at->number <= UINT_MAX && trunc(at->number) == at->number) ||
			fail(why, "an accessibility reference must be a whole number from this view");
		fine = fine && native_region(window, view->native, (unsigned)at->number, box, why);
	} else if (fine && json_count(at) == 4 && view != NULL && !view->pictured) {
		fine = fail(why, no_picture, view->number);
	} else if (fine && json_count(at) == 4 && view != NULL) {
		double whole[4] = {view->x, view->y, view->width, view->height};
		if (view->tab >= 0 && view->whole_width == 0) {
			/* Of a page: its place in the window is asked for. */
			struct json look;
			fine = ask(&look, why, "\"do\":\"look\",\"tab\":%.0f,\"show\":\"none\"", view->tab);
			held = hold(window);
			if (fine && held != NULL) {
				double scale = scale_of(held, &look), ratio = get(&look, "ratio", 1) / scale;
				double across = get(&look, "width", 0) * ratio / 1000, down = get(&look, "height", 0) * ratio / 1000;
				whole[0] = get(&look, "left", 0) / scale - shadow_of(held->width, scale, &look, "outerWidth") + view->x * across;
				whole[1] = get(&look, "top", 0) / scale - shadow_of(held->height, scale, &look, "outerHeight") + view->y * down;
				whole[2] = view->width * across;
				whole[3] = view->height * down;
			}
			json_free(&look);
		}
		for (int i = 0; i < 4; i++) {
			box[i] = json_number(json_at(at, i), 0) * whole[i % 2 + 2] / 1000 + (i < 2 ? whole[i] : 0);
		}
	} else if (fine && at != NULL && at->kind != JSON_NULL) {
		fine = fail(why, "\"at\" is a reference from a view, or a box [x, y, width, height] in 0 to 1000 of a view");
	}
	if (fine && (!halted() || fail(why, "%s", stop_words)) &&
			good(hand_mark(window, marks_next++ % marks_most, box[0], box[1], box[2], box[3]), why)) {
		accept(request);
	} else {
		refuse(request, why);
	}
}

/* A picture of what is around the place, and where in that the place is. No conversation knows what stands in it. */
static void picked_picture(uint32_t window, int x, int y, struct text *line) {
	struct held *held = hold(window);
	char why[why_most] = "";
	if (held == NULL) {
		return;
	}
	enum { around = 400 };
	double part[4] = {fmax(0, x * 1000.0 / held->width - around / 2.0), fmax(0, y * 1000.0 / held->height - around / 2.0), around, around};
	struct view *view = view_new(window, -1);
	unsigned number = view->number;
	struct text shown = {0};
	if (!window_picture(view, part, &shown, why)) {
		line_string(line, "blind", why);
	} else if ((view = view_find(number)) != NULL) {
		text_add(line, shown.data, shown.length);
		text_format(line, ",\"spot\":[%.0f,%.0f]", (x - view->x) * 1000 / view->width, (y - view->y) * 1000 / view->height);
		for (size_t i = 0; i < talks_kept; i++) {
			if (talks[i] != NULL) {
				rules_unread(talks[i]->rules, PRIVATE);
			}
		}
	}
	text_clear(&shown);
}

static void picked_native(uint32_t window, int x, int y, struct text *line) {
	struct surface_observation identity;
	char *title, where[300], why[why_most];
	struct native_view *native = NULL;
	if (!native_window(window, &identity, &title, where, why)) {
		return;
	}
	bool read = native_look(window, title, &identity, NULL, &native, NULL, 0, why);
	free(title);
	const char *name = read ? native_pick(native, x, y, line) : NULL;
	if (name != NULL) {
		struct view *view = view_new(window, -1);
		view->native = native;
		view->surface = native_view_surface(native);
		view->made = ++moments;
		text_format(line, ",\"view\":%u", view->number);
		struct text words = {0};
		text_format(&words, "1. %s", name);
		line_string(line, "line", words.data);
		all_read(where, PRIVATE, name);
		text_clear(&words);
	} else {
		native_view_free(native);
	}
}

static void do_pick(struct request *request) {
	int x, y;
	uint32_t window = hand_pick(&x, &y);
	struct text line = {0};
	if (window != 0 && is_own(window)) {
		refuse(request, own_words);
		return;
	}
	struct held *held = window != 0 ? hold(window) : NULL;
	if (held == NULL) {
		refuse(request, "the owner pointed at nothing");
		return;
	}
	line_begin(&line, request, true);
	text_format(&line, ",\"window\":%u,\"at\":[%.0f,%.0f]", window, x * 1000.0 / held->width, y * 1000.0 / held->height);
	double tab = -1;
	char why[why_most];
	struct json page;
	if (is_firefox(window) && tab_in_front(window, &tab, why) && ask(&page, why, "\"do\":\"look\",\"tab\":%.0f,\"show\":\"none\"", tab)) {
		held = hold(window);
		double scale = held != NULL ? scale_of(held, &page) : 1, ratio = get(&page, "ratio", 1);
		double shadow_x = held != NULL ? shadow_of(held->width, scale, &page, "outerWidth") : 0;
		double shadow_y = held != NULL ? shadow_of(held->height, scale, &page, "outerHeight") : 0;
		char *address = strdup(words_of(&page, "address"));
		json_free(&page);
		text_format(&line, ",\"tab\":%.0f", tab);
		if (ask(&page, why, "\"do\":\"number\",\"tab\":%.0f,\"x\":%.2f,\"y\":%.2f", tab, (x + shadow_x) * scale / ratio,
				(y + shadow_y) * scale / ratio)) {
			const char *words = json_string(json_get(&page, "line"), NULL);
			if (words != NULL) {
				line_string(&line, "line", words);
				all_read(address != NULL ? address : "", rules_privacy(address != NULL ? address : "", false, false, true), words);
				text_format(&line, ",\"view\":%u", view_new(window, tab)->number);
			}
			json_free(&page);
		}
		free(address);
	} else if (tab == -1) {
		picked_native(window, x, y, &line);
	}
	/* Of a private window there is none. */
	if (strcmp(words_of(&request->json, "show"), "picture") == 0 && tab != tab_hidden) {
		picked_picture(window, x, y, &line);
	}
	text_put(&line, "}");
	answer(request, &line);
}

/* The owner points at something in a page, in the tab that is in front: the add-on shows them what is under the pointer, and says
 * what they click (point.c). Their page comes to the front. */
static void do_point(struct request *request) {
	struct json place;
	char why[why_most] = "";
	if (json_true(json_get(&request->json, "end"), false)) {
		point_stop();
		accept(request);
		return;
	}
	point_begun(true);
	if (!ask(&place, why, "\"do\":\"point\"")) {
		point_begun(false);
		/* Firefox has the add-on from before an update until it is started again. */
		refuse(request, strstr(why, "is not a function") != NULL ? "Firefox still runs the add-on from before the last update: start Firefox again" : why);
		return;
	}
	uint32_t window = page_window(get(&place, "window", -1));
	double tab = get(&place, "tab", -1);
	json_free(&place);
	if (window != 0) {
		hand_arrange(window, "focus", 0);
	}
	struct text line = {0};
	line_begin(&line, request, true);
	text_format(&line, ",\"tab\":%.0f,\"window\":%u}", tab, window);
	answer(request, &line);
}

static void do_copied(struct request *request) {
	uint32_t window;
	const char *copied = hands_copied(&window);
	if (copied == NULL || hands_clip_owner(false) != work_writer()) {
		refuse(request, "nothing was copied yet in this conversation");
		return;
	}
	unsigned version = hands_clip_version();
	if (is_own(window)) {
		refuse(request, own_words);
		return;
	}
	if (version != hands_clip_version()) {
		refuse(request, "the agent clipboard changed: copy again");
		return;
	}
	char *text = strdup(copied);
	bool known = clip_from.copies == hands_copies() && clip_from.where != NULL;
	rules_read(rules_here(), known ? clip_from.where : "window:", known ? clip_from.privacy : PRIVATE, text != NULL ? text : "");
	struct text line = {0};
	line_begin(&line, request, true);
	line_string(&line, "text", text);
	text_put(&line, "}");
	free(text);
	answer(request, &line);
}

static bool controls(const struct request *control, const struct request *other) {
	return control->control == CONTROL_STOP_ALL || control->control == CONTROL_RESUME ||
		((control->control == CONTROL_STOP || control->control == CONTROL_FORGET) &&
		 strcmp(words_of(&control->json, "talk"), words_of(&other->json, "talk")) == 0);
}

/* The browser acknowledges cancellation of work that has already left the helper. */
static void do_control(struct request *request) {
	if (request->control == CONTROL_RESUME) {
		if (request->stopped || request->stop_generation != stop_generation) {
			refuse(request, stop_words);
			return;
		}
		hands_resume();
		accept(request);
		return;
	}
	char why[why_most] = "";
	bool fine = true;
	if (page_here()) {
		struct text line = {0};
		struct json reply;
		text_format(&line, "{\"do\":\"%s\"", request->control == CONTROL_FORGET ? "forget" : "stop");
		if (request->control == CONTROL_STOP_ALL) {
			text_put(&line, ",\"all\":true");
		} else {
			line_string(&line, "scope", words_of(&request->json, "talk"));
		}
		fine = page_ask(&line, answer_limit, &reply, why);
		json_free(&reply);
	}
	for (;;) {
		bool more = false;
		for (const struct request *other = requests; other != request; other = other->next) {
			more = more || (other->stopped && controls(request, other));
		}
		if (!more) {
			break;
		}
		wait_above(&requests_done, requests_done, 1000);
	}
	if (request->control != CONTROL_STOP_ALL) {
		if (fine) {
			accept(request);
		} else {
			refuse(request, why);
		}
	}
}

/* What the owner shows and waits for (show.c), which is about no conversation. */
static void do_shown(struct request *request) {
	char why[why_most] = "";
	struct text line = {0};
	line_begin(&line, request, true);
	bool (*does)(const struct json *json, struct text *line, char *why) = strcmp(request->verb, "note") == 0 ? show_note :
		strcmp(request->verb, "watch") == 0 ? show_watch : show_unwatch;
	if (does(&request->json, &line, why)) {
		text_put(&line, "}");
		answer(request, &line);
	} else {
		text_clear(&line);
		refuse(request, why);
	}
}

/* --- Requests ------------------------------------------------------------------------------------------ */

static const struct {
	const char *verb;
	void (*work)(struct request *request);
} verbs[] = {
	{"windows", do_windows}, {"tabs", do_tabs}, {"open", do_open}, {"look", do_look}, {"inspect", do_inspect}, {"act", do_act},
	{"arrange", do_arrange}, {"mark", do_mark}, {"pick", do_pick}, {"point", do_point}, {"copied", do_copied},
	{"may", do_may},
	{"note", do_shown}, {"watch", do_shown}, {"unwatch", do_shown},
};

/* What a request is about. A tab is in a window; only to look at one is nothing to that. */
static void about_what(struct request *request) {
	const struct json *json = &request->json;
	const struct view *view = view_find(get(json, "view", -1));
	request->tab = view != NULL ? view->tab : get(json, "tab", -1);
	request->window = view != NULL ? view->window : (uint32_t)get(json, "window", 0);
	if (request->tab >= 0 && strcmp(request->verb, "look") == 0) {
		request->window = 0;
	}
}

static void request_end(struct request *request) {
	struct request **at = &requests;
	while (*at != request) {
		at = &(*at)->next;
	}
	*at = request->next;
	requests_done++;
	if (request->talk != NULL && --request->talk->requests == 0 && request->talk->forgotten) {
		talk_free(request->talk);
	}
	text_clear(&request->agreed);
	native_view_free(request->native);
	json_free(&request->json);
	free(request);
}

static void control_run(void *data) {
	for (;;) {
		struct request *request = requests;
		while (request != NULL && request->control == CONTROL_NONE) {
			request = request->next;
		}
		if (request == NULL) {
			break;
		}
		do_control(request);
		request_end(request);
	}
	controlling = false;
}

static void request_run(void *data) {
	struct request *request = data;
	current = request;
	halt_with(&request->stopped);
	while (!halted()) {
		bool turn = true;
		for (const struct request *other = requests; other != request; other = other->next) {
			turn = turn && !controls(other, request) && !in_the_way(request, other);
		}
		if (turn) {
			request->running = true;
			break;
		}
		wait_above(&requests_done, requests_done, 1000);
	}
	const struct view *view = view_find(get(&request->json, "view", -1));
	request->native = view != NULL ? native_view_keep(view->native) : NULL;
	bool known_verb = false;
	for (size_t i = 0; i < LENGTH(verbs) && !halted(); i++) {
		if (strcmp(request->verb, verbs[i].verb) == 0) {
			known_verb = true;
			verbs[i].work(request);
		}
	}
	if (!known_verb) {
		refuse(request, "there is nothing of that name to do");
	}
	halt_with(NULL);
	current = NULL;
	request_end(request);
}

/* A text that the model has from somebody else. */
static bool take_read(struct talk *talk, const struct json *json, char *why) {
	const char *text = json_string(json_get(json, "text"), NULL), *privacy = json_string(json_get(json, "privacy"), NULL);
	enum privacy is = privacy != NULL && strcmp(privacy, "open") == 0 ? OPEN : PRIVATE;
	if (text == NULL) {
		return fail(why, "read what? There is no text");
	}
	if (json_get(json, "privacy") != NULL && (privacy == NULL || (is == PRIVATE && strcmp(privacy, "private") != 0))) {
		return fail(why, "privacy is \"open\" or \"private\"");
	}
	return rules_given(talk->rules, words_of(json, "where"), privacy != NULL ? &is : NULL, text) ||
		fail(why, "where is \"file:\" and a path, \"window:\" and an app, \"command\", or an address");
}

/* The owner's words. Those that say so begin a conversation. */
static bool take_job(struct talk *talk, const char *name, const struct json *json, char *why) {
	if (talk == NULL && (talk = talk_new(name)) == NULL) {
		return fail(why, "there is no memory left");
	}
	rules_said(talk->rules, words_of(json, "said"), json_true(json_get(json, "new"), false));
	if (words_of(json, "began")[0] != '\0') {
		rules_began(talk->rules, words_of(json, "began"), true);
	}
	return true;
}

/* What is judged by what the conversation is about, and what goes on with one: not without that. */
static bool needs_talk(const char *verb, const struct json *json, const char *name) {
	static const char *const judged[] = {"read", "may", "open", "look", "inspect", "act", "copied"};
	return app_is(verb, judged, LENGTH(judged)) || (strcmp(verb, "job") == 0 && !json_true(json_get(json, "new"), false)) ||
		(*name && (strcmp(verb, "arrange") == 0 || strcmp(verb, "mark") == 0));
}

static void enqueue(struct request *request) {
	struct request **at = &requests;
	while (*at != NULL) {
		at = &(*at)->next;
	}
	*at = request;
}

/* Match the scope by name, including work whose rules have left the LRU. */
static void stop_requests(const struct request *control) {
	for (struct request *request = requests; request != control && request != NULL; request = request->next) {
		if ((request->control == CONTROL_NONE || (control->control == CONTROL_STOP_ALL && request->control == CONTROL_RESUME)) &&
				controls(control, request)) {
			request->stopped = true;
		}
	}
}

static void queue_control(struct request *request) {
	enqueue(request);
	if (request->control != CONTROL_RESUME) {
		stop_requests(request);
	}
	if (!controlling && !(controlling = work_begin_control(control_run, NULL))) {
		if (request->control != CONTROL_STOP_ALL) {
			refuse(request, "could not start desktop cancellation");
		}
		request_end(request);
	}
}

void work_line(const char *text, size_t length) {
	struct request *request = calloc(1, sizeof(*request));
	if (request == NULL || !json_parse(text, length, &request->json) || request->json.kind != JSON_OBJECT) {
		if (request != NULL) {
			text_clear(&request->agreed);
			json_free(&request->json);
		}
		free(request);
		app_event("{\"id\":null,\"ok\":false,\"why\":\"that is no line of JSON with an object\"}");
		return;
	}
	const struct json *json = &request->json;
	request->id = get(json, "id", 0);
	request->verb = words_of(json, "do");
	bool now = true, fine = true;
	char why[why_most] = "";
	const char *name = words_of(json, "talk");
	bool forget = strcmp(request->verb, "forget") == 0;
	request->control = forget ? CONTROL_FORGET : strcmp(request->verb, "stop") == 0 ? CONTROL_STOP :
		strcmp(request->verb, "resume") == 0 ? CONTROL_RESUME : CONTROL_NONE;
	bool job = strcmp(request->verb, "job") == 0, needs = needs_talk(request->verb, json, name);
	struct talk *talk = needs || job || forget ? talk_find(name) : NULL;
	if (strlen(name) > talk_name_most) {
		fine = fail(why, "\"talk\" has at most %d bytes", talk_name_most);
	} else if (needs && talk == NULL) {
		struct text line = {0};
		line_begin(&line, request, false);
		line_string(&line, "why", "nothing was said in this conversation yet, or it is no longer remembered");
		text_put(&line, ",\"lost\":true}");
		app_say(&line);
		text_clear(&request->agreed);
		json_free(&request->json);
		free(request);
		return;
	} else if (strcmp(request->verb, "read") == 0) {
		fine = take_read(talk, json, why);
	} else if (job) {
		fine = take_job(talk, name, json, why);
	} else if (request->control == CONTROL_RESUME && get(json, "stopGeneration", stop_generation) != stop_generation) {
		fine = fail(why, "%s", stop_words);
	} else if (strcmp(request->verb, "yes") == 0) {
		for (struct wait_yes *question = questions; question != NULL; question = question->next) {
			if (question->number == get(json, "ask", 0)) {
				question->yes = json_true(json_get(json, "is"), false);
				question->done = true;
			}
		}
	} else {
		now = false;
	}
	if (now) {
		if (fine) {
			accept(request);
		} else {
			refuse(request, why);
		}
		text_clear(&request->agreed);
		json_free(&request->json);
		free(request);
		return;
	}
	request->tab = -1;
	if (request->control != CONTROL_NONE) {
		request->stop_generation = stop_generation;
		if (forget && talk != NULL) {
			talk_forget(talk);
		}
		queue_control(request);
		return;
	}
	about_what(request);
	request->talk = talk;
	if (talk != NULL) {
		talk->requests++;
	}
	enqueue(request);
	if (!work_begin(request_run, request)) {
		refuse(request, "too much is asked for at once");
		request_end(request);
	}
}

static void summoned_run(void *data) {
	uint32_t window = (uint32_t)(uintptr_t)data;
	/* The owner waits for the app, and Firefox may take its time: first what is known, then the page. */
	app_event("{\"event\":\"summoned\",\"window\":%u}", window);
	double tab;
	char why[why_most];
	if (window == 0 || !is_firefox(window) || page_missing() || !tab_in_front(window, &tab, why)) {
		return;
	}
	struct text line = {0};
	struct json answer;
	text_format(&line, "{\"event\":\"summoned\",\"window\":%u,\"tab\":%.0f", window, tab);
	if (ask(&answer, why, "\"do\":\"selected\",\"tab\":%.0f", tab)) {
		const char *selected = words_of(&answer, "selected");
		if (selected[0] != '\0') {
			line_string(&line, "selected", selected);
		}
		json_free(&answer);
	}
	text_put(&line, "}");
	app_say(&line);
}

void work_summoned(uint32_t window) {
	work_begin(summoned_run, (void *)(uintptr_t)window);
}

void work_stopped(void) {
	stop_generation++;
	struct request *stop = calloc(1, sizeof(*stop));
	if (stop != NULL) {
		stop->control = CONTROL_STOP_ALL;
		queue_control(stop);
	} else {
		stop_requests(&(const struct request){.control = CONTROL_STOP_ALL});
	}
	for (struct wait_yes *question = questions; question != NULL; question = question->next) {
		question->done = true;
	}
	point_stop();
	app_event("{\"event\":\"stopped\",\"stopGeneration\":%u}", stop_generation);
}

void work_close(void) {
	point_close();
	work_page_gone();
	for (size_t i = 0; i < views_kept; i++) {
		native_view_free(views[i].native);
		views[i].native = NULL;
	}
	for (size_t i = 0; i < talks_kept; i++) {
		if (talks[i] != NULL) {
			talk_forget(talks[i]);
		}
	}
	for (size_t i = 0; i < typed_kept; i++) {
		shell_line_clear(&typed[i].line);
	}
	free(clip_from.where);
	show_close();
	mime_close();
}

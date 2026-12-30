/*
 * The owner points at something in a page (docs/agent.md, `point`): what the add-on says of it, unasked, goes to the app.
 * Here it only becomes known to every conversation as something that was read. What was clicked, and the picture of it, is
 * the add-on's to find out (firefox/what.js, pointing.js).
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>

#include "agent.h"

/* What the add-on said, the oldest first: page_window() waits, and a second click is not to be told before the first. */
static struct said { struct said *next; struct json line; } *said;
static bool telling;
static bool pointing; /* from when it began until the add-on says that it is over */

static const char *words_of(const struct json *json, const char *key) {
	return json_string(json_get(json, key), "");
}

/* Every string in it, a line each. */
static void words_put(struct text *all, const struct json *json) {
	if (json == NULL) {
		return;
	}
	if (json->kind == JSON_STRING) {
		text_put(all, json->string);
		text_put(all, "\n");
	}
	for (size_t i = 0; i < json->count; i++) {
		words_put(all, &json->children[i]);
	}
}

static void member(struct text *line, const char *key, const struct json *value) {
	if (value != NULL) {
		text_format(line, ",\"%s\":", key);
		text_value(line, value);
	}
}

static void pointed(const struct json *json, struct text *line) {
	const char *address = words_of(json, "address"), *frame = words_of(json, "frame");
	const struct json *picture = json_get(json, "picture");
	bool pictured = picture_good(words_of(picture, "png"));
	struct text all = {0};
	text_put(&all, words_of(json, "title"));
	text_put(&all, "\n");
	words_put(&all, json_get(json, "thing"));
	text_put(&all, words_of(json, "seen"));
	work_shown(frame[0] != '\0' ? frame : address, all.data, false);
	/* What stands around the frame is the page's own. */
	work_shown(address, words_of(json, "around"), pictured && json_true(json_get(json, "drawn"), true));
	text_clear(&all);
	member(line, "more", json_get(json, "more"));
	member(line, "count", json_get(json, "count"));
	member(line, "frame", json_get(json, "frame"));
	member(line, "thing", json_get(json, "thing"));
	if (pictured) {
		member(line, "picture", picture);
	} else {
		member(line, "blind", json_get(json, "blind"));
	}
}

static void tell(const struct json *json) {
	bool of_place = strcmp(words_of(json, "event"), "pointed") == 0;
	struct text line = {0};
	text_format(&line, "{\"event\":\"%s\"", of_place ? "pointed" : "point");
	member(&line, "is", json_get(json, "is"));
	member(&line, "how", json_get(json, "how"));
	const struct json *tab = json_get(json, "tab");
	if (tab != NULL) {
		member(&line, "tab", tab);
		text_format(&line, ",\"window\":%u", page_window(json_number(json_get(json, "window"), -1)));
		member(&line, "title", json_get(json, "title"));
		member(&line, "address", json_get(json, "address"));
	}
	if (of_place) {
		pointed(json, &line);
	} else if (tab != NULL) {
		work_shown(words_of(json, "address"), words_of(json, "title"), false);
	}
	text_put(&line, "}");
	app_say(&line);
}

static void tell_all(void *data) {
	while (said != NULL) {
		struct said *first = said;
		said = first->next;
		tell(&first->line);
		json_free(&first->line);
		free(first);
	}
	telling = false;
}

void point_said(struct json *line) {
	const char *event = words_of(line, "event");
	struct said *one = strcmp(event, "pointed") == 0 || strcmp(event, "point") == 0 ? calloc(1, sizeof(*one)) : NULL;
	if (one == NULL) {
		json_free(line);
		return;
	}
	if (strcmp(event, "point") == 0 && strcmp(words_of(line, "is"), "over") == 0) {
		pointing = false;
	}
	one->line = *line;
	struct said **at = &said;
	while (*at != NULL) {
		at = &(*at)->next;
	}
	*at = one;
	if (!telling) {
		telling = work_begin(tell_all, NULL);
	}
}

void point_begun(bool is) {
	pointing = is;
}

void point_lost(void) {
	if (pointing) {
		pointing = false;
		app_event("{\"event\":\"point\",\"is\":\"over\",\"how\":\"gone\"}");
	}
}

void point_stop(void) {
	if (page_here()) {
		struct text line = {0};
		text_put(&line, "{\"id\":0,\"do\":\"point\",\"end\":true}");
		page_tell(&line);
	}
}

void point_close(void) {
	while (said != NULL) {
		struct said *first = said;
		said = first->next;
		json_free(&first->line);
		free(first);
	}
}

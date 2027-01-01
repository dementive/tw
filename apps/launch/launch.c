/*
 * tw-launch: starts installed programs. A box in the middle of the screen;
 * type part of a program's name, Return starts the one picked out. The
 * programs are those of the desktop entries in the usual places, the ones
 * started most often first among equal matches.
 *
 * tw starts it for Mod+D, and it is gone again once it has started something
 * or Escape is pressed; pressed again while it is open, the key closes it.
 *
 *   tw-launch                  pick a program and start it
 *   tw-launch --dmenu [-p P]   pick one of the lines on stdin and print it,
 *                              as dmenu does; P is said in front of what you
 *                              type. xdg-desktop-portal-wlr asks with it
 *                              which screen or window to share
 *   -d                         say what it does, on stderr
 *
 * Keys: type to narrow the list; Up, Down, Tab, Ctrl+P, Ctrl+N, Page_Up and
 * Page_Down to move; BackSpace, Ctrl+BackSpace or Ctrl+W (a word), Ctrl+U
 * (all) to take back; Return to start; Escape or Ctrl+C to leave. A click on
 * a program starts it, the wheel moves through the list.
 *
 * No icons, no translated names, no actions of an entry: names and what kind
 * of program each is, drawn with fontconfig and FreeType (apps/common).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

#include "length.h"
#include "utf8.h"
#include "desktop.h"
#include "file.h"
#include "box.h"
#include "config.h"
#include "draw.h"
#include "proc.h"
#include "once.h"
#include "say.h"

static bool dmenu;
static const char *prompt_text = prompt;

_Noreturn static void die(const char *why) {
	fprintf(stderr, "tw-launch: %s\n", why);
	exit(1);
}

static char *copy(const char *text) {
	char *copied = strdup(text);
	if (copied == NULL) {
		die("out of memory");
	}
	return copied;
}

/* --- The programs ------------------------------------------------------------ */

/* A program to start, or with --dmenu a line to pick. */
struct entry {
	char *id;      /* desktop file ID ("org.gnome.Nautilus.desktop"); NULL with --dmenu */
	char *file;    /* where it was read; NULL with --dmenu */
	char *name;    /* what is shown and matched; with --dmenu the line */
	char *generic; /* the kind of program ("Web Browser"), or NULL */
	char *keywords; /* more words to be found by ("internet;www;"), or NULL */
	char *exec;    /* the command line, as the entry gives it */
	char *path;    /* the directory to start it in, or NULL */
	bool terminal, gpu;
	bool shown;    /* false: an entry that hides one of its ID further on */
	int uses;      /* how often it was started from here */
	int score;     /* how well it matches what is typed; 0: not at all */
};

static struct entry *entries;
static size_t entry_count, entry_capacity;

static struct entry *entry_add(void) {
	if (entry_count == entry_capacity) {
		entry_capacity = entry_capacity == 0 ? 256 : entry_capacity * 2;
		entries = realloc(entries, entry_capacity * sizeof(*entries));
		if (entries == NULL) {
			die("out of memory");
		}
	}
	struct entry *entry = &entries[entry_count++];
	*entry = (struct entry){0};
	return entry;
}

/* Keep indices, since adding another desktop file can move entries. The
 * table lasts only through desktop and usage file loading. */
static size_t *ids, id_room;

static size_t id_slot(const char *id) {
	size_t hash = 5381;
	for (const char *at = id; *at; at++) {
		hash = hash * 33 + (unsigned char)*at;
	}
	size_t slot = hash & (id_room - 1);
	while (ids[slot] && strcmp(entries[ids[slot] - 1].id, id)) {
		slot = (slot + 1) & (id_room - 1);
	}
	return slot;
}

static void entry_read(const struct desktop_entry *app, void *data) {
	(void)data;
	if (entry_count * 2 >= id_room) {
		id_room = id_room ? id_room * 2 : 256;
		free(ids);
		ids = calloc(id_room, sizeof(*ids));
		if (!ids) {
			die("out of memory");
		}
		for (size_t i = 0; i < entry_count; i++) {
			ids[id_slot(entries[i].id)] = i + 1;
		}
	}
	size_t slot = id_slot(app->id);
	if (ids[slot]) {
		return;
	}
	struct entry *entry = entry_add();
	entry->id = copy(app->id);
	ids[slot] = entry_count;
	if (app->shown) {
		entry->shown = true;
		entry->file = copy(app->file);
		entry->name = copy(app->name);
		entry->exec = copy(app->exec);
		entry->generic = app->generic != NULL ? copy(app->generic) : NULL;
		entry->keywords = app->keywords != NULL ? copy(app->keywords) : NULL;
		entry->path = app->path != NULL ? copy(app->path) : NULL;
		entry->terminal = app->terminal;
		entry->gpu = app->gpu;
	}
}

/* With --dmenu: the lines on stdin. */
static void lines_read(void) {
	char *line = NULL;
	size_t size = 0;
	ssize_t length;
	while ((length = getline(&line, &size, stdin)) >= 0) {
		if (length && line[length - 1] == '\n') {
			line[length - 1] = '\0';
		}
		if (line[0] != '\0') {
			struct entry *entry = entry_add();
			entry->name = copy(line);
			entry->shown = true;
		}
	}
	free(line);
}

/* --- How often each was started ---------------------------------------------- */

/* A line "<uses> <ID>" for each program started from here, in the user's
 * cache directory. Programs no longer installed drop out of it. */
static bool uses_path(char *path, size_t size) {
	return file_home_path(path, size, "XDG_CACHE_HOME", ".cache", "tw-launch");
}

static void uses_read(void) {
	char path[4096];
	FILE *stream = uses_path(path, sizeof(path)) ? fopen(path, "re") : NULL;
	if (stream == NULL) {
		return;
	}
	char *line = NULL;
	size_t size = 0;
	while (getline(&line, &size, stream) >= 0) {
		line[strcspn(line, "\n")] = '\0';
		char *id;
		long uses = strtol(line, &id, 10);
		if (id == line || *id != ' ' || uses <= 0 || uses > INT_MAX) {
			continue;
		}
		size_t index = ids ? ids[id_slot(id + 1)] : 0; /* the rest of the line: a name may have spaces */
		if (index) {
			entries[index - 1].uses = (int)uses;
		}
	}
	free(line);
	fclose(stream);
}

/* Counts one more start of `started` and writes the file anew. */
static void uses_write(struct entry *started) {
	char path[4096];
	struct file_write file;
	if (!uses_path(path, sizeof(path)) || !file_write_open(&file, path, 0666)) {
		return;
	}
	started->uses++;
	for (size_t i = 0; i < entry_count; i++) {
		if (entries[i].uses > 0 && entries[i].shown) {
			fprintf(file.stream, "%d %s\n", entries[i].uses, entries[i].id);
		}
	}
	if (!file_write_close(&file)) {
		say("cannot write %s: %s", path, strerror(errno));
	}
}

/* --- Matching ---------------------------------------------------------------- */

static char query[256]; /* what is typed */
static size_t query_length;
static size_t *order;   /* stable tie order for every query */
static size_t *matches; /* indices into entries, best first */
static size_t match_count;
static size_t selected; /* in `matches`: what Return starts */
static size_t first;    /* in `matches`: the one shown at the top */

static bool word_start(const char *text, const char *at) {
	if (at == text) {
		return true;
	}
	char before = at[-1];
	return !(before >= 'a' && before <= 'z') && !(before >= 'A' && before <= 'Z') &&
		!(before >= '0' && before <= '9');
}

/* How well `text` matches the query: 4 it begins with it, 3 a word in it
 * does, 2 it holds it, 1 it holds its characters in order; 0 not at all.
 * Upper and lower case are the same. */
static int match_text(const char *text) {
	if (text == NULL || !*text) {
		return 0;
	}
	if (strncasecmp(text, query, query_length) == 0) {
		return 4;
	}
	int found = 0;
	for (const char *at = strcasestr(text + 1, query); at != NULL; at = strcasestr(at + 1, query)) {
		if (word_start(text, at)) {
			return 3;
		}
		found = 2;
	}
	if (found > 0) {
		return found;
	}
	const char *wanted = query;
	for (const char *at = text; *at != '\0' && *wanted != '\0'; at++) {
		char a = *at, b = *wanted;
		if ((a >= 'A' && a <= 'Z' ? a + 32 : a) == (b >= 'A' && b <= 'Z' ? b + 32 : b)) {
			wanted++;
		}
	}
	return *wanted == '\0' ? 1 : 0;
}

/* The name counts most, then the kind of program and its keywords ("browser"
 * finds Firefox), then the name's characters in order. */
static int entry_score(const struct entry *entry) {
	if (!entry->shown) {
		return 0;
	}
	if (query_length == 0) {
		return 1;
	}
	int name = match_text(entry->name);
	if (name >= 2) {
		return name + 2;
	}
	bool other = (entry->generic && strcasestr(entry->generic, query)) ||
		(entry->keywords && strcasestr(entry->keywords, query));
	return other ? 3 : name == 1 ? 2 : 0;
}

/* Best match first; among equals the most started, then by name. */
static int match_order(const void *a, const void *b) {
	const struct entry *x = &entries[*(const size_t *)a], *y = &entries[*(const size_t *)b];
	if (x->uses != y->uses) {
		return y->uses - x->uses;
	}
	int names = strcasecmp(x->name, y->name);
	return names != 0 ? names : (x > y) - (x < y);
}

static void matches_update(bool appended) {
	static size_t shown;
	if (matches == NULL && entry_count > 0) {
		matches = reallocarray(NULL, entry_count, sizeof(*matches));
		if (!dmenu) {
			order = reallocarray(NULL, entry_count, sizeof(*order));
		}
		if (matches == NULL || (!dmenu && order == NULL)) {
			die("out of memory");
		}
		if (!dmenu) {
			for (size_t i = 0; i < entry_count; i++) {
				if (entries[i].shown) {
					order[shown++] = i;
				}
			}
			qsort(order, shown, sizeof(*order), match_order);
		} else {
			shown = entry_count;
		}
	}
	/* A longer query cannot bring back a name that already failed.
	 * Within each score keep usage order, or stdin order for --dmenu. */
	size_t slots[7] = {0};
	for (size_t i = 0; i < shown; i++) {
		struct entry *entry = &entries[dmenu ? i : order[i]];
		if (!appended || entry->score) {
			entry->score = entry_score(entry);
			slots[entry->score]++;
		}
	}
	match_count = 0;
	for (int score = 6; score > 0; score--) {
		size_t count = slots[score];
		slots[score] = match_count;
		match_count += count;
	}
	for (size_t i = 0; i < shown; i++) {
		size_t index = dmenu ? i : order[i];
		int score = entries[index].score;
		if (score) {
			matches[slots[score]++] = index;
		}
	}
	selected = first = 0;
	if (verbose) {
		fprintf(stderr, "matches %zu:", match_count);
		for (size_t i = 0; i < match_count && i < rows; i++) {
			fprintf(stderr, "%s%s", i == 0 ? " " : "|", entries[matches[i]].name);
		}
		fputc('\n', stderr);
	}
}

/* Moves the selection by `by` (wrapping round at either end when it was
 * there already) and scrolls it into view. */
static void select_by(long by) {
	if (match_count == 0) {
		return;
	}
	long to = (long)selected + by, last = (long)match_count - 1;
	if (to < 0) {
		to = selected == 0 ? last : 0;
	} else if (to > last) {
		to = (long)selected == last ? 0 : last;
	}
	selected = (size_t)to;
	if (selected < first) {
		first = selected;
	} else if (selected >= first + rows) {
		first = selected - rows + 1;
	}
	say("selected %s", entries[matches[selected]].name);
}

/* --- Starting a program ------------------------------------------------------ */

/*
 * Starts the program, in a session of its own so that it outlives this one,
 * with the activation token (if any) that lets its window take the focus.
 * One that wants a terminal gets one, and one that wants the discrete GPU
 * goes through tw-gpu.
 */
static void entry_start(struct entry *entry, const char *token) {
	char **argv = desktop_argv(entry->exec, entry->name, entry->file, NULL, 0);
	if (argv == NULL) {
		say("nothing to run for %s", entry->id);
		return;
	}
	const char *const shell[] = {"/bin/sh", "-c", terminal, "sh"};
	size_t gpu = entry->gpu ? LENGTH(gpu_command) : 0;
	size_t term = entry->terminal ? LENGTH(shell) : 0;
	const char **wrapped = NULL;
	const char *const *command = (const char *const *)argv;
	if (gpu + term > 0) {
		size_t count = 0;
		while (argv[count] != NULL) {
			count++;
		}
		wrapped = calloc(gpu + term + count + 1, sizeof(*wrapped));
		if (wrapped == NULL) {
			die("out of memory");
		}
		memcpy(wrapped, gpu_command, gpu * sizeof(*wrapped));
		memcpy(wrapped + gpu, shell, term * sizeof(*wrapped));
		memcpy(wrapped + gpu + term, argv, count * sizeof(*wrapped));
		command = wrapped;
	}
	if (verbose) {
		fprintf(stderr, "start %s:", entry->id);
		for (const char *const *arg = command; *arg != NULL; arg++) {
			fprintf(stderr, " [%s]", *arg);
		}
		fputc('\n', stderr);
	}

	char activation[2][512];
	const char *env[3] = {NULL};
	if (token != NULL) {
		snprintf(activation[0], sizeof(activation[0]), "XDG_ACTIVATION_TOKEN=%s", token);
		snprintf(activation[1], sizeof(activation[1]), "DESKTOP_STARTUP_ID=%s", token);
		env[0] = activation[0];
		env[1] = activation[1];
	}
	const struct proc_start how = {.directory = entry->path, .env = env, .output = true};
	/* Without the GPU's wrapper where it is not installed, or will not start. */
	bool started = gpu > 0 && proc_found(command[0]) && proc_spawn(command, &how);
	if (started || proc_spawn(command + gpu, &how)) {
		uses_write(entry); /* after: writing it waits for the disk */
	} else {
		fprintf(stderr, "tw-launch: cannot start %s: %s\n", command[gpu], strerror(errno));
	}
	free(wrapped);
	argv_free(argv);
}

/* --- Drawing ----------------------------------------------------------------- */

static bool running = true;
static int status = 1; /* 0 once something was picked */

/* The box's size, in logical pixels: the line typed in and `rows` below it. */
enum { box_height = 2 * border + 2 * padding + row_height * (1 + rows) + padding / 2 };

static void draw(struct picture *picture) {
	font_size_set(box_px(font_size));
	int edge = box_px(border), inside = edge + box_px(padding), row = box_px(row_height);
	int right = picture->width - inside;
	picture_fill(picture, 0, 0, picture->width, picture->height, colour_border);
	picture_fill(picture, edge, edge, picture->width - 2 * edge, picture->height - 2 * edge,
		colour_background);
	int lift = (row - font_line_height()) / 2 + font_ascent();

	/* The line typed in: the prompt, then the end of what is typed that
	 * fits, then the cursor. */
	int x = text_line(picture, inside, right, inside + lift, prompt_text, colour_prompt);
	const char *query_end = query + query_length, *shown = query_end;
	int room = (right - x - box_px(2)) * 64;
	while (shown > query) {
		const char *prev = shown - 1;
		while (prev > query && (*prev & 0xc0) == 0x80) {
			prev--;
		}
		const char *at = prev;
		room -= text_advance(text_character(&at));
		if (room < 0 && shown != query_end) {
			break;
		}
		shown = prev;
	}
	x = text_draw(picture, x, inside + lift, shown, (size_t)(query_end - shown), false, colour_text);
	picture_fill(picture, x + box_px(1), inside + (row - font_line_height()) / 2,
		box_px(2) > 0 ? box_px(2) : 1, font_line_height(), colour_text);

	int top = inside + row + box_px(padding / 2);
	for (size_t i = first; i < match_count && i < first + rows; i++, top += row) {
		const struct entry *entry = &entries[matches[i]];
		bool picked = i == selected;
		if (picked) {
			picture_fill(picture, edge, top, picture->width - 2 * edge, row, colour_selected);
		}
		int end = text_line(picture, inside, right, top + lift, entry->name,
			picked ? colour_selected_text : colour_text);
		/* Its kind, unless that is all its name says ("Bulk Rename"). */
		if (entry->generic != NULL && strcasecmp(entry->generic, entry->name) != 0 &&
				end + box_px(16) < right) {
			text_line(picture, end + box_px(12), right, top + lift, entry->generic, colour_hint);
		}
	}
}

/* --- Picking ----------------------------------------------------------------- */

/* What was picked is started (or with --dmenu printed) once the compositor
 * has made a token from the key or click that picked it. */
static struct entry *picking;

static void finish(const char *token) {
	running = false;
	status = 0;
	box_quit();
	if (dmenu) {
		puts(picking != NULL ? picking->name : query);
		fflush(stdout);
	} else if (picking != NULL) {
		entry_start(picking, token);
	}
}

/* Picks the selected match: Return, or a click. With --dmenu and nothing
 * matching, what is typed is the answer, as with dmenu. */
static void pick(void) {
	if (picking != NULL || !running) {
		return;
	}
	if (match_count == 0 && (!dmenu || query_length == 0)) {
		return;
	}
	picking = match_count > 0 ? &entries[matches[selected]] : NULL;
	if (dmenu) {
		finish(NULL);
	} else {
		box_token(finish);
	}
}

/* Takes back the last character, or with `word` the last word and the
 * spaces after it. */
static void query_erase(bool word) {
	size_t end = query_length;
	while (word && end > 0 && query[end - 1] == ' ') {
		end--;
	}
	do {
		end = utf8_previous(query, end);
	} while (word && end > 0 && query[end - 1] != ' ');
	if (end != query_length) {
		query_length = end;
		query[end] = '\0';
		matches_update(false);
	}
}

static void leave(void) {
	running = false;
	box_quit();
}

static void key(xkb_keysym_t sym, const char *text, bool ctrl, bool alt) {
	box_redraw();
	switch (sym) {
	case XKB_KEY_Escape:
		leave();
		return;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		pick();
		return;
	case XKB_KEY_Up:
	case XKB_KEY_ISO_Left_Tab:
		select_by(-1);
		return;
	case XKB_KEY_Down:
	case XKB_KEY_Tab:
		select_by(+1);
		return;
	case XKB_KEY_Page_Up:
		select_by(-(long)rows);
		return;
	case XKB_KEY_Page_Down:
		select_by(+(long)rows);
		return;
	case XKB_KEY_BackSpace:
		query_erase(ctrl);
		return;
	}
	if (ctrl) {
		switch (sym) {
		case XKB_KEY_c:
		case XKB_KEY_g:
		case XKB_KEY_bracketleft:
			leave();
			break;
		case XKB_KEY_p:
			select_by(-1);
			break;
		case XKB_KEY_n:
			select_by(+1);
			break;
		case XKB_KEY_w:
			query_erase(true);
			break;
		case XKB_KEY_u:
			query_length = 0;
			query[0] = '\0';
			matches_update(false);
			break;
		}
		return;
	}
	size_t length = strlen(text);
	if (alt || length == 0 || query_length + length >= sizeof(query)) {
		return;
	}
	memcpy(query + query_length, text, length + 1);
	query_length += length;
	matches_update(true);
}

/* A click on a match starts it. */
static void click(int x, int y) {
	int top = border + padding + row_height + padding / 2;
	if (y < top) {
		return;
	}
	size_t i = first + (size_t)((y - top) / row_height);
	if (i < match_count && i < first + rows) {
		selected = i;
		box_redraw();
		pick();
	}
}

static void scroll(int x, int y, int steps) {
	select_by(steps);
	box_redraw();
}

/* --- Main -------------------------------------------------------------------- */

static void entries_free(void) {
	for (size_t i = 0; i < entry_count; i++) {
		struct entry *entry = &entries[i];
		char *fields[] = {entry->id, entry->file, entry->name, entry->generic,
			entry->keywords, entry->exec, entry->path};
		for (size_t j = 0; j < LENGTH(fields); j++) {
			free(fields[j]);
		}
	}
	free(entries);
	free(order);
	free(matches);
}

static void usage(const char *name) {
	fprintf(stderr, "usage: %s [-d] [--dmenu [-p prompt]]\n"
		"Starts a program: type part of its name, Return starts it.\n"
		"  --dmenu  pick one of the lines on stdin and print it instead\n"
		"  -p       what is said in front of what you type\n"
		"  -d       say what it does, on stderr\n", name);
	exit(2);
}

int main(int argc, char *argv[]) {
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-d") == 0) {
			verbose = true;
		} else if (strcmp(argv[i], "--dmenu") == 0 || strcmp(argv[i], "-dmenu") == 0) {
			dmenu = true;
		} else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
			prompt_text = argv[++i];
		} else {
			usage(argv[0]);
		}
	}
	if (dmenu) {
		lines_read();
	} else {
		if (!only_one("tw-launch")) {
			return 0;
		}
		desktop_scan(NULL, entry_read, NULL);
		uses_read();
		free(ids);
		ids = NULL;
	}
	matches_update(false);

	static const struct box_app app = {
		.name = "launcher",
		.width = box_width,
		.height = box_height,
		.font = font,
		.draw = draw,
		.key = key,
		.click = click,
		.scroll = scroll,
	};
	if (box_connect(&app)) {
		box_open();
		box_run();
	}
	/* What was asked of the compositor last (a token) is answered by now. */
	box_disconnect();
	entries_free();
	return status;
}

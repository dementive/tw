/*
 * tw-files: a file manager laid out and behaving as Thunar does. This file
 * is the window: the toolbar, the location bar, the side pane, the status
 * bar and what a key or the mouse does; view.c is the folder shown, fs.c what
 * is read from disk, ui.c what is drawn with.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include "length.h"
#include "monotonic.h"
#include "../common/win.h"
#include "bookmarks.h"
#include "files.h"
#include "fs.h"
#include "jump.h"
#include "look.h"
#include "ops.h"
#include "popup.h"
#include "probe.h"
#include "proc.h"
#include "quick.h"
#include "trash.h"
#include "ui.h"
#include "view.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))


/* --- State ------------------------------------------------------------------- */

/* The tabs, and the one shown: every `view->` is the one shown. */
static struct view tabs[tab_max];
static int tab_count = 1;
static int tab_current;
struct view *view = &tabs[0];
char *home;
int width, height;             /* of the window, as drawn last */
static bool side_visible = true;
static int side_size = side_width;
static bool side_rail;         /* collapsed to the icons alone, the names in a tooltip */

static bool editing;           /* the location bar is a text field */
static struct field location;
static bool searching;         /* ... and it looks for files below the folder shown, not for a folder */
/* While it is: the folders it offers for what is typed. */
static struct jump location_index;
static char *location_found[10];
static size_t location_found_count;
static int location_sel = -1;  /* the one chosen with the arrows or the pointer, or -1 */
static bool typing;            /* letters typed in the view are being looked for */
static struct field typeahead;
static char message[256];      /* what went wrong, in the status bar, for a few seconds */
static char *title_shown;

/* The side pane. */
struct place {
	char *label;
	char *path;     /* NULL for a heading */
	const char *icon;
	bool pinned;    /* from the bookmarks file: can be renamed and let go of */
};
static struct place *places_list;
static size_t places_count;
static bool trash_full;        /* there is something in a trash */

/* Pointer. */
enum drag {
	DRAG_NONE,
	DRAG_BAND,      /* a rubber band over the entries */
	DRAG_SIDE,      /* the edge of the side pane */
};
static enum drag dragging;
int pointer_x = -1, pointer_y = -1;
static int band_x, band_y;     /* where the band began, in the view's whole length */
static bool band_keeps;        /* what was selected when it began stays so: Ctrl was held */
static uint32_t click_id;      /* the entry last clicked, for a double click; 0: none */
static long long click_time;


/* --- Time -------------------------------------------------------------------- */

/* One timer for the window, shared: what is due soonest is what it is set to. */
static long long due[TIMER_COUNT];

static void timers_arm(void) {
	long long next = 0;
	for (int i = 0; i < TIMER_COUNT; i++) {
		if (due[i] != 0 && (next == 0 || due[i] < next)) {
			next = due[i];
		}
	}
	win_timer(next == 0 ? 0 : (int)MAX(1, next - now_ms()));
}

void timer_set(enum timer which, int ms) {
	due[which] = ms > 0 ? now_ms() + ms : 0;
	timers_arm();
}

/* --- Folders ----------------------------------------------------------------- */

static int watch_fd = -1, watch_id = -1;

static void watch_folder(void) {
	if (watch_fd < 0) {
		return;
	}
	char *where = NULL;
	if (view->folder.trash) {
		/* The home trash's info folder: it changes with every thing trashed. */
		char *trash = trash_home();
		where = trash != NULL ? path_join(trash, "info") : NULL;
		free(trash);
	} else if (view->folder.path != NULL) {
		where = strdup(view->folder.path);
	}
	int id = -1;
	if (where != NULL) {
		id = inotify_add_watch(watch_fd, where, IN_CREATE | IN_DELETE | IN_MOVED_FROM |
			IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR);
	}
	free(where);
	/* Added again, the same folder keeps its watch: taken away first, the end of
	 * the old one would wake the window each time it is read. */
	if (watch_id >= 0 && watch_id != id) {
		inotify_rm_watch(watch_fd, watch_id);
	}
	watch_id = id;
}

static void watch_ready(void) {
	char buffer[4096] __attribute__((aligned(8)));
	bool any = false;
	for (ssize_t got; (got = read(watch_fd, buffer, sizeof(buffer))) > 0;) {
		const struct inotify_event *event;
		for (char *at = buffer; at < buffer + got; at += sizeof(*event) + event->len) {
			event = (const struct inotify_event *)at;
			/* Not what is still said of a folder shown before, the end of
			 * its watch among it. */
			any = any || event->wd == watch_id || (event->mask & IN_Q_OVERFLOW) != 0;
		}
	}
	/* A burst of changes is one reload, a moment after the first. */
	if (any && due[TIMER_RELOAD] == 0) {
		timer_set(TIMER_RELOAD, reload_ms);
	}
}

void message_set(const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(message, sizeof(message), format, args);
	va_end(args);
	timer_set(TIMER_MESSAGE, 5000);
	win_redraw();
}

static void title_update(void) {
	const char *name = view->folder.path != NULL ? path_base(view->folder.path) : "Files";
	if (title_shown == NULL || strcmp(title_shown, name) != 0) {
		free(title_shown);
		title_shown = strdup(name);
		win_title(name);
	}
}

void title_restore(void) {
	free(title_shown);
	title_shown = NULL;
	title_update();
}

/* --- Asked of the filesystem -------------------------------------------------- */

/* What only some drive's say-so can tell is asked beside the window
 * (probe.h): one that does not answer leaves it unsaid and holds up nothing. */
static struct probe space_probe = PROBE_INIT, trash_probe = PROBE_INIT, pins_probe = PROBE_INIT;
static char *space_path;       /* the folder whose free space is asked or known */
static char space_text[48];    /* ", Free space: ..." once it is */
static bool trash_again;       /* asked after while it was being asked after */

static void space_work(int answer) {
	struct statvfs fs;
	if (statvfs(space_path, &fs) == 0) {
		unsigned long long bytes = (unsigned long long)fs.f_bavail * fs.f_frsize;
		ssize_t wrote = write(answer, &bytes, sizeof(bytes));
		(void)wrote;
	}
}

static void space_ready(void) {
	if (!probe_read(&space_probe)) {
		return;
	}
	space_text[0] = '\0';
	unsigned long long bytes;
	if (space_probe.used == sizeof(bytes)) {
		memcpy(&bytes, space_probe.answer, sizeof(bytes));
		char amount[32];
		size_format(amount, sizeof(amount), (off_t)bytes);
		snprintf(space_text, sizeof(space_text), ", Free space: %s", amount);
	}
	say("space %s", space_text[0] != '\0' ? "known" : "unknown");
	win_redraw();
}

/* How much room the folder shown has. What was last said of the same folder
 * stays until the new answer is there. */
static void space_ask(void) {
	if (view->folder.path == NULL) {
		return;
	}
	if (space_path == NULL || strcmp(space_path, view->folder.path) != 0) {
		free(space_path);
		space_path = strdup(view->folder.path);
		space_text[0] = '\0';
	} else if (space_probe.fd >= 0) {
		return;
	}
	if (space_path != NULL) {
		probe_ask(&space_probe, space_work, space_ready);
	}
}

static void trash_work(int answer) {
	char full = trash_has_entries();
	ssize_t wrote = write(answer, &full, 1);
	(void)wrote;
}

static void trash_ask(void);

static void trash_ready(void) {
	if (!probe_read(&trash_probe)) {
		return;
	}
	if (trash_probe.used == 1 && trash_full != (trash_probe.answer[0] != 0)) {
		trash_full = !trash_full;
		say("trash %s", trash_full ? "full" : "empty");
		win_redraw();
	}
	if (trash_again) {
		trash_again = false;
		trash_ask();
	}
}

/* Whether any drive's trash holds anything. One question at a time: it asks
 * every drive, and one that does not answer would collect them. */
static void trash_ask(void) {
	if (trash_probe.fd >= 0) {
		trash_again = true;
	} else {
		probe_ask(&trash_probe, trash_work, trash_ready);
	}
}

static void location_close(void);
static void band_end(void);

/* After a folder was shown. */
static void shown(void) {
	/* A band is over the entries of what was shown before, and the new view has
	 * not been laid out yet. */
	if (dragging == DRAG_BAND) {
		band_end();
	}
	trash_ask();
	space_ask();
	typing = false;
	location_close();
	timer_set(TIMER_TYPEAHEAD, 0);
	timer_set(TIMER_RELOAD, 0);
	watch_folder();
	title_update();
	look_leave(&view->folder);
	say("go %s", view->folder.path);
	win_redraw();
}

void go(const char *path, const char *select) {
	quick_close();
	if (view_go(view, path, select)) {
		shown();
	} else {
		message_set("Failed to open \"%s\": %s", path_base(path), strerror(errno));
	}
}

static void go_up(void) {
	if (view->folder.path == NULL || strcmp(view->folder.path, "/") == 0) {
		return;
	}
	if (view->folder.trash) {
		go(home, NULL);
		return;
	}
	char *parent = path_parent(view->folder.path);
	char *came = strdup(path_base(view->folder.path));
	if (parent != NULL && came != NULL) {
		go(parent, came);
	}
	free(parent);
	free(came);
}

void reload(void) {
	timer_set(TIMER_RELOAD, 0);
	trash_ask();
	space_ask();
	/* Before it is read: what is there by that name now may be another folder,
	 * made after the watched one was removed. */
	watch_folder();
	if (!view_reload(view) && view->folder.path != NULL && !view->folder.trash) {
		/* The folder is gone: the nearest one above where it was is shown. */
		char *up = strdup(view->folder.path);
		while (up != NULL && strcmp(up, "/") != 0) {
			char *parent = path_parent(up);
			free(up);
			up = parent;
			if (up != NULL && view_go(view, up, NULL)) {
				quick_close();
				shown();
				break;
			}
		}
		free(up);
	}
	actions_reloaded();
	say("reload");
	say("kept %ld", view_selected_count(view));
	if (view->cursor >= 0) {
		say("reload cursor %s", view->folder.entries[view->cursor].name);
	}
	if (view->edit >= 0) {
		say("reload editing %s", view->folder.entries[view->edit].name);
	}
	win_redraw();
}

/* --- Programs ---------------------------------------------------------------- */

/* Starts a program that outlives this one and is not waited for. */
void spawn(char *const argv[]) {
	if (!proc_spawn((const char *const *)argv, NULL)) {
		say("cannot start %s: %s", argv[0], strerror(errno));
		message_set("Cannot start %s: %s", argv[0], strerror(errno));
		win_redraw();
	}
}

/* In a chooser only confirmation writes to the caller. A close is cancellation. */
static enum { BROWSE, PICK_FOLDER, PICK_FILES } picking;
static FILE *reply;
static bool accepted;
enum { accept_width = 148, cancel_width = 80 };

static void accept_selection(void) {
	if (job_busy() || view->folder.trash) {
		message_set("Finish work and choose outside Trash");
		return;
	}
	long count = view_selected_count(view);
	if (picking == PICK_FOLDER) {
		if (count > 1 || (count == 1 && !entry_is_dir(&view->folder.entries[view_selected_first(view)]))) {
			message_set("Select one folder or clear the selection to use this folder");
			return;
		}
	} else {
		if (count == 0) {
			message_set("Select one or more files");
			return;
		}
		for (size_t i = 0; i < view->folder.count; i++) {
			const struct entry *entry = &view->folder.entries[i];
			if (entry->selected && !S_ISREG(entry->mode)) {
				message_set("Select files only");
				return;
			}
		}
	}
	accepted = true;
	win_quit();
}

static bool write_selection(void) {
	if (view_selected_count(view) == 0) {
		return fprintf(reply, "%s%c", view->folder.path, 0) >= 0;
	}
	for (size_t i = 0; i < view->folder.count; i++) {
		const struct entry *entry = &view->folder.entries[i];
		if (entry->selected) {
			char *path = path_join(view->folder.path, entry->name);
			bool ok = path != NULL && fprintf(reply, "%s%c", path, 0) >= 0;
			free(path);
			if (!ok) {
				return false;
			}
		}
	}
	return true;
}

static void open_entry(long index) {
	const struct entry *entry = &view->folder.entries[index];
	if (view->folder.trash) {
		return; /* what is in the trash is restored first */
	}
	char *path = path_join(view->folder.path, entry->name);
	if (path == NULL) {
		return;
	}
	say("open %s", path);
	if (entry_is_dir(entry)) {
		go(path, NULL);
	} else {
		if (picking == BROWSE) {
			actions_open_file(index);
		} else {
			view_select_only(view, index);
			accept_selection();
		}
	}
	free(path);
}

static void open_selected(void) {
	long selected = view_selected_count(view);
	if (picking != BROWSE && selected > 0 &&
			(selected > 1 || !entry_is_dir(&view->folder.entries[view_selected_first(view)]))) {
		accept_selection();
		return;
	}
	if (selected == 0 && view->cursor >= 0) {
		open_entry(view->cursor);
		return;
	}
	/* A folder is entered; files open together. Entering one ends it. */
	for (size_t i = 0; i < view->folder.count; i++) {
		if (view->folder.entries[i].selected) {
			bool folder = entry_is_dir(&view->folder.entries[i]);
			open_entry((long)i);
			if (folder) {
				break;
			}
		}
	}
}

/* --- The side pane ----------------------------------------------------------- */

static void place_add(const char *label, const char *path, const char *icon, bool pinned) {
	struct place *grown = realloc(places_list, (places_count + 1) * sizeof(*grown));
	if (grown == NULL) {
		return;
	}
	places_list = grown;
	places_list[places_count++] = (struct place){strdup(label), path != NULL ? strdup(path) : NULL, icon, pinned};
}

static bool is_directory(const char *path) {
	struct stat info;
	return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

static void pins_work(int answer) {
	for (size_t i = 0; i < places_count; i++) {
		if (places_list[i].pinned) {
			char there = is_directory(places_list[i].path);
			if (write(answer, &there, 1) != 1) {
				return;
			}
		}
	}
}

/* A pinned folder that is gone is not shown, and not forgotten. */
static void pins_ready(void) {
	if (!probe_read(&pins_probe)) {
		return;
	}
	size_t asked = 0;
	for (size_t i = 0; i < places_count;) {
		struct place *place = &places_list[i];
		if (!place->pinned || asked >= pins_probe.used || pins_probe.answer[asked] != 0) {
			asked += place->pinned;
			i++;
			continue;
		}
		asked++;
		say("gone %s", place->path);
		free(place->label);
		free(place->path);
		memmove(place, place + 1, (--places_count - i) * sizeof(*place));
	}
	win_redraw();
}

/* The folders pinned by the person (and by Thunar and the GTK file choosers,
 * which share the file). They may be on any drive, so whether they are there
 * is asked beside the window. */
static void pinned_read(void) {
	char *file = bookmarks_file();
	struct bookmark *list;
	size_t count = file != NULL ? bookmarks_read(file, &list) : 0;
	for (size_t i = 0; file != NULL && i < count; i++) {
		place_add(list[i].label != NULL ? list[i].label : path_base(list[i].path), list[i].path,
			"folder-bookmark", true);
	}
	if (file != NULL) {
		bookmarks_free(list, count);
	}
	free(file);
}

static void places_build(void) {
	place_add("Places", NULL, NULL, false);
	place_add(path_base(home), home, "user-home", false);
	for (size_t i = 0; i < LENGTH(places); i++) {
		char *path = path_join(home, places[i][1]);
		if (path != NULL && is_directory(path)) {
			place_add(places[i][0], path, "user-desktop", false);
		}
		free(path);
	}
	place_add("Trash", TRASH_PATH, "user-trash", false);
	pinned_read();
	place_add("Devices", NULL, NULL, false);
	place_add("File System", "/", "drive-harddisk", false);
	probe_forget(&pins_probe);
	for (size_t i = 0; i < places_count; i++) {
		if (places_list[i].pinned) {
			probe_ask(&pins_probe, pins_work, pins_ready);
			break;
		}
	}
}

static void places_clear(void) {
	for (size_t i = 0; i < places_count; i++) {
		free(places_list[i].label);
		free(places_list[i].path);
	}
	free(places_list);
	places_list = NULL;
	places_count = 0;
}

static void places_rebuild(void) {
	places_clear();
	places_build();
	win_redraw();
}

static const struct place *pinned_place(const char *path) {
	for (size_t i = 0; i < places_count; i++) {
		if (places_list[i].pinned && strcmp(places_list[i].path, path) == 0) {
			return &places_list[i];
		}
	}
	return NULL;
}

bool place_pinned(const char *path) {
	return pinned_place(path) != NULL;
}

void place_pin(const char *path) {
	char *file = bookmarks_file();
	if (file != NULL && bookmarks_add(file, path)) {
		say("pin %s", path);
		message_set("Added \"%s\" to the side pane", path_base(path));
		places_rebuild();
	} else {
		message_set("Cannot write the bookmarks file");
	}
	free(file);
}

void place_unpin(const char *path) {
	char *file = bookmarks_file();
	if (file != NULL && bookmarks_remove(file, path)) {
		say("unpin %s", path);
		places_rebuild();
	} else {
		message_set("\"%s\" is not pinned", path_base(path));
	}
	free(file);
}

void place_label_set(const char *path, const char *label) {
	char *file = bookmarks_file();
	if (file != NULL && bookmarks_rename(file, path, label)) {
		say("pin-rename %s %s", path, label);
		places_rebuild();
	}
	free(file);
}

char *place_label_get(const char *path) {
	const struct place *place = pinned_place(path);
	return place != NULL ? strdup(place->label) : NULL;
}

/* --- Drawing ----------------------------------------------------------------- */

struct view_place view_area; /* where the view is, in the window */

static int tabs_height(void) {
	return tab_count > 1 ? tab_bar_height : 0;
}

static void areas(void) {
	int left = side_visible ? side_size + 1 : 0;
	view_area.x = left;
	view_area.y = toolbar_height + tabs_height();
	view_area.width = MAX(0, width - left);
	view_area.height = MAX(0, height - view_area.y - status_height);
}

void relayout(void) {
	areas();
	view_layout(view, view_area.width, view_area.height);
}

/* The location bar fills the toolbar; a click anywhere on it starts a search. */
static int location_left(void) {
	return padding;
}

static void location_draw(void) {
	int left = location_left(), right = width - padding;
	int bar_height = button_size, top = (toolbar_height - bar_height) / 2;
	ui_round(left, top, right - left, bar_height, 6, colour_field, 255);
	ui_font(font_size);
	int line = ui_line_height();
	if (editing) {
		field_draw(&location, left + 2, top + 2, right - left - 4, bar_height - 4, colour_field,
			colour_text, colour_accent);
		if (searching && location.length == 0) {
			char hint[300];
			snprintf(hint, sizeof(hint), "Search in %s", view->folder.path != NULL ? path_base(view->folder.path) : "/");
			ui_text(left + 12, top + (bar_height - line) / 2, hint, right - left - 24, colour_dim);
		}
		return;
	}
	/* The path as buttons: from the home folder if it is in it, else from
	 * the root; the trash is one button. */
	const char *path = view->folder.path != NULL ? view->folder.path : "/";
	size_t home_length = strlen(home);
	bool in_home = strncmp(path, home, home_length) == 0 && (path[home_length] == '/' ||
		path[home_length] == '\0') && home_length > 1;
	struct {
		char *label, *path;
	} parts[64];
	size_t count = 0;
	if (view->folder.trash) {
		parts[count].label = strdup("Trash");
		parts[count++].path = strdup(TRASH_PATH);
		path = "";
		in_home = false;
	} else {
		parts[count].label = strdup(in_home ? path_base(home) : "/");
		parts[count++].path = strdup(in_home ? home : "/");
	}
	const char *at = path + (in_home ? home_length : 0);
	while (*at == '/') {
		at++;
	}
	while (*at != '\0' && count < LENGTH(parts)) {
		const char *end = strchr(at, '/');
		size_t length = end != NULL ? (size_t)(end - at) : strlen(at);
		parts[count].label = strndup(at, length);
		parts[count].path = strndup(path, (size_t)(at + length - path));
		count++;
		at += length;
		while (*at == '/') {
			at++;
		}
	}
	/* From the right: as many as fit, the rest left off. */
	int room = right - left - 8;
	size_t first = count;
	int used = 0;
	while (first > 0) {
		int w = ui_text_width(parts[first - 1].label, strlen(parts[first - 1].label)) + 20;
		if (used + w > room && first < count) {
			break;
		}
		used += w;
		first--;
	}
	int x = left + 6;
	for (size_t i = first; i < count; i++) {
		int w = ui_text_width(parts[i].label, strlen(parts[i].label)) + 20;
		bool last = i == count - 1;
		if (last) {
			ui_round(x, top + 3, w, bar_height - 6, 5, colour_accent, 120);
		}
		ui_text(x + 10, top + (bar_height - line) / 2, parts[i].label, w - 8,
			last ? 0xffffff : colour_text);
		x += w + 2;
	}
	if (first > 0) {
		ui_text(left + 2, top + (bar_height - line) / 2, "\xe2\x80\xb9", 12, colour_dim);
	}
	for (size_t i = 0; i < count; i++) {
		free(parts[i].label);
		free(parts[i].path);
	}
}

static void toolbar_draw(void) {
	ui_fill(0, 0, width, toolbar_height, colour_toolbar);
	ui_fill(0, toolbar_height - 1, width, 1, colour_line);
	location_draw();
}

/* A folder as shown in the field: the home folder as ~. */
static void location_text_of(const char *path, char *out, size_t size) {
	size_t length = strlen(home);
	if (strncmp(path, home, length) == 0 && (path[length] == '/' || path[length] == '\0') && length > 1) {
		snprintf(out, size, "~%s", path + length);
	} else {
		snprintf(out, size, "%s", path);
	}
}

/* The list of folders under the location bar while it is being typed in. */
static int dropdown_row_height(void) {
	ui_font(font_size);
	return ui_line_height() + 12;
}

static void dropdown_box(int *x, int *y, int *w, int *h) {
	*x = location_left();
	*w = width - padding - *x;
	*y = (toolbar_height + button_size) / 2 + 2;
	*h = (int)location_found_count * dropdown_row_height() + 8;
}

static bool dropdown_row_at(int px, int py, int *row) {
	if (!editing || location_found_count == 0) {
		return false;
	}
	int x, y, w, h;
	dropdown_box(&x, &y, &w, &h);
	if (px < x || px >= x + w || py < y + 4 || py >= y + h - 4) {
		return false;
	}
	*row = (py - y - 4) / dropdown_row_height();
	return *row >= 0 && (size_t)*row < location_found_count;
}

/* Which letters of a path shown are those typed: in its last part, which is
 * where a path being typed is matched; for a name looked for, the whole. */
static void dropdown_marks(const char *shown, bool *marks) {
	const char *slash = searching ? NULL : strrchr(location.text, '/');
	const char *pattern = slash != NULL ? slash + 1 : location.text;
	const char *base = path_base(shown);
	size_t offset = (size_t)(base - shown), length = strlen(base);
	bool part[4096] = {false};
	jump_marks(pattern, base, part);
	bool any = false;
	for (size_t i = 0; i < length; i++) {
		any = any || part[i];
	}
	if (any) {
		memcpy(marks + offset, part, length);
	} else if (slash == NULL) {
		jump_marks(pattern, shown, marks);
	}
}

static void dropdown_draw(void) {
	if (!editing || location_found_count == 0) {
		return;
	}
	int x, y, w, h;
	dropdown_box(&x, &y, &w, &h);
	ui_round(x - 1, y - 1, w + 2, h + 2, 8, colour_line, 255);
	ui_round(x, y, w, h, 7, colour_toolbar, 255);
	ui_font(font_size);
	int row_h = dropdown_row_height(), line = ui_line_height();
	for (size_t i = 0; i < location_found_count; i++) {
		int ry = y + 4 + (int)i * row_h;
		bool chosen = (int)i == location_sel;
		if (chosen) {
			ui_round(x + 4, ry, w - 8, row_h, 5, colour_accent, 255);
		}
		const struct image *icon = look_named(searching && !is_directory(location_found[i]) ? "text-x-generic" :
			"folder", ui_px(16));
		if (icon != NULL) {
			ui_image(x + 12, ry + (row_h - 16) / 2, 16, 16, icon, 255);
		}
		/* The path with ~ for home, and the letters that matched in the accent colour. */
		char shown[4096];
		if (searching) {
			size_t root = strlen(view->folder.path);
			const char *path = location_found[i];
			snprintf(shown, sizeof(shown), "%s", strncmp(path, view->folder.path, root) == 0 && path[root] == '/' ?
				path + root + 1 : path);
		} else {
			location_text_of(location_found[i], shown, sizeof(shown));
		}
		bool marks[4096] = {false};
		dropdown_marks(shown, marks);
		int tx = x + 36, room = w - 48;
		size_t length = strlen(shown), start = 0;
		while (start < length && room > 0) {
			size_t end = start + 1;
			while (end < length && marks[end] == marks[start]) {
				end++;
			}
			while (end < length && ((unsigned char)shown[end] & 0xc0) == 0x80) {
				end++;
			}
			char segment[512];
			snprintf(segment, sizeof(segment), "%.*s", (int)MIN(end - start, sizeof(segment) - 1), shown + start);
			int drawn = ui_text(tx, ry + (row_h - line) / 2, segment, room,
				chosen ? 0xffffff : marks[start] ? colour_accent : colour_text);
			tx += drawn;
			room -= drawn;
			start = end;
		}
	}
}

static bool place_current(const struct place *place) {
	return place->path != NULL && view->folder.path != NULL &&
		strcmp(place->path, view->folder.path) == 0;
}

/* How far down a heading of the side pane moves what is under it; in the rail it
 * is a gap with a line in it, as there is no room for its name. */
static int side_heading_height(size_t index) {
	if (side_rail) {
		return index > 0 ? 12 : 0;
	}
	ui_font(font_size - 2);
	return (index > 0 ? 8 : 0) + ui_line_height() + 6;
}

static void side_draw(void) {
	if (!side_visible) {
		return;
	}
	int top = toolbar_height, bottom = height - status_height;
	ui_fill(0, top, side_size, bottom - top, colour_pane);
	ui_fill(side_size, top, 1, bottom - top, colour_line);
	int y = top + 6;
	for (size_t i = 0; i < places_count; i++) {
		const struct place *place = &places_list[i];
		if (place->path == NULL) {
			if (side_rail) {
				if (i > 0) {
					ui_fill(10, y + 5, side_size - 20, 1, colour_line);
				}
			} else {
				ui_font(font_size - 2);
				y += i > 0 ? 8 : 0;
				ui_text(padding + 4, y + 2, place->label, side_size - 16, colour_dim);
			}
			y += side_heading_height(i);
			continue;
		}
		ui_font(font_size);
		bool hover = pointer_x >= 0 && pointer_x < side_size && pointer_y >= y &&
			pointer_y < y + side_row;
		if (place_current(place) || hover) {
			ui_round(4, y, side_size - 8, side_row, 5, place_current(place) ? colour_accent :
				colour_hover, place_current(place) ? 120 : 255);
		}
		const char *icon_name = place->icon;
		/* The trash looks full when there is something in it. */
		const struct image *icon = icon_name != NULL ? look_named(strcmp(place->path, TRASH_PATH) == 0 &&
			trash_full ? "user-trash-full" : icon_name, ui_px(16)) : NULL;
		int icon_x = side_rail ? (side_size - 16) / 2 : padding + 4;
		if (icon != NULL) {
			ui_image(icon_x, y + (side_row - 16) / 2, 16, 16, icon, 255);
		} else {
			ui_round(icon_x, y + (side_row - 16) / 2, 16, 16, 4, colour_folder, 255);
		}
		if (!side_rail) {
			ui_text(padding + 28, y + (side_row - ui_line_height()) / 2, place->label,
				side_size - padding - 32, colour_text);
		}
		y += side_row;
	}
}

static void status_text(char *out, size_t length) {
	if (message[0] != '\0') {
		snprintf(out, length, "%s", message);
		return;
	}
	off_t total;
	long selected = view_selection(view, &total);
	char size[32];
	if (selected == 0) {
		bool asked = space_path != NULL && view->folder.path != NULL &&
			strcmp(space_path, view->folder.path) == 0;
		char hidden[32] = "";
		if (view->folder.hidden > 0) {
			snprintf(hidden, sizeof(hidden), " (%zu hidden)", view->folder.hidden);
		}
		snprintf(out, length, "%zu item%s%s%s", view->folder.count, view->folder.count == 1 ? "" : "s",
			hidden, asked ? space_text : "");
	} else if (selected == 1) {
		struct entry *entry = &view->folder.entries[view_selected_first(view)];
		if (entry_is_dir(entry)) {
			if (entry_children(&view->folder, entry, view->show_hidden) >= 0) {
				snprintf(out, length, "\"%s\": %d item%s", entry->name, entry->children,
					entry->children == 1 ? "" : "s");
			} else {
				snprintf(out, length, "\"%s\": folder", entry->name);
			}
		} else {
			size_format(size, sizeof(size), entry->size);
			snprintf(out, length, "\"%s\" (%s) %s", entry->name, size, entry_type_name(entry));
		}
	} else {
		size_format(size, sizeof(size), total);
		snprintf(out, length, "%ld items selected: %s", selected, size);
	}
}

static void status_draw(void) {
	int top = height - status_height;
	ui_fill(0, top, width, status_height, colour_toolbar);
	ui_fill(0, top, width, 1, colour_line);
	ui_font(font_size - 1);
	char text[600];
	status_text(text, sizeof(text));
	int y = top + (status_height - ui_line_height()) / 2;
	int end = width;
	if (picking != BROWSE) {
		int x = width - accept_width;
		ui_round(x, top + 2, accept_width - 4, status_height - 4, 5, colour_accent, 255);
		const char *label = picking == PICK_FOLDER ? "Select Folder" : "Open Files";
		ui_text(x + 12, y, label, accept_width - 16, 0xffffff);
		end = x - cancel_width;
		ui_text(end + 8, y, "Cancel", cancel_width - 12, colour_text);
	}
	ui_text(padding + 4, y, text, MAX(0, end - 24),
		message[0] != '\0' ? colour_text : colour_dim);
}

/* The band's two corners, from the view's: where it began, which scrolls with
 * the entries, and the pointer, kept to where entries show. */
static void band_corners(int *x0, int *y0, int *x1, int *y1) {
	bool across = view->mode == VIEW_COMPACT;
	*x0 = band_x - (across ? view->scroll : 0);
	*y0 = band_y - (across ? 0 : view->scroll);
	*x1 = MAX(0, MIN(pointer_x - view_area.x, view_area.width));
	*y1 = MAX(view->m.top, MIN(pointer_y - view_area.y, view_area.height));
}

static void band_draw(void) {
	if (dragging != DRAG_BAND) {
		return;
	}
	int x0, y0, x1, y1;
	band_corners(&x0, &y0, &x1, &y1);
	/* Where it began may have scrolled out of sight. */
	x0 = view_area.x + MAX(0, MIN(x0, view_area.width));
	y0 = view_area.y + MAX(view->m.top, MIN(y0, view_area.height));
	int left = MIN(x0, view_area.x + x1), top = MIN(y0, view_area.y + y1);
	int wide = MAX(x0, view_area.x + x1) - left, high = MAX(y0, view_area.y + y1) - top;
	ui_blend(left, top, wide, high, colour_accent, 70);
	ui_frame(left, top, wide, high, colour_accent);
}

static void typeahead_draw(void) {
	if (!typing) {
		return;
	}
	ui_font(font_size);
	int w = MAX(140, ui_text_width(typeahead.text, typeahead.length) + 24);
	int h = ui_line_height() + 12;
	int x = view_area.x + view_area.width - w - 12, y = view_area.y + view_area.height - h - 12;
	ui_round(x, y, w, h, 6, colour_field, 255);
	ui_frame(x, y, w, h, colour_line);
	field_draw(&typeahead, x + 2, y + 2, w - 4, h - 4, colour_field, colour_text, colour_accent);
}

static void tabbar_draw(void);
static void side_tooltip_draw(void);

static void draw(struct picture *picture, int new_width, int new_height) {
	width = new_width;
	height = new_height;
	ui_begin(picture, win_scale());
	picture_fill(picture, 0, 0, picture->width, picture->height, colour_background);
	relayout();
	/* The view first, and the rest over what it spills past its edges. */
	if (!quick_covers()) {
		view_draw(view, view_area.x, view_area.y);
	}
	quick_layout();
	quick_draw(picture);
	band_draw();
	toolbar_draw();
	side_draw();
	tabbar_draw();
	status_draw();
	if (!quick_is_open()) {
		typeahead_draw();
	}
	dropdown_draw();
	side_tooltip_draw();
	actions_draw();
}

/* --- Tabs --------------------------------------------------------------------------------- */

/* Shows the tab at `index`. */
static void tab_activate(int index) {
	if (index < 0 || index >= tab_count) {
		return;
	}
	if (index != tab_current) {
		look_release(&view->folder); /* the tab left holds no pictures while it is behind */
	}
	tab_current = index;
	view = &tabs[index];
	reload(); /* what it showed may have changed while it was behind */
	shown();
	say("tab %d of %d", tab_current + 1, tab_count);
}

/* Opens a tab on a folder, with the settings of the one shown; shows it if
 * `switch_to`. */
static void tab_open(const char *path, bool switch_to) {
	if (tab_count == tab_max) {
		message_set("There are as many tabs as there can be");
		return;
	}
	struct view *tab = &tabs[tab_count];
	view_init(tab);
	tab->mode = view->mode;
	memcpy(tab->zoom, view->zoom, sizeof(tab->zoom));
	tab->sort = view->sort;
	tab->descending = view->descending;
	tab->show_hidden = view->show_hidden;
	if (!view_go(tab, path, NULL)) {
		message_set("Failed to open \"%s\": %s", path_base(path), strerror(errno));
		return;
	}
	tab_count++;
	say("tabs %d", tab_count);
	if (switch_to) {
		tab_activate(tab_count - 1);
	}
	win_redraw();
}

static void tab_close(int index) {
	if (tab_count == 1) {
		actions_close();
		return;
	}
	view_close(&tabs[index]);
	memmove(&tabs[index], &tabs[index + 1], (size_t)(tab_count - index - 1) * sizeof(tabs[0]));
	tab_count--;
	if (index < tab_current) {
		tab_current--;
	} else if (index == tab_current && tab_current == tab_count) {
		tab_current--;
	}
	view = &tabs[tab_current];
	say("tabs %d", tab_count);
	reload();
	shown();
}

/* The name a tab shows. */
static const char *tab_title(const struct view *tab) {
	return tab->folder.trash ? "Trash" : tab->folder.path != NULL ? path_base(tab->folder.path) : "";
}

static int tab_x(int index, int *tab_width) {
	int room = view_area.width - 36;
	*tab_width = MIN(tab_width_max, room / tab_count);
	return view_area.x + index * *tab_width;
}

static void tabbar_draw(void) {
	if (tab_count < 2) {
		return;
	}
	int top = toolbar_height;
	ui_fill(view_area.x, top, view_area.width, tab_bar_height, colour_toolbar);
	ui_fill(view_area.x, top + tab_bar_height - 1, view_area.width, 1, colour_line);
	ui_font(font_size);
	int line = ui_line_height();
	for (int i = 0; i < tab_count; i++) {
		int w, x = tab_x(i, &w);
		bool active = i == tab_current;
		bool hover = pointer_x >= x && pointer_x < x + w && pointer_y >= top && pointer_y < top + tab_bar_height;
		if (active) {
			ui_fill(x, top, w, tab_bar_height - 1, colour_background);
			ui_fill(x, top, w, 2, colour_accent);
		} else if (hover) {
			ui_fill(x, top, w, tab_bar_height - 1, colour_hover);
		}
		const char *title = tab_title(&tabs[i]);
		ui_text(x + 12, top + (tab_bar_height - line) / 2, title, w - 12 - 28, active ? colour_text : colour_dim);
		if (w > 60) {
			ui_text(x + w - 22, top + (tab_bar_height - line) / 2, "\xc3\x97", 14, colour_dim);
		}
	}
	int w, x = tab_x(tab_count, &w);
	ui_text(x + 10, top + (tab_bar_height - line) / 2, "+", 14, colour_dim);
}

/* Which tab, and whether its close mark, a point on the bar is on; -1 for none and
 * tab_count for the plus. */
static int tabbar_hit(int x, int y, bool *close_mark) {
	*close_mark = false;
	if (tab_count < 2 || y < toolbar_height || y >= toolbar_height + tab_bar_height || x < view_area.x) {
		return -1;
	}
	for (int i = 0; i <= tab_count; i++) {
		int w, left = tab_x(i, &w);
		if (x >= left && x < left + (i == tab_count ? 28 : w)) {
			*close_mark = i < tab_count && w > 60 && x >= left + w - 28;
			return i;
		}
	}
	return -1;
}

/* --- Actions ----------------------------------------------------------------- */

static char *location_path(const char *text);

static void location_results_clear(void) {
	for (size_t i = 0; i < location_found_count; i++) {
		free(location_found[i]);
	}
	location_found_count = 0;
}

/* The folders offered for what is typed. */
static void location_refresh(void) {
	location_results_clear();
	if (searching) {
		location_found_count = jump_find(&location_index, location.text, view->folder.path, location_found,
			LENGTH(location_found));
	} else {
		location_found_count = jump_suggest(&location_index, location.text, home,
			view->folder.path != NULL ? view->folder.path : home, location_found, LENGTH(location_found));
	}
	location_sel = -1;
}

static void location_close(void) {
	if (!editing) {
		return;
	}
	editing = false;
	searching = false;
	location_results_clear();
	jump_free(&location_index);
	win_cursor(SEAT_CURSOR_DEFAULT);
}

static void location_folders(void) {
	/* The index of folders: made now, let go of when the bar is shut. The ones the
	 * person has pinned or been to count for more than those only found. */
	jump_build(&location_index, home, view->folder.path);
	for (size_t i = 0; i < places_count; i++) {
		if (places_list[i].path != NULL && places_list[i].path[0] == '/') {
			jump_add(&location_index, places_list[i].path, places_list[i].pinned ? 50 : 30);
		}
	}
	for (int t = 0; t < tab_count; t++) {
		for (size_t i = 0; i < tabs[t].back_count; i++) {
			if (tabs[t].back[i] != NULL && tabs[t].back[i][0] == '/') {
				jump_add(&location_index, tabs[t].back[i], 35);
			}
		}
		if (tabs[t].folder.path != NULL && tabs[t].folder.path[0] == '/') {
			jump_add(&location_index, tabs[t].folder.path, 40);
		}
	}
}

/* NULL opens Ctrl+S search below the folder shown. */
static void location_open(const char *text) {
	if (text == NULL && (view->folder.trash || view->folder.path == NULL)) {
		return;
	}
	location_close();
	editing = true;
	searching = text == NULL;
	field_set(&location, searching ? "" : text);
	location.selected = 0;
	if (searching) {
		jump_build_files(&location_index, view->folder.path);
		say("search %s", view->folder.path);
	} else {
		location_folders();
	}
	location_refresh();
	win_cursor(SEAT_CURSOR_TEXT);
	win_redraw();
}

static void typeahead_end(void) {
	if (typing) {
		typing = false;
		timer_set(TIMER_TYPEAHEAD, 0);
		win_redraw();
	}
}

static void zoom(int step) {
	view_zoom(view, step);
	say("zoom %d", zoom_percent[view->zoom[view->mode]]);
	win_redraw();
}

static void mode_set(enum view_mode mode) {
	view_set_mode(view, mode);
	say("view %d", (int)mode);
	win_redraw();
}

static void selection_changed(void) {
	say("selected %ld", view_selected_count(view));
	win_redraw();
}

void act(enum action action) {
	switch (action) {
	case ACTION_NONE:
		break;
	case ACTION_BACK:
		if (view_back(view)) {
			shown();
		}
		break;
	case ACTION_FORWARD:
		if (view_forward(view)) {
			shown();
		}
		break;
	case ACTION_UP:
		go_up();
		break;
	case ACTION_HOME:
		go(home, NULL);
		break;
	case ACTION_RELOAD:
		reload();
		break;
	case ACTION_HIDDEN:
		view->show_hidden = !view->show_hidden;
		say("hidden %d", view->show_hidden ? 0 : 1);
		reload();
		break;
	case ACTION_ZOOM_IN:
		zoom(1);
		break;
	case ACTION_ZOOM_OUT:
		zoom(-1);
		break;
	case ACTION_ZOOM_RESET:
		zoom(0);
		break;
	case ACTION_VIEW_ICONS:
		mode_set(VIEW_ICONS);
		break;
	case ACTION_VIEW_DETAILS:
		mode_set(VIEW_DETAILS);
		break;
	case ACTION_VIEW_COMPACT:
		mode_set(VIEW_COMPACT);
		break;
	case ACTION_SELECT_ALL:
		view_select_all(view);
		selection_changed();
		break;
	case ACTION_INVERT:
		view_select_invert(view);
		selection_changed();
		break;
	case ACTION_UNSELECT:
		if (typing) {
			typeahead_end();
		} else {
			view_select_none(view);
			selection_changed();
		}
		break;
	case ACTION_OPEN:
		typeahead_end();
		open_selected();
		break;
	case ACTION_LOCATION:
		location_open(view->folder.path != NULL ? view->folder.path : "/");
		break;
	case ACTION_SIDE_PANE:
		side_visible = !side_visible;
		say("side %d", side_visible ? 1 : 0);
		win_redraw();
		break;
	case ACTION_CLOSE:
		actions_close();
		break;
	case ACTION_CLOSE_TAB:
		tab_close(tab_current);
		break;
	case ACTION_QUICK_LOOK:
		if (!quick_open()) {
			message_set("There is no file selected to look at");
		}
		break;
	case ACTION_NEW_TAB:
		tab_open(view->folder.path != NULL ? view->folder.path : home, true);
		break;
	case ACTION_NEW_WINDOW:
		if (view->folder.path != NULL) {
			spawn((char *[]){"tw-files", view->folder.path, NULL});
		}
		break;
	case ACTION_TAB_NEXT:
		tab_activate((tab_current + 1) % tab_count);
		break;
	case ACTION_TAB_PREVIOUS:
		tab_activate((tab_current + tab_count - 1) % tab_count);
		break;
	case ACTION_SEARCH:
		location_open(NULL);
		break;
	case ACTION_BOOKMARK:
		if (!view->folder.trash && view->folder.path != NULL) {
			if (place_pinned(view->folder.path)) {
				place_unpin(view->folder.path);
			} else {
				place_pin(view->folder.path);
			}
		}
		break;
	case ACTION_OPEN_IN_TAB:
	case ACTION_OPEN_IN_WINDOW:
		for (size_t i = 0; !view->folder.trash && i < view->folder.count; i++) {
			if (view->folder.entries[i].selected && entry_is_dir(&view->folder.entries[i])) {
				char *path = path_join(view->folder.path, view->folder.entries[i].name);
				if (path != NULL && action == ACTION_OPEN_IN_TAB) {
					tab_open(path, false);
				} else if (path != NULL) {
					spawn((char *[]){"tw-files", path, NULL});
				}
				free(path);
			}
		}
		break;
	default:
		actions_run(action);
		break;
	}
}

/* --- Keys -------------------------------------------------------------------- */

/* The path in the location bar as a path: ~ is the home folder, and what is
 * not absolute is in the folder shown. */
static char *location_path(const char *text) {
	if (text[0] == '~' && (text[1] == '/' || text[1] == '\0')) {
		return path_join(home, text[1] == '/' ? text + 2 : "");
	}
	if (text[0] == '/') {
		return strdup(text);
	}
	return path_join(view->folder.path, text);
}

/* Where Return goes: the one chosen; else what is typed if it is a folder; else
 * the best the bar offers; else what is typed, to be told it is not there. */
static char *location_target(void) {
	if (searching) {
		size_t at = location_sel >= 0 ? (size_t)location_sel : 0;
		return at < location_found_count ? strdup(location_found[at]) : NULL;
	}
	if (location_sel >= 0 && (size_t)location_sel < location_found_count) {
		return strdup(location_found[location_sel]);
	}
	char *typed = location_path(location.text);
	if (typed != NULL && is_directory(typed)) {
		return typed;
	}
	if (location_found_count > 0) {
		free(typed);
		return strdup(location_found[0]);
	}
	return typed;
}

/* Goes to what the bar offers or was given, and closes it. The path is freed. */
static void location_visit(char *path) {
	bool was_search = searching;
	location_close();
	if (path != NULL && path[0] != '\0') {
		if (was_search && !is_directory(path)) {
			/* A file found: its folder, with the file selected. */
			char *folder = path_parent(path);
			go(folder != NULL ? folder : "/", path_base(path));
			free(folder);
		} else {
			go(path, NULL);
		}
	}
	free(path);
}

static void location_key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (sym == XKB_KEY_Escape) {
		location_close();
	} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
		location_visit(location_target());
	} else if (sym == XKB_KEY_Down || (sym == XKB_KEY_n && (mods & KEYS_CTRL) != 0)) {
		if (location_found_count > 0) {
			location_sel = (location_sel + 1) % (int)location_found_count;
		}
	} else if (sym == XKB_KEY_Up || (sym == XKB_KEY_p && (mods & KEYS_CTRL) != 0)) {
		if (location_found_count > 0) {
			location_sel = location_sel <= 0 ? (int)location_found_count - 1 : location_sel - 1;
		}
	} else if ((sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) && !searching) {
		/* Takes what is chosen (or the best) into the field, with a slash, to go on from. */
		if (location_found_count > 0) {
			char full[4096];
			location_text_of(location_found[location_sel >= 0 ? location_sel : 0], full, sizeof(full) - 2);
			strcat(full, "/");
			field_set(&location, full);
			location_refresh();
		}
	} else {
		char before[sizeof(location.text)];
		snprintf(before, sizeof(before), "%s", location.text);
		if (!field_edit_key(&location, sym, mods) && text[0] != '\0' && (mods & (KEYS_CTRL | KEYS_ALT)) == 0) {
			field_insert(&location, text);
		}
		if (strcmp(before, location.text) != 0) {
			location_refresh();
		}
	}
	win_redraw();
}

static void typeahead_key(const char *text) {
	if (!typing) {
		typing = true;
		field_set(&typeahead, "");
	}
	field_insert(&typeahead, text);
	long found = view_find_prefix(view, typeahead.text);
	if (found >= 0) {
		view_select_only(view, found);
		relayout();
		view_reveal(view, found);
		say("select %s", view->folder.entries[found].name);
	}
	timer_set(TIMER_TYPEAHEAD, typeahead_ms);
	win_redraw();
}

/* Alt+I, J, K and L are the arrow keys (up, left, down, right) as Mod+I J K L are the
 * directions in tw, with Ctrl as it goes with the arrows. With Shift they go the other
 * way, as Mod+Shift does there: J and L back and forward in the history, I to the
 * parent folder, K into the folder (or open the file). */
static void direction_keys(xkb_keysym_t *sym, const char **text, unsigned *mods) {
	if ((*mods & KEYS_ALT) == 0 || (*mods & ~(KEYS_ALT | KEYS_SHIFT | KEYS_CTRL)) != 0) {
		return;
	}
	xkb_keysym_t letter = *sym >= XKB_KEY_A && *sym <= XKB_KEY_Z ? *sym + (XKB_KEY_a - XKB_KEY_A) : *sym;
	xkb_keysym_t arrow;
	switch (letter) {
	case XKB_KEY_i:
		arrow = XKB_KEY_Up;
		break;
	case XKB_KEY_j:
		arrow = XKB_KEY_Left;
		break;
	case XKB_KEY_k:
		arrow = XKB_KEY_Down;
		break;
	case XKB_KEY_l:
		arrow = XKB_KEY_Right;
		break;
	default:
		return;
	}
	if ((*mods & KEYS_SHIFT) == 0) {
		*sym = arrow;
		*mods &= ~KEYS_ALT;
	} else if ((*mods & KEYS_CTRL) == 0) {
		if (arrow == XKB_KEY_Down) {
			*sym = XKB_KEY_Return;
			*mods = 0;
		} else {
			*sym = arrow;
			*mods = KEYS_ALT;
		}
	} else {
		return;
	}
	*text = "";
}

static void key(xkb_keysym_t sym, const char *text, unsigned mods) {
	direction_keys(&sym, &text, &mods);
	/* A question, asked over Quick Look too, takes the keys first. */
	if (quick_is_open() && !actions_modal()) {
		quick_key(sym, text, mods);
		return;
	}
	/* Escape ends what is being typed before it ends a job. */
	if (sym == XKB_KEY_Escape && mods == 0 && !actions_modal() && (editing || typing)) {
		if (editing) {
			location_key(sym, text, mods);
		} else {
			typeahead_end();
		}
		return;
	}
	if (actions_key(sym, text, mods)) {
		return;
	}
	if (editing) {
		location_key(sym, text, mods);
		return;
	}
	if (picking != BROWSE && sym == XKB_KEY_Escape && mods == 0) {
		actions_close();
		return;
	}
	if (picking != BROWSE && mods == KEYS_CTRL && (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter)) {
		accept_selection();
		return;
	}
	if (typing && (sym == XKB_KEY_BackSpace) && mods == 0) {
		field_key(&typeahead, sym, mods);
		if (typeahead.length == 0) {
			typeahead_end();
		} else {
			long found = view_find_prefix(view, typeahead.text);
			if (found >= 0) {
				view_select_only(view, found);
				relayout();
				view_reveal(view, found);
			}
			timer_set(TIMER_TYPEAHEAD, typeahead_ms);
		}
		win_redraw();
		return;
	}
	if (typing && sym == XKB_KEY_space && mods == 0) {
		/* A space goes on a name being looked for if some name has it there;
		 * if none does, the person is done typing and wants to look. */
		char longer[sizeof(typeahead.text) + 2];
		snprintf(longer, sizeof(longer), "%s ", typeahead.text);
		if (view_find_prefix(view, longer) >= 0) {
			typeahead_key(text);
			return;
		}
		typeahead_end();
	}
	for (size_t i = 0; i < LENGTH(bindings); i++) {
		if (bindings[i].sym == sym && bindings[i].mods == mods) {
			act(bindings[i].action);
			return;
		}
	}
	static const struct {
		xkb_keysym_t sym;
		enum move move;
	} moves[] = {
		{XKB_KEY_Left, MOVE_LEFT}, {XKB_KEY_Right, MOVE_RIGHT}, {XKB_KEY_Up, MOVE_UP},
		{XKB_KEY_Down, MOVE_DOWN}, {XKB_KEY_Page_Up, MOVE_PAGE_UP},
		{XKB_KEY_Page_Down, MOVE_PAGE_DOWN}, {XKB_KEY_Home, MOVE_HOME}, {XKB_KEY_End, MOVE_END},
	};
	for (size_t i = 0; i < LENGTH(moves); i++) {
		if (moves[i].sym == sym && (mods & KEYS_ALT) == 0) {
			relayout();
			long to = view_move(view, moves[i].move);
			if (to < 0) {
				return;
			}
			typeahead_end();
			if ((mods & KEYS_CTRL) != 0) {
				view->cursor = to;
			} else if ((mods & KEYS_SHIFT) != 0) {
				view_select_range(view, view->anchor, to, false);
			} else {
				view_select_only(view, to);
			}
			view_reveal(view, to);
			selection_changed();
			return;
		}
	}
	if (sym == XKB_KEY_space && (mods & KEYS_CTRL) != 0) {
		view_select_toggle(view, view->cursor);
		selection_changed();
		return;
	}
	if ((mods & (KEYS_CTRL | KEYS_ALT)) == 0 && text[0] != '\0') {
		if (!typing && (text[0] == '/' || text[0] == '~')) {
			location_open(text);
			location.selected = location.cursor;
			return;
		}
		typeahead_key(text);
	}
}

/* --- The mouse --------------------------------------------------------------- */

enum {
	band_edge = 16,    /* this near the edge of what is shown, a band scrolls */
	band_tick_ms = 30,
	band_step_most = 60,
	band_ticks_most = 10, /* made up for at once */
};

static void band_end(void) {
	band_keeps = false;
	dragging = DRAG_NONE;
	timer_set(TIMER_BAND, 0);
}

static void band_update(void) {
	int x0, y0, x1, y1;
	band_corners(&x0, &y0, &x1, &y1);
	for (size_t i = 0; i < view->folder.count; i++) {
		view->folder.entries[i].selected = band_keeps && view->folder.entries[i].banded;
	}
	view_select_rect(view, x0, y0, x1, y1, true);
}

/* How far past an edge of what is shown the pointer is, the way the view
 * scrolls: below 0 before its start, 0 well inside. */
static int band_beyond(void) {
	bool across = view->mode == VIEW_COMPACT;
	int at = across ? pointer_x - view_area.x : pointer_y - view_area.y - view->m.top;
	int length = across ? view_area.width : view_area.height - view->m.top;
	if (at < band_edge) {
		return at - band_edge;
	}
	return at > length - band_edge ? at - (length - band_edge) : 0;
}

static long long band_ticked; /* when it last scrolled, or began to */

static void band_begin(void) {
	band_ticked = now_ms();
	timer_set(TIMER_BAND, band_tick_ms);
}

/* Scrolls on, and comes again while there is somewhere to go. As far as the
 * time since calls for: a busy machine draws less often, and is not slower. */
static void band_tick(void) {
	int beyond = dragging == DRAG_BAND ? band_beyond() : 0, before = view->scroll;
	if (beyond == 0) {
		return;
	}
	long long since = MIN(now_ms() - band_ticked, band_ticks_most * band_tick_ms);
	int step = MAX(-band_step_most, MIN(beyond, band_step_most));
	view_scroll_by(view, (int)(step * MAX(since, band_tick_ms) / band_tick_ms), false);
	if (view->scroll != before) {
		band_update();
		win_redraw();
		band_begin();
	}
}

static void click_view(int x, int y, unsigned mods) {
	int rx = x - view_area.x, ry = y - view_area.y;
	enum column header = view_header_hit(view, rx, ry);
	if (header != COLUMN_NONE) {
		/* A click on the column sorts by it; on the same one again, the other way. */
		bool again = (int)view->sort == (int)header;
		view_resort(view, (enum sort_column)header, again && !view->descending);
		say("sort %d %d", (int)view->sort, view->descending ? 1 : 0);
		win_redraw();
		return;
	}
	long hit = view_hit(view, rx, ry);
	typeahead_end();
	if (hit < 0) {
		/* Empty space: a band begins; without Ctrl the selection is dropped. */
		band_keeps = (mods & KEYS_CTRL) != 0;
		if (!band_keeps) {
			view_select_none(view);
		}
		for (size_t i = 0; i < view->folder.count; i++) {
			view->folder.entries[i].banded = view->folder.entries[i].selected;
		}
		dragging = DRAG_BAND;
		band_x = rx + (view->mode == VIEW_COMPACT ? view->scroll : 0);
		band_y = ry + (view->mode == VIEW_COMPACT ? 0 : view->scroll);
		click_id = 0;
		selection_changed();
		return;
	}
	long long now = now_ms();
	if ((mods & KEYS_CTRL) != 0) {
		view_select_toggle(view, hit);
	} else if ((mods & KEYS_SHIFT) != 0) {
		view_select_range(view, view->anchor, hit, false);
	} else if (view->folder.entries[hit].id == click_id && now - click_time < 400) {
		view_select_only(view, hit);
		click_id = 0;
		open_selected();
		return;
	} else {
		/* Also among many selected: it is what was clicked. (Nothing is
		 * dragged, so the others need not be kept for a drag.) */
		view_select_only(view, hit);
	}
	click_id = view->folder.entries[hit].id;
	click_time = now;
	say("clicked %s selected %ld", view->folder.entries[hit].name, view_selected_count(view));
	selection_changed();
}

void open_in_new_tab(const char *path) {
	tab_open(path, false);
}

/* The place of the side pane at height y, or NULL; `row_top` is where its row begins. */
static const struct place *side_hit_at(int y, int *row_top) {
	int at = toolbar_height + 6;
	for (size_t i = 0; i < places_count; i++) {
		if (places_list[i].path == NULL) {
			at += side_heading_height(i);
			continue;
		}
		if (y >= at && y < at + side_row) {
			if (row_top != NULL) {
				*row_top = at;
			}
			return &places_list[i];
		}
		at += side_row;
	}
	return NULL;
}

static const struct place *side_hit(int y) {
	return side_hit_at(y, NULL);
}

/* In the rail the names are not there: the one under the pointer is told beside it. */
static void side_tooltip_draw(void) {
	int row_top;
	if (!side_visible || !side_rail || pointer_x < 0 || pointer_x >= side_size || dragging != DRAG_NONE ||
			pointer_y < toolbar_height || pointer_y >= height - status_height) {
		return;
	}
	const struct place *place = side_hit_at(pointer_y, &row_top);
	if (place == NULL) {
		return;
	}
	ui_font(font_size);
	int line = ui_line_height(), w = MIN(ui_text_width(place->label, strlen(place->label)) + 20, width - side_size - 20);
	int x = side_size + 6, y = row_top + (side_row - line - 10) / 2;
	ui_round(x - 1, y - 1, w + 2, line + 12, 6, colour_line, 255);
	ui_round(x, y, w, line + 10, 5, colour_toolbar, 255);
	ui_text(x + 10, y + 5, place->label, w - 14, colour_text);
}

static void click_side(int y) {
	const struct place *place = side_hit(y);
	if (place != NULL) {
		char *path = strdup(place->path); /* going rebuilds nothing, but a path in the list is not ours to hold */
		go(path, NULL);
		free(path);
	}
}

static void button(int x, int y, uint32_t which, bool pressed, unsigned mods) {
	if (!pressed) {
		/* A release ends what its press began, wherever it is made: a drag in the
		 * window, also with a dialog or menu come up meanwhile, or the viewer's. */
		quick_button(x, y, which, false, mods);
		if (dragging != DRAG_NONE && which == BTN_LEFT) {
			if (dragging == DRAG_BAND) {
				say("band %ld", view_selected_count(view));
			}
			band_end();
			win_redraw();
		}
		return;
	}
	if (quick_is_open() && !actions_modal()) {
		if (quick_contains(x, y)) {
			quick_button(x, y, which, true, mods);
			return;
		}
		if (quick_modified()) {
			message_set("The viewer has changes that are not saved");
			return;
		}
		quick_close(); /* a click anywhere else is what it would have been */
	}
	if (actions_button(x, y, which, mods)) {
		return;
	}
	if (which == BTN_SIDE || which == BTN_BACK) {
		act(ACTION_BACK);
		return;
	}
	if (which == BTN_EXTRA || which == BTN_FORWARD) {
		act(ACTION_FORWARD);
		return;
	}
	if (which == BTN_MIDDLE) {
		/* A tab is closed; a folder is opened in a new tab behind. */
		bool close_mark;
		int tab = tabbar_hit(x, y, &close_mark);
		if (tab >= 0 && tab < tab_count) {
			tab_close(tab);
		} else if (side_visible && x < side_size && y >= toolbar_height && y < height - status_height) {
			const struct place *place = side_hit(y);
			if (place != NULL && place->path[0] == '/') {
				tab_open(place->path, false);
			}
		} else if (x >= view_area.x && y >= view_area.y && !view->folder.trash) {
			long hit = view_hit(view, x - view_area.x, y - view_area.y);
			if (hit >= 0 && entry_is_dir(&view->folder.entries[hit])) {
				char *path = path_join(view->folder.path, view->folder.entries[hit].name);
				if (path != NULL) {
					tab_open(path, false);
				}
				free(path);
			}
		}
		return;
	}
	if (which == BTN_RIGHT && side_visible && x < side_size && y >= toolbar_height && y < height - status_height) {
		const struct place *place = side_hit(y);
		if (place != NULL) {
			actions_place_menu(x, y, place->path, place->pinned);
		}
		return;
	}
	if (which != BTN_LEFT) {
		return;
	}
	if (editing) {
		int row;
		if (dropdown_row_at(x, y, &row)) {
			location_visit(strdup(location_found[row]));
			return;
		}
		if (y < toolbar_height && x >= location_left()) {
			/* A click on the bar while it is open is the person's, as in any field. */
			field_click(&location, x, y, (mods & KEYS_SHIFT) != 0);
			win_redraw();
			return;
		}
		location_close();
		win_redraw();
	}
	if (y < toolbar_height) {
		location_open(view->folder.path != NULL ? view->folder.path : "/");
		return;
	}
	if (y >= height - status_height) {
		if (picking != BROWSE && x >= width - accept_width) {
			accept_selection();
		} else if (picking != BROWSE && x >= width - accept_width - cancel_width) {
			actions_close();
		}
		return;
	}
	bool close_mark;
	int tab = tabbar_hit(x, y, &close_mark);
	if (tab >= 0) {
		if (tab == tab_count) {
			act(ACTION_NEW_TAB);
		} else if (close_mark) {
			tab_close(tab);
		} else {
			tab_activate(tab);
		}
		return;
	}
	if (side_visible && x >= side_size - 2 && x <= side_size + 3) {
		dragging = DRAG_SIDE;
		return;
	}
	if (side_visible && x < side_size) {
		click_side(y);
		return;
	}
	click_view(x, y, mods);
}

/* Taken away with a button still down (another workspace was shown, say):
 * whatever was being dragged is over. */
static void pointer_left(void) {
	quick_let_go();
	if (dragging != DRAG_NONE) {
		say("pointer gone");
		band_end();
	}
}

static void motion(int x, int y, unsigned mods) {
	if (x >= 0 && pointer_x < 0) {
		say("pointer in"); /* the tests wait for it: a new window slides into place */
	}
	pointer_x = x;
	pointer_y = y;
	if (dragging == DRAG_BAND) {
		/* The pointer is the band's while the button is held, also outside
		 * the window. */
		band_update();
		if (due[TIMER_BAND] == 0 && band_beyond() != 0) {
			band_begin();
		}
		win_redraw();
		return;
	}
	if (quick_held()) {
		quick_motion(x, y, mods); /* a drag in the viewer, as the band above */
		return;
	}
	if (x < 0) {
		view->hover = -1;
		win_redraw();
		return;
	}
	if (actions_motion(x, y)) {
		return;
	}
	int row;
	if (dropdown_row_at(x, y, &row)) {
		if (row != location_sel) {
			location_sel = row;
			win_redraw();
		}
		win_cursor(SEAT_CURSOR_DEFAULT);
		return;
	}
	if (quick_is_open() && !actions_modal() && quick_contains(x, y)) {
		quick_motion(x, y, mods);
		return;
	}
	if (dragging == DRAG_SIDE) {
		/* Dragged down to nothing it collapses to the icons; dragged out again it is as wide as the pointer. */
		bool rail = x < side_collapse;
		if (rail != side_rail) {
			say("side %s", rail ? "rail" : "full");
		}
		side_rail = rail;
		side_size = rail ? side_rail_width : MIN(MAX(x, side_min), width / 2);
		win_redraw();
		return;
	}
	bool on_edge = side_visible && x >= side_size - 2 && x <= side_size + 3 && y > toolbar_height;
	win_cursor(on_edge ? SEAT_CURSOR_RESIZE_COLUMN : y < toolbar_height && x >= location_left() ?
		SEAT_CURSOR_TEXT : SEAT_CURSOR_DEFAULT);
	long hover = -1;
	if (quick_contains(x, y)) {
		hover = view_hit(view, x - view_area.x, y - view_area.y);
	}
	view->hover = hover;
	win_redraw(); /* the toolbar's and the pane's hover are drawn from the pointer too */
}

static void view_wheel(int x, int y, int delta, bool wheel) {
	if (x < view_area.x || y < view_area.y) {
		return;
	}
	view_scroll_by(view, delta, wheel);
	say("scroll %d %d", view->scroll, view->m.cell_width);
	if (dragging == DRAG_BAND) {
		band_update();
	}
	view->hover = view_hit(view, x - view_area.x, y - view_area.y);
	win_redraw();
}

/* The compact view is the one that runs across: sideways moves it too. */
static void sideways(int x, int y, int delta, bool wheel, unsigned mods) {
	(void)mods;
	if (!actions_modal() && !quick_is_open() && view->mode == VIEW_COMPACT) {
		view_wheel(x, y, delta, wheel);
	}
}

static void scroll(int x, int y, int delta, bool wheel, unsigned mods) {
	if (actions_scroll(delta, wheel) || actions_modal()) {
		return;
	}
	if (quick_is_open()) {
		quick_scroll(x, y, delta, wheel, mods);
		return;
	}
	if ((mods & KEYS_CTRL) != 0) {
		if (wheel) {
			zoom(delta < 0 ? 1 : -1);
		}
		return;
	}
	view_wheel(x, y, delta, wheel);
}

static void timer(void) {
	long long now = now_ms();
	for (int i = 0; i < TIMER_COUNT; i++) {
		if (due[i] != 0 && due[i] <= now) {
			due[i] = 0;
			switch ((enum timer)i) {
			case TIMER_RELOAD:
				reload();
				break;
			case TIMER_TYPEAHEAD:
				typeahead_end();
				break;
			case TIMER_MESSAGE:
				message[0] = '\0';
				win_redraw();
				break;
			case TIMER_PROGRESS:
				actions_timer(TIMER_PROGRESS);
				break;
			case TIMER_BAND:
				band_tick();
				break;
			case TIMER_COUNT:
				break;
			}
		}
	}
	timers_arm();
}

static const struct win_app app = {
	.app_id = "tw-files",
	.title = "Files",
	.font = font,
	.width = first_width,
	.height = first_height,
	.draw = draw,
	.key = key,
	.button = button,
	.motion = motion,
	.left = pointer_left,
	.scroll = scroll,
	.sideways = sideways,
	.timer = timer,
	.closed = actions_close,
	.suspended = quick_suspended,
};

int main(int argc, char **argv) {
	const char *start = NULL;
	char *start_decoded = NULL;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-d") == 0) {
			verbose = true;
		} else if (strcmp(argv[i], "--pick-folder") == 0) {
			picking = PICK_FOLDER;
		} else if (strcmp(argv[i], "--pick-files") == 0) {
			picking = PICK_FILES;
		} else if (argv[i][0] != '-') {
			/* A folder, or its file:// address, as a program that opens
			 * folders is started with. */
			free(start_decoded);
			start_decoded = strncmp(argv[i], "file://", 7) == 0 ? path_unescape(argv[i] + 7) : NULL;
			start = start_decoded != NULL ? start_decoded : argv[i];
		} else {
			fprintf(stderr, "usage: tw-files [-d] [--pick-folder | --pick-files] [folder]\n");
			return 2;
		}
	}
	if (picking != BROWSE) {
		/* Programs opened from the manager must never inherit the reply pipe. */
		reply = fdopen(fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3), "w");
		if (reply == NULL || freopen("/dev/null", "w", stdout) == NULL) {
			return 1;
		}
	}
	const char *env = getenv("HOME");
	if (env == NULL || env[0] == '\0') {
		const struct passwd *user = getpwuid(getuid());
		env = user != NULL ? user->pw_dir : "/";
	}
	home = strdup(env);
	view_init(view);
	if (!win_connect(&app)) {
		return 1;
	}
	places_build();
	actions_init();
	look_init();
	watch_fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	if (watch_fd >= 0) {
		win_watch(watch_fd, watch_ready);
	}
	if (!view_go(view, start != NULL ? start : home, NULL) && !view_go(view, home, NULL) &&
			!view_go(view, "/", NULL)) {
		fprintf(stderr, "tw-files: cannot read any folder\n");
		win_disconnect();
		return 1;
	}
	win_open();
	shown();
	win_run();
	bool ok = !accepted || write_selection();
	if (reply != NULL && fclose(reply) != 0) {
		ok = false;
	}
	quick_close();
	actions_exit();
	look_close();
	win_disconnect();
	for (int i = 0; i < tab_count; i++) {
		view_close(&tabs[i]);
	}
	probe_forget(&space_probe);
	probe_forget(&trash_probe);
	probe_forget(&pins_probe);
	free(space_path);
	places_clear();
	location_results_clear();
	jump_free(&location_index);
	free(title_shown);
	free(start_decoded);
	free(home);
	if (watch_fd >= 0) {
		close(watch_fd);
	}
	return ok ? 0 : 1;
}

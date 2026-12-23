/*
 * What is done to files from the window: the clipboard, copying, moving,
 * trashing, deleting, renaming, making folders, undo; the menus that offer
 * them and the dialogs that ask about them, and the job card that shows how a
 * long one is going.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <grp.h>
#include <linux/input-event-codes.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../common/file.h"
#include "../common/path.h"
#include "../common/win.h"
#include "apps.h"
#include "files.h"
#include "mime.h"
#include "ops.h"
#include "popup.h"
#include "quick.h"
#include "trash.h"
#include "ui.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

/* --- Paths of what is selected ------------------------------------------------------ */

static const char gnome_type[] = "x-special/gnome-copied-files";
static const char uri_type[] = "text/uri-list";

/* The entries selected, as indexes; the one the keyboard is on if none is. */
static size_t selected_indexes(long **indexes) {
	size_t count = 0;
	*indexes = calloc(view->folder.count + 1, sizeof(**indexes));
	for (size_t i = 0; *indexes != NULL && i < view->folder.count; i++) {
		if (view->folder.entries[i].selected) {
			(*indexes)[count++] = (long)i;
		}
	}
	return count;
}

static char *uri_of(const char *path) {
	char *escaped = trash_escape(path), *uri = NULL;
	if (escaped != NULL && asprintf(&uri, "file://%s", escaped) < 0) {
		uri = NULL;
	}
	free(escaped);
	return uri;
}

/* --- Undo ------------------------------------------------------------------------------ */

struct history {
	struct {
		struct step *steps;
		size_t count;
	} items[undo_depth];
	size_t count;
};
static struct history undoable, redoable;

static void history_push(struct history *history, struct step *steps, size_t count) {
	if (count == 0) {
		steps_free(steps, count);
		return;
	}
	if (history->count == undo_depth) {
		steps_free(history->items[0].steps, history->items[0].count);
		memmove(&history->items[0], &history->items[1], (undo_depth - 1) * sizeof(history->items[0]));
		history->count--;
	}
	history->items[history->count].steps = steps;
	history->items[history->count++].count = count;
}

static void history_clear(struct history *history) {
	for (size_t i = 0; i < history->count; i++) {
		steps_free(history->items[i].steps, history->items[i].count);
	}
	history->count = 0;
}

/* --- Jobs --------------------------------------------------------------------------------- */

enum origin {
	ORIGIN_ACTION,
	ORIGIN_UNDO,
	ORIGIN_REDO,
};
/* What a job is, kept with it (ops.h) however many wait. */
struct task {
	const char *title;
	enum origin origin;
};
static bool card_shown;
static bool leaving;          /* the window is to close once the jobs are done */
static long long job_bytes, job_total;
static char job_what[256];
static int job_errors;
static char job_last_error[320];
static char **select_after;   /* names to select in this folder once it is read again */
static size_t select_after_count;
static struct {
	int x, y, w, h, cancel_x, cancel_w;
} card;

static void on_watch(int fd, bool on) {
	win_watch(fd, on ? job_ready : NULL);
}

static void on_progress(long long done, long long all, const char *what) {
	job_bytes = done;
	job_total = all;
	snprintf(job_what, sizeof(job_what), "%s", what);
	if (card_shown) {
		win_redraw();
	}
}

static const char *job_title(void) {
	const struct task *task = job_owner();
	return task != NULL ? task->title : "";
}

/* What the card calls the job running, and how many wait behind it. */
static void job_heading(char *text, size_t size) {
	if (job_waiting() > 0) {
		snprintf(text, size, "%s, %zu waiting", job_title(), job_waiting());
	} else {
		snprintf(text, size, "%s", job_title());
	}
}

static void conflict_done(int button, const char *text, void *data) {
	(void)text;
	(void)data;
	say("conflict answered %d", button);
	static const enum answer answers[] = {ANSWER_SKIP, ANSWER_SKIP_ALL, ANSWER_KEEP_BOTH,
		ANSWER_REPLACE, ANSWER_REPLACE_ALL, ANSWER_CANCEL};
	job_answer(answers[button]);
}

static void on_conflict(const char *source, const char *target, bool folder) {
	char *text = NULL;
	if (asprintf(&text, folder ? "This folder already contains a folder named \"%s\".\nDo you want to merge "
			"into it, replacing the files that have the same names?" :
			"This folder already contains a file named \"%s\".\nDo you want to replace it with the one "
			"you are %s?", path_base(target), job_title()[0] == 'M' ? "moving" : "copying") < 0) {
		job_answer(ANSWER_SKIP);
		return;
	}
	(void)source;
	say("conflict %s", path_base(target));
	struct dialog dialog = {
		.title = strdup(folder ? "Folder Conflict" : "File Conflict"),
		.text = text,
		.buttons = {strdup("Skip"), strdup("Skip All"), strdup("Keep Both"), strdup("Replace"),
			strdup("Replace All"), strdup("Cancel")},
		.focus = 0,
		.cancel = 5,
		.done = conflict_done,
	};
	dialog_open(&dialog);
	win_redraw();
}

static void on_error(const char *what, const char *why) {
	job_errors++;
	if (strcmp(why, strerror(EXDEV)) == 0 && strcmp(job_title(), "Restoring") == 0) {
		snprintf(job_last_error, sizeof(job_last_error), "\"%s\" cannot be put back: its place is on "
			"another drive than the trash now. It stays in the trash.", path_base(what));
	} else if (strcmp(why, strerror(EXDEV)) == 0) {
		snprintf(job_last_error, sizeof(job_last_error), "\"%s\" cannot be moved to the trash: there is "
			"no trash on its drive. Shift+Delete deletes it for good.", path_base(what));
	} else {
		snprintf(job_last_error, sizeof(job_last_error), "\"%s\": %s", path_base(what), why);
	}
}

/* The names, in this folder, of what a job made or moved here. */
static void select_after_collect(const struct step *done, size_t count) {
	for (size_t i = 0; i < select_after_count; i++) {
		free(select_after[i]);
	}
	free(select_after);
	select_after = NULL;
	select_after_count = 0;
	if (view->folder.path == NULL || view->folder.trash) {
		return;
	}
	select_after = calloc(count + 1, sizeof(*select_after));
	for (size_t i = 0; select_after != NULL && i < count; i++) {
		const char *made = done[i].kind == STEP_MKDIR || done[i].kind == STEP_CREATE ? done[i].a :
			done[i].kind == STEP_COPY || done[i].kind == STEP_MOVE || done[i].kind == STEP_LINK ? done[i].b : NULL;
		if (made == NULL) {
			continue;
		}
		char *parent = path_parent(made);
		if (parent != NULL && strcmp(parent, view->folder.path) == 0) {
			select_after[select_after_count++] = strdup(path_base(made));
		}
		free(parent);
	}
}

/* The last job of those the window was waiting for before it closes. */
static void leave_if_done(void) {
	if (leaving && !job_busy()) {
		win_quit();
	}
}

static void on_dropped(void *owner) {
	free(owner);
	leave_if_done();
}

static void on_finished(void *owner, bool cancelled, struct step *done, size_t done_count,
		struct step *undo, size_t undo_count) {
	struct task *task = owner;
	enum origin origin = task != NULL ? task->origin : ORIGIN_ACTION;
	free(task);
	say("job done");
	/* One waiting behind it goes on, and the card with it. */
	card_shown = card_shown && job_waiting() > 0;
	job_bytes = job_total = 0;
	job_what[0] = '\0';
	if (job_waiting() == 0) {
		timer_set(TIMER_PROGRESS, 0);
	}
	select_after_collect(done, done_count);
	/* What undoes it goes the other way from the one it came from. */
	if (done_count > 0) {
		if (origin == ORIGIN_ACTION) {
			history_clear(&redoable);
			history_push(&undoable, undo, undo_count);
		} else if (origin == ORIGIN_UNDO) {
			history_push(&redoable, undo, undo_count);
		} else {
			history_push(&undoable, undo, undo_count);
		}
		undo = NULL; /* the history has it now */
	}
	steps_free(undo, undo_count);
	steps_free(done, done_count);
	if (cancelled) {
		message_set("Cancelled");
	} else if (job_errors > 0) {
		message_set("%s%s", job_errors > 1 ? "Some things could not be done. The last: " : "", job_last_error);
	}
	job_errors = 0;
	reload();
	/* The new things are selected, and the first shown: not under a menu or a question,
	 * which is about what was selected when it opened. */
	if (select_after_count > 0 && !actions_modal()) {
		view_select_none(view);
		for (size_t i = 0; i < select_after_count; i++) {
			long found = folder_find(&view->folder, select_after[i]);
			if (found >= 0) {
				view->folder.entries[found].selected = true;
				if (i == 0) {
					view->cursor = view->anchor = found;
					view->reveal = found;
				}
			}
		}
	}
	win_redraw();
	leave_if_done();
}

static const struct job_events job_callbacks = {
	.watch = on_watch,
	.progress = on_progress,
	.conflict = on_conflict,
	.error = on_error,
	.finished = on_finished,
	.dropped = on_dropped,
};

void actions_init(void) {
	job_events_set(&job_callbacks);
}

static void menus_exit(void);

void actions_exit(void) {
	leaving = false;
	job_cancel_all();
	history_clear(&undoable);
	history_clear(&redoable);
	for (size_t i = 0; i < select_after_count; i++) {
		free(select_after[i]);
	}
	free(select_after);
	select_after = NULL;
	menu_close();
	while (dialog_is_open()) {
		dialog_close();
	}
	picker_close();
	menus_exit();
}

/* Starts a job; the steps are taken over. */
static void start(struct step *steps, size_t count, const char *title, enum origin from) {
	if (steps == NULL || count == 0) { /* nothing, or no memory to say what */
		free(steps);
		return;
	}
	struct task *task = malloc(sizeof(*task));
	if (task == NULL) {
		steps_free(steps, count);
		return;
	}
	*task = (struct task){title, from};
	bool first = !job_busy();
	if (first) {
		job_bytes = job_total = 0;
		job_what[0] = '\0';
	}
	if (job_start(steps, count, task)) {
		if (first) {
			timer_set(TIMER_PROGRESS, progress_after_ms);
		}
		win_redraw();
	} else {
		free(task);
		message_set("Could not start: %s", strerror(errno));
	}
}

static void close_answered(int button, const char *text, void *data) {
	(void)text;
	(void)data;
	if (button == 1) {
		leaving = false;
		job_cancel_all();
		win_quit();
	} else {
		leaving = false;
	}
}

void actions_close(void) {
	if (quick_modified()) {
		quick_ask_close(); /* the window stays; closing it again is then the person's */
		return;
	}
	if (!job_busy()) {
		win_quit();
		return;
	}
	say("close asked");
	if (leaving) {
		return; /* asked already */
	}
	leaving = true;
	menu_close();
	picker_close();
	struct dialog dialog = {
		.title = strdup("Still Working"),
		.text = strdup("Closing now would leave the work half done. If it ends while this is asked, "
			"the window closes by itself."),
		.buttons = {strdup("Keep Open"), strdup("Stop and Close")},
		.focus = 0,
		.cancel = 0,
		.done = close_answered,
	};
	dialog_open(&dialog);
	win_redraw();
}

static struct step *steps_new(size_t count) {
	return calloc(count + 1, sizeof(struct step));
}

/* --- The clipboard ----------------------------------------------------------------------------- */

static void clipboard_put(bool cut) {
	long *indexes;
	size_t count = selected_indexes(&indexes);
	if (count == 0 || view->folder.trash) {
		free(indexes);
		return;
	}
	/* Written as streams: there may be very many names. */
	char *text[3] = {0};
	size_t length[3] = {0};
	FILE *stream[3];
	bool open = true;
	for (int i = 0; i < 3; i++) {
		stream[i] = open_memstream(&text[i], &length[i]);
		open = open && stream[i] != NULL;
	}
	FILE *gnome = stream[0], *uris = stream[1], *plain = stream[2];
	if (open) {
		fputs(cut ? "cut" : "copy", gnome);
	}
	for (size_t i = 0, put = 0; open && i < count; i++) {
		char *path = entry_path(&view->folder, &view->folder.entries[indexes[i]]);
		char *uri = path != NULL ? uri_of(path) : NULL;
		if (uri != NULL) {
			fprintf(gnome, "\n%s", uri);
			fprintf(uris, "%s\r\n", uri);
			fprintf(plain, "%s%s", put++ > 0 ? "\n" : "", path);
		}
		free(uri);
		free(path);
	}
	for (int i = 0; i < 3; i++) {
		open = stream[i] != NULL && fclose(stream[i]) == 0 && open;
	}
	if (!open) {
		for (int i = 0; i < 3; i++) {
			free(text[i]);
		}
		free(indexes);
		message_set("Not enough memory to copy that many");
		return;
	}
	struct win_mime types[] = {
		{gnome_type, text[0]},
		{uri_type, text[1]},
		{"text/plain;charset=utf-8", text[2]},
	};
	win_clipboard_set(types, sizeof(types) / sizeof(types[0]));
	say("%s %zu", cut ? "cut" : "copy", count);
	for (int i = 0; i < 3; i++) {
		free(text[i]);
	}
	free(indexes);
	message_set("%zu item%s %s", count, count == 1 ? "" : "s", cut ? "cut" : "copied");
}

/* The paths on the clipboard, and whether they are to be moved. */
static char **clipboard_paths(size_t *count, bool *cut) {
	*count = 0;
	*cut = false;
	size_t length;
	char *text = win_clipboard_get(gnome_type, &length);
	bool gnome = text != NULL;
	if (text == NULL) {
		text = win_clipboard_get(uri_type, &length);
	}
	if (text == NULL) {
		return NULL;
	}
	char **paths = calloc(length / 5 + 2, sizeof(*paths));
	char *line = text, *next;
	bool first = gnome;
	for (; paths != NULL && line != NULL && *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next++ = '\0';
		}
		line[strcspn(line, "\r")] = '\0';
		if (first) {
			*cut = strcmp(line, "cut") == 0;
			first = false;
			continue;
		}
		if (strncmp(line, "file://", 7) != 0) {
			continue; /* comments, and what is not a local file */
		}
		const char *path = line + 7;
		if (*path != '/') {
			path = strchr(path, '/'); /* file://localhost/path */
		}
		if (path != NULL) {
			/* Without the "/" some programs end a folder with: the name in
			 * the new place is what follows the last one. */
			char *decoded = trash_unescape(path);
			char *clean = decoded != NULL ? path_clean(decoded) : NULL;
			free(decoded);
			if (clean != NULL && strcmp(clean, "/") != 0) {
				paths[(*count)++] = clean;
			} else {
				free(clean);
			}
		}
	}
	free(text);
	return paths;
}

static void paths_free(char **paths, size_t count) {
	for (size_t i = 0; i < count; i++) {
		free(paths[i]);
	}
	free(paths);
}

/* Pastes into a folder: copies, or moves what was cut. */
static void paste_into(const char *folder) {
	size_t count;
	bool cut;
	char **paths = clipboard_paths(&count, &cut);
	if (paths == NULL || count == 0) {
		paths_free(paths, count);
		return;
	}
	struct step *steps = steps_new(count);
	size_t used = 0;
	for (size_t i = 0; steps != NULL && i < count; i++) {
		/* However each was reached: by a link or not. */
		char *parent = path_parent(paths[i]);
		struct stat from, to;
		bool same_folder = parent != NULL && stat(parent, &from) == 0 && stat(folder, &to) == 0 &&
			from.st_dev == to.st_dev && from.st_ino == to.st_ino;
		free(parent);
		char *target = NULL;
		if (same_folder && cut) {
			continue; /* moved to where it is */
		}
		if (same_folder) {
			char *fresh = name_unique(folder, path_base(paths[i]), false);
			target = fresh != NULL ? path_join(folder, fresh) : NULL;
			free(fresh);
		} else {
			target = path_join(folder, path_base(paths[i]));
		}
		if (target != NULL) {
			steps[used++] = step_make(cut ? STEP_MOVE : STEP_COPY, paths[i], target, NULL);
		}
		free(target);
	}
	say("%s %zu", cut ? "move" : "paste", used);
	start(steps, used, cut ? "Moving" : "Copying", ORIGIN_ACTION);
	if (cut) {
		win_clipboard_clear(); /* what was cut is only moved once */
	}
	paths_free(paths, count);
}

static bool clipboard_has_files(void) {
	return win_clipboard_has(gnome_type) || win_clipboard_has(uri_type);
}

/* --- Rename -------------------------------------------------------------------------------------- */

static struct field rename_field;
static bool renaming;
static char *rename_from;

static void rename_end(void) {
	renaming = false;
	view->edit = -1;
	view->edit_field = NULL;
	free(rename_from);
	rename_from = NULL;
	win_cursor(WIN_CURSOR_DEFAULT);
	win_redraw();
}

static void rename_start(void) {
	long selected = view_selected_count(view) == 1 ? view_selected_first(view) : -1;
	if (selected < 0 || view->folder.trash) {
		return;
	}
	const char *name = view->folder.entries[selected].name;
	field_set(&rename_field, name);
	/* Everything but the extension, as Thunar selects it (not for a folder). */
	const char *dot = strrchr(name, '.');
	size_t stem = !entry_is_dir(&view->folder.entries[selected]) && dot != NULL && dot != name ?
		(size_t)(dot - name) : strlen(name);
	rename_field.selected = 0;
	rename_field.cursor = stem;
	rename_from = strdup(name);
	renaming = true;
	view->edit = selected;
	view->edit_field = &rename_field;
	relayout();
	view_reveal(view, selected);
	say("rename %s", name);
	win_redraw();
}

void actions_reloaded(void) {
	if (renaming && view->edit < 0) {
		say("rename gone"); /* what was being renamed is */
		rename_end();
	}
}

static void rename_commit(void) {
	char *old = rename_from != NULL ? strdup(rename_from) : NULL;
	char *name = strdup(rename_field.text);
	rename_end();
	if (old == NULL || name == NULL || name[0] == '\0' || strcmp(name, old) == 0) {
		free(old);
		free(name);
		return;
	}
	if (strchr(name, '/') != NULL) {
		message_set("The name cannot contain slashes");
	} else {
		char *from = path_join(view->folder.path, old), *to = path_join(view->folder.path, name);
		struct stat info;
		if (from != NULL && to != NULL && lstat(to, &info) == 0 && !file_same_entry(from, to)) {
			message_set("The name \"%s\" is already used in this folder. Please use a different name.", name);
		} else if (from != NULL && to != NULL) {
			struct step *steps = steps_new(1);
			if (steps != NULL) {
				steps[0] = step_make(STEP_MOVE, from, to, NULL);
				say("renamed %s", name);
				start(steps, 1, "Renaming", ORIGIN_ACTION);
			}
		}
		free(from);
		free(to);
	}
	free(old);
	free(name);
}

/* --- Dialogs ------------------------------------------------------------------------------------- */

static void new_folder_done(int button, const char *text, void *data) {
	(void)data;
	if (button != 1 || text[0] == '\0') {
		return;
	}
	if (strchr(text, '/') != NULL) {
		message_set("The name cannot contain slashes");
		return;
	}
	char *path = path_join(view->folder.path, text);
	struct stat info;
	if (path != NULL && lstat(path, &info) == 0) {
		message_set("The name \"%s\" is already used in this folder. Please use a different name.", text);
	} else if (path != NULL) {
		struct step *steps = steps_new(1);
		steps[0] = step_make(STEP_MKDIR, path, NULL, NULL);
		say("mkdir %s", text);
		start(steps, 1, "Creating", ORIGIN_ACTION);
	}
	free(path);
}

static void new_folder(void) {
	if (view->folder.trash || view->folder.path == NULL) {
		return;
	}
	char *name = name_unique(view->folder.path, "New Folder", false);
	struct dialog dialog = {
		.title = strdup("Create New Folder"),
		.text = strdup("Enter the name of the new folder:"),
		.field = true,
		.buttons = {strdup("Cancel"), strdup("Create")},
		.focus = 1,
		.cancel = 0,
		.done = new_folder_done,
	};
	/* "New Folder" if that is free; else the numbered one. */
	char *plain = path_join(view->folder.path, "New Folder");
	struct stat info;
	bool taken = plain != NULL && lstat(plain, &info) == 0;
	free(plain);
	field_set(&dialog.edit, taken && name != NULL ? name : "New Folder");
	dialog.edit.selected = 0;
	free(name);
	dialog_open(&dialog);
	win_redraw();
}

struct delete_data {
	struct step *steps;
	size_t count;
	bool empty;
};

static void delete_done(int button, const char *text, void *data) {
	(void)text;
	struct delete_data *delete = data;
	if (button == 1) {
		start(delete->steps, delete->count, "Deleting", ORIGIN_ACTION);
	} else {
		steps_free(delete->steps, delete->count);
	}
	free(delete);
}

static void confirm(const char *title, const char *text, const char *yes, struct step *steps,
		size_t count) {
	struct delete_data *data = calloc(1, sizeof(*data));
	if (data == NULL || steps == NULL) {
		steps_free(steps, count);
		free(data);
		return;
	}
	data->steps = steps;
	data->count = count;
	struct dialog dialog = {
		.title = strdup(title),
		.text = strdup(text),
		.buttons = {strdup("Cancel"), strdup(yes)},
		.focus = 0,
		.cancel = 0,
		.done = delete_done,
		.data = data,
	};
	dialog_open(&dialog);
	win_redraw();
}

/* Trashing, or deleting for good what is in the trash or when asked. */
static void remove_selected(bool for_good) {
	long *indexes;
	size_t count = selected_indexes(&indexes);
	if (count == 0) {
		free(indexes);
		return;
	}
	struct step *steps = steps_new(count);
	for (size_t i = 0; steps != NULL && i < count; i++) {
		const struct entry *entry = &view->folder.entries[indexes[i]];
		if (view->folder.trash) {
			steps[i] = step_make(STEP_PURGE, NULL, entry->stored, entry->trash);
		} else {
			char *path = entry_path(&view->folder, entry);
			steps[i] = step_make(for_good ? STEP_DELETE : STEP_TRASH, path, NULL, NULL);
			free(path);
		}
	}
	if (for_good || view->folder.trash) {
		char *text = NULL;
		int made = count == 1 ?
			asprintf(&text, "Are you sure that you want to permanently delete \"%s\"?\nIf you delete an "
				"item, it will be permanently lost.", view->folder.entries[indexes[0]].name) :
			asprintf(&text, "Are you sure that you want to permanently delete the %zu selected "
				"items?\nIf you delete them, they will be permanently lost.", count);
		if (made < 0) {
			text = NULL; /* left undefined by a failed asprintf() */
		}
		confirm("Delete Permanently", text != NULL ? text : "", "Delete", steps, count);
		free(text);
	} else {
		say("trash %zu", count);
		start(steps, count, "Moving to the trash", ORIGIN_ACTION);
	}
	free(indexes);
}

static void restore_selected(void) {
	long *indexes;
	size_t count = selected_indexes(&indexes);
	struct step *steps = steps_new(count);
	for (size_t i = 0; steps != NULL && i < count; i++) {
		const struct entry *entry = &view->folder.entries[indexes[i]];
		steps[i] = step_make(STEP_RESTORE, entry->original, entry->stored, entry->trash);
	}
	say("restore %zu", count);
	start(steps, count, "Restoring", ORIGIN_ACTION);
	free(indexes);
}

static void empty_trash(void) {
	struct step *steps = steps_new(1);
	if (steps != NULL) {
		steps[0] = step_make(STEP_EMPTY, NULL, NULL, NULL);
	}
	confirm("Empty Trash", "Do you want to permanently delete all the items in the Trash?\nIf you "
		"choose to empty the Trash, all items in it will be permanently lost.", "Empty Trash", steps, 1);
}

static void duplicate_or_link(bool link) {
	long *indexes;
	size_t count = selected_indexes(&indexes);
	if (view->folder.trash || view->folder.path == NULL) {
		free(indexes);
		return;
	}
	struct step *steps = steps_new(count);
	size_t used = 0;
	for (size_t i = 0; steps != NULL && i < count; i++) {
		const struct entry *entry = &view->folder.entries[indexes[i]];
		char *path = entry_path(&view->folder, entry);
		char *fresh = name_unique(view->folder.path, entry->name, link);
		char *target = fresh != NULL ? path_join(view->folder.path, fresh) : NULL;
		if (path != NULL && target != NULL) {
			steps[used++] = step_make(link ? STEP_LINK : STEP_COPY, path, target, NULL);
		}
		free(path);
		free(fresh);
		free(target);
	}
	start(steps, used, link ? "Linking" : "Copying", ORIGIN_ACTION);
	free(indexes);
}

static void undo_redo(bool redo) {
	struct history *from = redo ? &redoable : &undoable;
	if (from->count == 0) {
		message_set(redo ? "Nothing to redo" : "Nothing to undo");
		return;
	}
	if (job_busy()) {
		message_set("Wait for the current job to end first");
		return;
	}
	from->count--;
	struct step *steps = from->items[from->count].steps;
	size_t count = from->items[from->count].count;
	say("%s %zu", redo ? "redo" : "undo", count);
	start(steps, count, redo ? "Redoing" : "Undoing", redo ? ORIGIN_REDO : ORIGIN_UNDO);
}

enum {
	MENU_OPEN = 1,
	MENU_CUT,
	MENU_COPY,
	MENU_PASTE,
	MENU_PASTE_INTO,
	MENU_TRASH,
	MENU_DELETE,
	MENU_RENAME,
	MENU_LINK,
	MENU_DUPLICATE,
	MENU_NEW_FOLDER,
	MENU_SELECT_ALL,
	MENU_SORT_NAME,
	MENU_SORT_SIZE,
	MENU_SORT_TYPE,
	MENU_SORT_DATE,
	MENU_ASCENDING,
	MENU_DESCENDING,
	MENU_RESTORE,
	MENU_EMPTY_TRASH,
	MENU_OPEN_IN_TAB,
	MENU_OPEN_IN_WINDOW,
	MENU_PROPERTIES,
	MENU_PIN,
	MENU_UNPIN,
	MENU_OTHER_APP,
	MENU_PLACE_OPEN,
	MENU_PLACE_TAB,
	MENU_PLACE_WINDOW,
	MENU_PLACE_RENAME,
	MENU_PLACE_UNPIN,
	MENU_PLACE_PIN,
	MENU_CUSTOM,       /* and the ones after it, one for each custom action */
	MENU_WITH = 1000,  /* and the ones after it, one for each program in Open With */
};

/* --- Custom actions and Properties ------------------------------------------------------------- */

/* `text` quoted for /bin/sh, appended to *out. */
static void quote_append(char **out, const char *text) {
	char *quoted = malloc(strlen(text) * 4 + 3), *at = quoted;
	if (quoted == NULL) {
		return;
	}
	*at++ = '\'';
	for (const char *c = text; *c != '\0'; c++) {
		if (*c == '\'') {
			at += sprintf(at, "'\\''");
		} else {
			*at++ = *c;
		}
	}
	*at++ = '\'';
	*at = '\0';
	char *joined = NULL;
	if (asprintf(&joined, "%s%s", *out, quoted) >= 0) {
		free(*out);
		*out = joined;
	}
	free(quoted);
}

static void custom_run(size_t index, bool folder_shown) {
	const struct custom_action *action = &custom_actions[index];
	long *indexes;
	size_t count = selected_indexes(&indexes);
	if (folder_shown) {
		count = 0; /* a key is for the folder, whatever is selected */
	}
	char *command = strdup(""), *first = NULL, *all = strdup(""), *name = NULL;
	for (size_t i = 0; i < count; i++) {
		char *path = entry_path(&view->folder, &view->folder.entries[indexes[i]]);
		if (path == NULL) {
			continue;
		}
		if (first == NULL) {
			first = strdup(path);
			name = strdup(view->folder.entries[indexes[i]].name);
		}
		if (i > 0) {
			char *spaced = NULL;
			if (asprintf(&spaced, "%s ", all) >= 0) {
				free(all);
				all = spaced;
			}
		}
		quote_append(&all, path);
		free(path);
	}
	/* With nothing selected, the folder shown is the one file. */
	if (first == NULL && view->folder.path != NULL) {
		first = strdup(view->folder.path);
		name = strdup(path_base(view->folder.path));
		quote_append(&all, view->folder.path); /* all is "" here */
	}
	for (const char *at = action->command; *at != '\0' && command != NULL; at++) {
		char *joined = NULL;
		if (at[0] == '%' && at[1] == 'f' && first != NULL) {
			quote_append(&command, first);
			at++;
		} else if (at[0] == '%' && at[1] == 'F' && all != NULL) {
			joined = NULL;
			if (asprintf(&joined, "%s%s", command, all) >= 0) {
				free(command);
				command = joined;
			}
			at++;
		} else if (at[0] == '%' && at[1] == 'n' && name != NULL) {
			quote_append(&command, name);
			at++;
		} else if (at[0] == '%' && at[1] == 'd' && view->folder.path != NULL) {
			quote_append(&command, view->folder.path);
			at++;
		} else if (asprintf(&joined, "%s%c", command, *at) >= 0) {
			free(command);
			command = joined;
		}
	}
	if (command != NULL) {
		say("custom %s", action->name);
		spawn((char *[]){"/bin/sh", "-c", command, NULL});
	}
	free(command);
	free(first);
	free(all);
	free(name);
	free(indexes);
}

/* The custom actions that apply to what is selected, into a menu. */
static void custom_menu(struct menu *menu) {
	long selected = view_selected_count(view);
	bool one_folder = selected == 1 && entry_is_dir(&view->folder.entries[view_selected_first(view)]);
	bool added = false;
	for (size_t i = 0; i < sizeof(custom_actions) / sizeof(custom_actions[0]); i++) {
		const struct custom_action *action = &custom_actions[i];
		bool applies = selected == 0 ? action->on_nothing : one_folder ? action->on_folder :
			(action->on_files && !one_folder);
		if (applies && !view->folder.trash) {
			if (!added) {
				menu_separator(menu);
				added = true;
			}
			menu_add(menu, action->name, NULL, MENU_CUSTOM + (int)i, true);
		}
	}
}

static const char *permissions_text(mode_t mode, char *out) {
	static const char kinds[] = "?pc?d?b?-?l?s???";
	out[0] = kinds[(mode >> 12) & 15];
	const char *letters = "rwxrwxrwx";
	for (int i = 0; i < 9; i++) {
		out[1 + i] = (mode & (1u << (8 - i))) != 0 ? letters[i] : '-';
	}
	if ((mode & S_ISUID) != 0) {
		out[3] = (mode & S_IXUSR) != 0 ? 's' : 'S';
	}
	if ((mode & S_ISGID) != 0) {
		out[6] = (mode & S_IXGRP) != 0 ? 's' : 'S';
	}
	if ((mode & S_ISVTX) != 0) {
		out[9] = (mode & S_IXOTH) != 0 ? 't' : 'T';
	}
	out[10] = '\0';
	return out;
}

static void properties_done(int button, const char *text, void *data) {
	(void)button;
	(void)text;
	(void)data;
}

static void properties(void) {
	long selected_count = view_selected_count(view);
	char *text = NULL, *title = NULL;
	time_t now = time(NULL);
	if (selected_count > 1) {
		off_t total = 0;
		for (size_t i = 0; i < view->folder.count; i++) {
			if (view->folder.entries[i].selected && !entry_is_dir(&view->folder.entries[i])) {
				total += view->folder.entries[i].size;
			}
		}
		char size[32];
		size_format(size, sizeof(size), total);
		if (asprintf(&text, "%ld items selected\nTotal size of the files: %s\nLocation: %s", selected_count,
				size, view->folder.trash ? "Trash" : view->folder.path) < 0) {
			text = NULL;
		}
		title = strdup("Properties");
	} else {
		/* One entry, or the folder shown. */
		long index = selected_count == 1 ? view_selected_first(view) : -1;
		char *path = index >= 0 ? entry_path(&view->folder, &view->folder.entries[index]) :
			view->folder.trash ? NULL : strdup(view->folder.path);
		struct stat info;
		if (path == NULL || lstat(path, &info) != 0) {
			free(path);
			message_set("Properties are not there to be read");
			return;
		}
		const char *name = index >= 0 ? view->folder.entries[index].name : path_base(path);
		const char *kind = mime_comment(mime_of_file(path, name, info.st_mode));
		char size[32] = "", modified[64], accessed[64], mode[16], link[1024] = "";
		if (S_ISDIR(info.st_mode)) {
			int children = folder_count(path, true);
			snprintf(size, sizeof(size), "%d item%s", children, children == 1 ? "" : "s");
		} else {
			size_format(size, sizeof(size), info.st_size);
		}
		time_format(modified, sizeof(modified), info.st_mtime, now);
		time_format(accessed, sizeof(accessed), info.st_atime, now);
		if (S_ISLNK(info.st_mode)) {
			ssize_t length = readlink(path, link, sizeof(link) - 1);
			link[length > 0 ? length : 0] = '\0';
		}
		const struct passwd *user = getpwuid(info.st_uid);
		const struct group *group = getgrgid(info.st_gid);
		char *folder = path_parent(path);
		char free_text[64] = "";
		struct statvfs fs;
		if (S_ISDIR(info.st_mode) && statvfs(path, &fs) == 0) {
			char amount[32];
			size_format(amount, sizeof(amount), (off_t)((unsigned long long)fs.f_bavail * fs.f_frsize));
			snprintf(free_text, sizeof(free_text), "\nFree space: %s", amount);
		}
		if (asprintf(&text, "Kind: %s%s%s\nLocation: %s\nSize: %s\nModified: %s\nAccessed: %s\nPermissions: %s (%04o)\n"
				"Owner: %s    Group: %s%s", kind, link[0] != '\0' ? "\nLink target: " : "", link, folder, size,
				modified, accessed, permissions_text(info.st_mode, mode), (unsigned)(info.st_mode & 07777),
				user != NULL ? user->pw_name : "?", group != NULL ? group->gr_name : "?", free_text) < 0) {
			text = NULL;
		}
		title = strdup(name);
		free(folder);
		free(path);
	}
	struct dialog dialog = {
		.title = title != NULL ? title : strdup("Properties"),
		.text = text != NULL ? text : strdup(""),
		.buttons = {strdup("Close")},
		.focus = 0,
		.cancel = 0,
		.done = properties_done,
	};
	say("properties");
	dialog_open(&dialog);
	win_redraw();
}

/* --- Menus --------------------------------------------------------------------------------------- */


static void menu_picked(int id);

/* --- Open With ---------------------------------------------------------------------------- */

enum {
	with_max = 8,        /* programs listed in the menu; the rest are under "Other Application" */
};
static char *with_ids[with_max];
static struct apps other_apps; /* the programs of the panel, while it is open */

/* Runs a program, by its desktop id, on the files selected (the folder shown
 * if none is): once for them all if it takes many, else once for each. */
static void with_launch(const struct apps *apps, const char *id) {
	const struct app *app = NULL;
	for (size_t i = 0; i < apps->count; i++) {
		if (strcmp(apps->list[i].id, id) == 0) {
			app = &apps->list[i];
		}
	}
	long *indexes;
	size_t count = selected_indexes(&indexes);
	char **paths = calloc(count + 2, sizeof(*paths));
	size_t used = 0;
	for (size_t i = 0; app != NULL && paths != NULL && i < count; i++) {
		paths[used] = entry_path(&view->folder, &view->folder.entries[indexes[i]]);
		used += paths[used] != NULL;
	}
	free(indexes);
	for (size_t at = 0; app != NULL && at < used; at += app_takes_many(app) ? used : 1) {
		size_t n = app_takes_many(app) ? used : 1;
		char **argv = app_argv(app, &paths[at], n);
		size_t words = 0;
		while (argv != NULL && argv[words] != NULL) {
			words++;
		}
		size_t prefix = app->terminal ? sizeof(terminal_command) / sizeof(terminal_command[0]) - 1 : 0;
		char **run = argv != NULL ? calloc(prefix + words + 1, sizeof(*run)) : NULL;
		for (size_t i = 0; run != NULL && i < prefix; i++) {
			run[i] = (char *)terminal_command[i];
		}
		for (size_t i = 0; run != NULL && i < words; i++) {
			run[prefix + i] = argv[i];
		}
		if (run != NULL) {
			say("open-with %s %s", app->id, paths[at]);
			spawn(run);
		}
		free(run);
		argv_free(argv);
	}
	for (size_t i = 0; paths != NULL && i < used; i++) {
		free(paths[i]);
	}
	free(paths);
}

static void with_forget(void) {
	for (int i = 0; i < with_max; i++) {
		free(with_ids[i]);
		with_ids[i] = NULL;
	}
}

static char *other_type;      /* the type of the file, for "make default" */

static void other_done(long index, bool checked, void *data) {
	(void)data;
	if (index >= 0 && (size_t)index < other_apps.count) {
		const struct app *app = &other_apps.list[index];
		with_launch(&other_apps, app->id);
		if (checked && other_type != NULL) {
			if (apps_set_default(NULL, other_type, app->id)) {
				say("default %s %s", other_type, app->id);
				message_set("%s now opens %s", app->name, mime_comment(other_type));
			} else {
				message_set("Cannot write mimeapps.list");
			}
		}
	}
	apps_free(&other_apps);
	free(other_type);
	other_type = NULL;
	win_redraw();
}

static void other_open(void) {
	apps_free(&other_apps);
	apps_load(&other_apps, NULL);
	char **labels = calloc(other_apps.count + 1, sizeof(*labels));
	for (size_t i = 0; labels != NULL && i < other_apps.count; i++) {
		labels[i] = other_apps.list[i].name;
	}
	if (labels == NULL || other_apps.count == 0) {
		message_set("No programs found");
		apps_free(&other_apps);
	} else {
		/* The box: the program picked becomes the one for this kind of file. */
		long first = view_selected_first(view);
		char *path = first >= 0 ? entry_path(&view->folder, &view->folder.entries[first]) : NULL;
		free(other_type);
		other_type = path != NULL ? strdup(mime_of_file(path, view->folder.entries[first].name,
			view->folder.entries[first].mode)) : NULL;
		free(path);
		picker_open("Open With", labels, other_apps.count, other_done, NULL);
		if (other_type != NULL) {
			char box[160];
			snprintf(box, sizeof(box), "Make it the default for %s", mime_comment(other_type));
			picker_checkbox(box);
		}
	}
	free(labels);
}

void actions_open_file(long index) {
	const struct entry *entry = &view->folder.entries[index];
	char *path = entry_path(&view->folder, entry);
	if (path == NULL) {
		return;
	}
	const char *type = mime_of_file(path, entry->name, entry->mode);
	struct apps apps;
	apps_load(&apps, NULL);
	size_t found[1];
	size_t programs = apps_for(&apps, type, found, 1);
	apps_free(&apps);
	if (programs > 0) {
		spawn((char *[]){"xdg-open", path, NULL});
	} else {
		/* Nothing would happen: say so, and offer what there is. */
		say("no program for %s", type);
		message_set("No program is set to open %s", mime_comment(type));
		if (view_selected_count(view) <= 1) {
			view_select_only(view, index);
			other_open();
		}
		win_redraw();
	}
	free(path);
}

/* The submenu: the programs for the type of the first file selected, then
 * "Other Application". */
static struct menu *with_menu(void) {
	with_forget();
	struct menu *sub = menu_new();
	long first = view_selected_first(view);
	if (first >= 0) {
		const struct entry *entry = &view->folder.entries[first];
		char *path = entry_path(&view->folder, entry);
		const char *type = path != NULL ? mime_of_file(path, entry->name, entry->mode) : "application/octet-stream";
		struct apps apps;
		apps_load(&apps, NULL);
		size_t found[with_max];
		size_t n = apps_for(&apps, type, found, with_max);
		for (size_t i = 0; i < n; i++) {
			with_ids[i] = strdup(apps.list[found[i]].id);
			menu_add(sub, apps.list[found[i]].name, NULL, MENU_WITH + (int)i, true);
		}
		apps_free(&apps);
		free(path);
		if (n > 0) {
			menu_separator(sub);
		}
	}
	menu_add(sub, "Other Application\xe2\x80\xa6", NULL, MENU_OTHER_APP, true);
	return sub;
}

/* --- Pinning to the side pane ------------------------------------------------------------- */

static char *place_target;    /* the folder a menu of the side pane was opened on */
static bool place_is_pin;

static void place_rename_done(int button, const char *text, void *data) {
	(void)data;
	if (button == 1 && place_target != NULL) {
		place_label_set(place_target, text);
	}
}

void actions_place_menu(int x, int y, const char *path, bool pinned) {
	free(place_target);
	place_target = strdup(path);
	place_is_pin = pinned;
	struct menu *menu = menu_new();
	bool trash = strcmp(path, TRASH_PATH) == 0;
	menu_add(menu, "Open", NULL, MENU_PLACE_OPEN, true);
	menu_add(menu, "Open in New Tab", NULL, MENU_PLACE_TAB, true);
	menu_add(menu, "Open in New Window", NULL, MENU_PLACE_WINDOW, !trash);
	if (pinned) {
		menu_separator(menu);
		menu_add(menu, "Rename\xe2\x80\xa6", NULL, MENU_PLACE_RENAME, true);
		menu_add(menu, "Remove from Sidebar", NULL, MENU_PLACE_UNPIN, true);
	} else if (!trash && !place_pinned(path)) {
		menu_separator(menu);
		menu_add(menu, "Add to Sidebar", NULL, MENU_PLACE_PIN, true);
	}
	menu_open(menu, x, y, width, height);
	win_redraw();
}

static void menus_exit(void) {
	apps_free(&other_apps);
	free(other_type);
	other_type = NULL;
	with_forget();
	free(place_target);
	place_target = NULL;
}

/* What a menu entry for the folder selected (or shown) pins or lets go. */
static char *pin_target(void) {
	long first = view_selected_count(view) == 1 ? view_selected_first(view) : -1;
	if (first >= 0 && entry_is_dir(&view->folder.entries[first])) {
		return entry_path(&view->folder, &view->folder.entries[first]);
	}
	return view->folder.path != NULL && !view->folder.trash ? strdup(view->folder.path) : NULL;
}

static struct menu *arrange_menu(void) {
	struct menu *sub = menu_new();
	static const char *const names[] = {"Sort By Name", "Sort By Size", "Sort By Type", "Sort By Modification Date"};
	for (int i = 0; i < 4; i++) {
		char *label = NULL;
		if (asprintf(&label, "%s%s", (int)view->sort == i ? "\xe2\x80\xa2 " : "   ", names[i]) >= 0) {
			menu_add(sub, label, NULL, MENU_SORT_NAME + i, true);
			free(label);
		}
	}
	menu_separator(sub);
	menu_add(sub, view->descending ? "   Ascending" : "\xe2\x80\xa2 Ascending", NULL, MENU_ASCENDING, true);
	menu_add(sub, view->descending ? "\xe2\x80\xa2 Descending" : "   Descending", NULL, MENU_DESCENDING, true);
	return sub;
}

void actions_menu(int x, int y) {
	struct menu *menu = menu_new();
	long selected = view_selected_count(view);
	bool folder_one = selected == 1 && entry_is_dir(&view->folder.entries[view_selected_first(view)]);
	if (view->folder.trash) {
		if (selected > 0) {
			menu_add(menu, "Restore", NULL, MENU_RESTORE, true);
			menu_add(menu, "Delete", "Delete", MENU_DELETE, true);
			menu_separator(menu);
		}
		menu_add(menu, "Empty Trash", NULL, MENU_EMPTY_TRASH, view->folder.count > 0);
		menu_separator(menu);
		menu_add(menu, "Select All", "Ctrl+A", MENU_SELECT_ALL, view->folder.count > 0);
	} else if (selected > 0) {
		menu_add(menu, "Open", "Enter", MENU_OPEN, true);
		if (folder_one) {
			menu_add(menu, "Open in New Tab", "Ctrl+Shift+P", MENU_OPEN_IN_TAB, true);
			menu_add(menu, "Open in New Window", "Ctrl+Shift+O", MENU_OPEN_IN_WINDOW, true);
		}
		menu_submenu(menu, "Open With", with_menu());
		if (folder_one) {
			char *target = pin_target();
			bool pinned = target != NULL && place_pinned(target);
			menu_add(menu, pinned ? "Remove from Sidebar" : "Add to Sidebar", "Ctrl+D", pinned ? MENU_UNPIN : MENU_PIN, target != NULL);
			free(target);
		}
		menu_separator(menu);
		menu_add(menu, "Cut", "Ctrl+X", MENU_CUT, true);
		menu_add(menu, "Copy", "Ctrl+C", MENU_COPY, true);
		if (folder_one) {
			menu_add(menu, "Paste Into Folder", "Ctrl+V", MENU_PASTE_INTO, clipboard_has_files());
		}
		menu_separator(menu);
		menu_add(menu, "Make Link", NULL, MENU_LINK, true);
		menu_add(menu, "Duplicate", NULL, MENU_DUPLICATE, true);
		menu_add(menu, "Rename\xe2\x80\xa6", "F2", MENU_RENAME, selected == 1);
		menu_separator(menu);
		menu_add(menu, "Move to Trash", "Delete", MENU_TRASH, true);
		menu_add(menu, "Delete", "Shift+Delete", MENU_DELETE, true);
		custom_menu(menu);
		menu_separator(menu);
		menu_add(menu, "Properties\xe2\x80\xa6", "Alt+Enter", MENU_PROPERTIES, true);
	} else {
		menu_add(menu, "Create Folder\xe2\x80\xa6", "Ctrl+Shift+N", MENU_NEW_FOLDER, true);
		{
			bool pinned = view->folder.path != NULL && place_pinned(view->folder.path);
			menu_add(menu, pinned ? "Remove Folder from Sidebar" : "Add Folder to Sidebar", "Ctrl+D", pinned ? MENU_UNPIN : MENU_PIN, true);
		}
		menu_separator(menu);
		menu_add(menu, "Paste", "Ctrl+V", MENU_PASTE, clipboard_has_files());
		menu_add(menu, "Select All", "Ctrl+A", MENU_SELECT_ALL, view->folder.count > 0);
		menu_separator(menu);
		menu_submenu(menu, "Arrange Items", arrange_menu());
		custom_menu(menu);
		menu_separator(menu);
		menu_add(menu, "Properties\xe2\x80\xa6", "Alt+Enter", MENU_PROPERTIES, true);
	}
	menu_open(menu, x, y, width, height);
	win_redraw();
}

static void sort_by(enum sort_column column, bool descending) {
	view_resort(view, column, descending);
	say("sort %d %d", (int)view->sort, view->descending ? 1 : 0);
}

static void menu_picked(int id) {
	switch (id) {
	case MENU_OPEN:
		/* Not the cursor's entry if what was selected has gone meanwhile. */
		if (view_selected_count(view) > 0) {
			act(ACTION_OPEN);
		}
		break;
	case MENU_CUT:
		clipboard_put(true);
		break;
	case MENU_COPY:
		clipboard_put(false);
		break;
	case MENU_PASTE:
		if (!view->folder.trash && view->folder.path != NULL) {
			paste_into(view->folder.path);
		}
		break;
	case MENU_PASTE_INTO: {
		/* The folder the menu was for, or nothing: with it gone the cursor is on
		 * its neighbour, which was not asked for. */
		long entry = view_selected_count(view) == 1 ? view_selected_first(view) : -1;
		char *path = entry >= 0 && entry_is_dir(&view->folder.entries[entry]) ?
			entry_path(&view->folder, &view->folder.entries[entry]) : NULL;
		if (path != NULL) {
			paste_into(path);
		}
		free(path);
		break;
	}
	case MENU_TRASH:
		remove_selected(false);
		break;
	case MENU_DELETE:
		remove_selected(true);
		break;
	case MENU_RENAME:
		rename_start();
		break;
	case MENU_LINK:
		duplicate_or_link(true);
		break;
	case MENU_DUPLICATE:
		duplicate_or_link(false);
		break;
	case MENU_NEW_FOLDER:
		new_folder();
		break;
	case MENU_SELECT_ALL:
		view_select_all(view);
		say("selected %ld", view_selected_count(view));
		break;
	case MENU_SORT_NAME:
	case MENU_SORT_SIZE:
	case MENU_SORT_TYPE:
	case MENU_SORT_DATE:
		sort_by((enum sort_column)(id - MENU_SORT_NAME), view->descending);
		break;
	case MENU_ASCENDING:
		sort_by(view->sort, false);
		break;
	case MENU_DESCENDING:
		sort_by(view->sort, true);
		break;
	case MENU_RESTORE:
		restore_selected();
		break;
	case MENU_EMPTY_TRASH:
		empty_trash();
		break;
	case MENU_OPEN_IN_TAB:
		act(ACTION_OPEN_IN_TAB);
		break;
	case MENU_OPEN_IN_WINDOW:
		act(ACTION_OPEN_IN_WINDOW);
		break;
	case MENU_PROPERTIES:
		properties();
		break;
	case MENU_PIN:
	case MENU_UNPIN: {
		/* The folder selected if there is one, else the folder shown. */
		char *target = pin_target();
		if (target != NULL) {
			if (id == MENU_PIN) {
				place_pin(target);
			} else {
				place_unpin(target);
			}
		}
		free(target);
		break;
	}
	case MENU_OTHER_APP:
		other_open();
		break;
	case MENU_PLACE_OPEN:
		if (place_target != NULL) {
			go(place_target, NULL);
		}
		break;
	case MENU_PLACE_TAB:
	case MENU_PLACE_WINDOW:
		if (place_target != NULL) {
			if (id == MENU_PLACE_WINDOW) {
				spawn((char *[]){"tw-files", place_target, NULL});
			} else {
				open_in_new_tab(place_target);
			}
		}
		break;
	case MENU_PLACE_PIN:
		if (place_target != NULL) {
			place_pin(place_target);
		}
		break;
	case MENU_PLACE_UNPIN:
		if (place_target != NULL) {
			place_unpin(place_target);
		}
		break;
	case MENU_PLACE_RENAME:
		if (place_target != NULL) {
			char *label = place_label_get(place_target);
			struct dialog dialog = {
				.title = strdup("Rename Bookmark"),
				.text = strdup("Enter the name it has in the side pane (empty for the folder's own):"),
				.field = true,
				.buttons = {strdup("Cancel"), strdup("Rename")},
				.focus = 1,
				.cancel = 0,
				.done = place_rename_done,
			};
			field_set(&dialog.edit, label != NULL ? label : "");
			dialog.edit.selected = 0;
			free(label);
			dialog_open(&dialog);
		}
		break;
	default:
		if (id >= MENU_WITH && id < MENU_WITH + with_max) {
			if (with_ids[id - MENU_WITH] != NULL) {
				struct apps apps;
				apps_load(&apps, NULL);
				with_launch(&apps, with_ids[id - MENU_WITH]);
				apps_free(&apps);
			}
		} else if (id >= MENU_CUSTOM) {
			custom_run((size_t)(id - MENU_CUSTOM), false);
		}
		break;
	}
	win_redraw();
}

/* --- Taking part in the window ------------------------------------------------------------------ */

bool actions_modal(void) {
	return dialog_is_open() || menu_is_open() || picker_is_open() || renaming;
}

bool actions_run(enum action action) {
	switch (action) {
	case ACTION_COPY:
		clipboard_put(false);
		return true;
	case ACTION_CUT:
		clipboard_put(true);
		return true;
	case ACTION_PASTE:
		menu_picked(MENU_PASTE);
		return true;
	case ACTION_TRASH:
		remove_selected(false);
		return true;
	case ACTION_DELETE:
		remove_selected(true);
		return true;
	case ACTION_RENAME:
		rename_start();
		return true;
	case ACTION_NEW_FOLDER:
		new_folder();
		return true;
	case ACTION_UNDO:
		undo_redo(false);
		return true;
	case ACTION_REDO:
		undo_redo(true);
		return true;
	case ACTION_PROPERTIES:
		properties();
		return true;
	case ACTION_MENU: {
		int x = pointer_x >= view_area.x ? pointer_x : view_area.x + 20;
		int y = pointer_y >= view_area.y ? pointer_y : view_area.y + 20;
		actions_menu(x, y);
		return true;
	}
	default:
		return false;
	}
}

bool actions_key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (picker_is_open()) {
		picker_key(sym, text, mods);
		win_redraw();
		return true;
	}
	if (dialog_is_open()) {
		dialog_key(sym, text, mods);
		win_redraw();
		return true;
	}
	if (menu_is_open()) {
		bool used;
		int id = menu_key(sym, &used);
		if (id > 0) {
			menu_picked(id);
		}
		win_redraw();
		return true;
	}
	if (renaming) {
		if (sym == XKB_KEY_Escape) {
			rename_end();
		} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
			rename_commit();
		} else if (!field_edit_key(&rename_field, sym, mods) && text[0] != '\0' &&
				(mods & (WIN_CTRL | WIN_ALT)) == 0) {
			field_insert(&rename_field, text);
		}
		win_redraw();
		return true;
	}
	if (sym == XKB_KEY_Escape && mods == 0 && card_shown) {
		job_cancel();
		return true;
	}
	for (size_t i = 0; i < sizeof(custom_actions) / sizeof(custom_actions[0]); i++) {
		if (custom_actions[i].sym == sym && custom_actions[i].mods == mods && sym != 0) {
			if (!view->folder.trash) {
				custom_run(i, true);
			}
			return true;
		}
	}
	return false;
}

bool actions_button(int x, int y, unsigned button, unsigned mods) {
	if (button == BTN_LEFT && renaming && !dialog_is_open() && !menu_is_open() &&
			!picker_is_open() && field_click(&rename_field, x, y, (mods & WIN_SHIFT) != 0)) {
		win_redraw();
		return true;
	}
	if (picker_is_open()) {
		picker_click(x, y);
		win_redraw();
		return true;
	}
	if (dialog_is_open()) {
		dialog_click(x, y);
		win_redraw();
		return true;
	}
	if (menu_is_open()) {
		bool outside;
		int id = menu_click(x, y, &outside);
		if (id > 0) {
			menu_picked(id);
		}
		win_redraw();
		return true;
	}
	if (card_shown && x >= card.cancel_x && x < card.cancel_x + card.cancel_w && y >= card.y + card.h - 34 &&
			y < card.y + card.h - 6) {
		job_cancel();
		return true;
	}
	if (renaming) {
		rename_commit();
		return button == BTN_LEFT ? false : true;
	}
	if (button == BTN_RIGHT && y >= view_area.y && y < view_area.y + view_area.height &&
			x >= view_area.x) {
		long hit = view_hit(view, x - view_area.x, y - view_area.y);
		if (hit >= 0 && !view->folder.entries[hit].selected) {
			view_select_only(view, hit);
		} else if (hit < 0) {
			view_select_none(view);
		}
		actions_menu(x, y);
		return true;
	}
	return false;
}

bool actions_scroll(int delta, bool wheel) {
	if (!picker_is_open()) {
		return false;
	}
	picker_scroll(delta, wheel);
	win_redraw();
	return true;
}

bool actions_motion(int x, int y) {
	if (menu_is_open()) {
		if (menu_motion(x, y)) {
			win_redraw();
		}
		return true;
	}
	return dialog_is_open() || picker_is_open();
}

void actions_timer(enum timer which) {
	if (which == TIMER_PROGRESS && job_busy()) {
		card_shown = true;
		char heading[128];
		job_heading(heading, sizeof(heading));
		say("card %s", heading);
		win_redraw();
	}
}

void actions_draw(void) {
	if (card_shown && job_busy()) {
		ui_font(font_size);
		int line = ui_line_height();
		card.w = 340;
		card.h = line * 2 + 56;
		card.x = 14;
		card.y = height - status_height - card.h - 14;
		ui_round(card.x - 1, card.y - 1, card.w + 2, card.h + 2, 9, colour_line, 255);
		ui_round(card.x, card.y, card.w, card.h, 8, colour_toolbar, 255);
		char heading[128];
		job_heading(heading, sizeof(heading));
		ui_text(card.x + 14, card.y + 10, heading, card.w - 28, colour_text);
		ui_text(card.x + 14, card.y + 10 + line, job_what, card.w - 28, colour_dim);
		int bar_y = card.y + 10 + 2 * line + 8;
		ui_round(card.x + 14, bar_y, card.w - 28 - 70, 6, 3, colour_field, 255);
		if (job_total > 0) {
			int filled = (int)((long long)(card.w - 28 - 70) * MIN(job_bytes, job_total) / job_total);
			ui_round(card.x + 14, bar_y, MAX(filled, 6), 6, 3, colour_accent, 255);
		}
		card.cancel_w = 56;
		card.cancel_x = card.x + card.w - 14 - 56;
		ui_round(card.cancel_x, card.y + card.h - 34, card.cancel_w, 28, 5, colour_field, 255);
		ui_text(card.cancel_x + 8, card.y + card.h - 34 + (28 - line) / 2, "Cancel", 48, colour_text);
	}
	menu_draw();
	dialog_draw(width, height);
	picker_draw(width, height);
}

/*
 * The programs that can open a file: the desktop entries of the system
 * (the .desktop files of applications/ under XDG_DATA_HOME and XDG_DATA_DIRS), read when a
 * menu is opened and let go of when it is shut, so nothing is kept in between.
 * Which program opens what comes from mimeapps.list and the entries' own
 * MimeType lists. No Wayland and no drawing: tests/files_test.c runs it.
 */
#ifndef TW_FILES_APPS_H
#define TW_FILES_APPS_H

#include <stdbool.h>
#include <stddef.h>
#include "../common/desktop.h"

struct app {
	char *id;        /* "org.kde.kate.desktop" */
	char *name;
	char *exec;      /* the Exec line, field codes and all */
	char *file;      /* where the entry is */
	char *mimes;     /* the MimeType line */
	bool terminal;   /* wants a terminal to run in */
};

struct apps {
	struct app *list;
	size_t count;
};

/* Every entry that is to be shown (not hidden, not for another desktop, its
 * program there), sorted by name. `dirs` is the colon-separated list that
 * replaces the usual places, for tests; NULL for the real ones. */
void apps_load(struct apps *apps, const char *dirs);
void apps_free(struct apps *apps);
/* The programs for a type, the default first, then those that name it and then
 * those that name a type it is a kind of (a text file for a program of
 * "text/plain"). Indices into apps->list; returns how many. */
size_t apps_for(const struct apps *apps, const char *type, size_t *found, size_t max);
/* Makes a program the one that opens a type: the line `type=id;` of the
 * [Default Applications] group of mimeapps.list in the user's config folder
 * (`file` if given, for tests), put in place of the one there and the rest of the
 * file as it was; written whole to a new file and renamed over. This is what
 * xdg-open, a browser and every file manager read. False if it cannot be written. */
bool apps_set_default(const char *file, const char *type, const char *id);
/* The Exec line as the program and its arguments, for these files: %f %u take
 * the first, %F %U all of them, %c the name, %i %k and the deprecated codes
 * are dropped or filled. NULL-ended, in new strings; NULL for a line that
 * cannot be read. */
char **app_argv(const struct app *app, char *const *paths, size_t count);
/* Does the line take many files at once (%F or %U), or must it run once for each? */
bool app_takes_many(const struct app *app);

#endif

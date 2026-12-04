/*
 * The folders pinned to the side pane: ~/.config/gtk-3.0/bookmarks, one
 * "file:///path label" line each, the file Thunar, Nautilus and every GTK file
 * chooser share, so a folder pinned here is pinned there too. Lines that are
 * not local folders (a network address, say) are kept as they are when the
 * file is written. No Wayland and no drawing: tests/files_test.c runs it.
 */
#ifndef TW_FILES_BOOKMARKS_H
#define TW_FILES_BOOKMARKS_H

#include <stdbool.h>
#include <stddef.h>

struct bookmark {
	char *path;
	char *label;   /* what it is called in the side pane, or NULL for the folder's name */
};

/* $XDG_CONFIG_HOME/gtk-3.0/bookmarks, in a new string. */
char *bookmarks_file(void);
/* The local folders of the file, in order. */
size_t bookmarks_read(const char *file, struct bookmark **list);
void bookmarks_free(struct bookmark *list, size_t count);
/* Each makes the change and writes the file whole (a new file renamed over
 * the old); false if it cannot. Adding what is there already changes nothing. */
bool bookmarks_add(const char *file, const char *path);
bool bookmarks_remove(const char *file, const char *path);
/* A label of "" goes back to the folder's name. */
bool bookmarks_rename(const char *file, const char *path, const char *label);

#endif

/*
 * The trash, as the freedesktop.org Trash specification (1.0) has it, so that
 * what is trashed here is found by Thunar, `gio trash` and everything else
 * that follows it, and the other way round.
 *
 *   $XDG_DATA_HOME/Trash/files/<name>       what was trashed
 *   $XDG_DATA_HOME/Trash/info/<name>.trashinfo   where it came from and when
 *   $XDG_DATA_HOME/Trash/directorysizes     folders' sizes, for the quota
 *
 * Another mounted filesystem has its own: $topdir/.Trash/$uid if that exists,
 * is not a link and has the sticky bit, else $topdir/.Trash-$uid. A file is
 * only ever moved by rename, which cannot cross filesystems, so each goes to
 * the trash of its own.
 *
 * No Wayland and no drawing: tests/files_test.c runs it alone.
 */
#ifndef TW_FILES_TRASH_H
#define TW_FILES_TRASH_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

/* Where the home trash is, for tests: <data_home>/Trash instead of
 * $XDG_DATA_HOME's, and the mounted filesystems are not looked through. NULL
 * for the real ones. */
void trash_test_home(const char *data_home);

/* Where the home trash is, in a new string. */
char *trash_home(void);

/* Moves `path` into the trash of its filesystem. On success `*stored` is the
 * name it has there and `*trash` (if not NULL) the trash it is in, in new
 * strings. False with errno if it cannot (and it is then left where it is). */
bool trash_put(const char *path, char **stored, char **trash, time_t now);

/* What a trashed entry is: the name in the trash, where it came from, when
 * it was trashed (as the spec writes it) and the trash it is in. */
struct trashed {
	char *name;
	char *original;
	char *deleted;
	char *trash;     /* the directory holding files/, info/ */
};

/* Every entry of every trash: the home one and those of the mounted
 * filesystems. */
size_t trash_list(struct trashed **list);
void trash_list_free(struct trashed *list, size_t count);

/* Puts an entry back where it came from, making the folders above it if they
 * are gone. Never replaces: false with errno EEXIST if something is there. */
bool trash_restore(const struct trashed *entry);
/* Deletes an entry for good. */
bool trash_delete(const struct trashed *entry);
/* Deletes everything in every trash. Returns how many entries went. */
size_t trash_empty(void);
/* True if there is anything in any trash. */
bool trash_has_entries(void);

/* A local file URI in a new string. */
char *file_uri(const char *path);

/* "/a%20b" and back, for what the info files hold: the path with
 * everything but the unreserved characters and "/" in percent form. */
char *trash_escape(const char *path);
char *trash_unescape(const char *text);

#endif

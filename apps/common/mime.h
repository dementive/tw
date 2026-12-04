/*
 * What kind of file a name is, as shared-mime-info (/usr/share/mime) says: the
 * type from the name by its glob patterns and, for what no name gives, from
 * the first bytes; what the type is called ("PNG image"); and the names of
 * the icons that stand for it. No Wayland and no drawing: tests/files_test.c
 * runs it alone.
 */
#ifndef TW_FILES_MIME_H
#define TW_FILES_MIME_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/stat.h>

/* Where the MIME databases are, for tests, as directories separated by colons;
 * NULL for the user's and $XDG_DATA_DIRS' mime directories. */
void mime_test_root(const char *root);

/* The type of a name by its extension or whole name: "image/png", or
 * "application/octet-stream" if no pattern matches. The string stays good
 * until mime_close(). */
const char *mime_of_name(const char *name);
/* The type of a file: the folders, devices and the like by their mode,
 * regular files by their name and, if that says nothing, by their first
 * bytes (`path` is read for that). */
const char *mime_of_file(const char *path, const char *name, mode_t mode);
/* What a type is called, in English: "PNG image"; the type itself if it is
 * not known. */
const char *mime_comment(const char *type);
/* The names of icons for a type, most particular first, ending with the
 * generic one: "image-png", "image-x-generic", ... Fills `names` (room for
 * `max`) with strings good until mime_close(); returns how many. */
size_t mime_icon_names(const char *type, const char **names, size_t max);
/* The type is one that is, or is a kind of, `other` (an "application/x-sh" is
 * "text/plain"). */
bool mime_is_a(const char *type, const char *other);
void mime_close(void);

#endif

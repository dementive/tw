/* Folders and files, as tw's apps make, write and remove them. */
#ifndef TW_FILE_H
#define TW_FILE_H

#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>

/* Launcher and monitor settings accept a relative XDG directory too. */
bool file_home_path(char *path, size_t size, const char *variable, const char *fallback, const char *name);

/* The whole file in a new, NUL-terminated string, or NULL on error. */
char *file_read(const char *path);

/* Makes a folder and those above it that are missing, with `mode`. True if it
 * is there as a folder. */
bool file_make_path(const char *path, mode_t mode);
/* A new file in `folder`, made here and empty so that no other takes the name:
 * the time as strftime() writes it by `pattern`, and "-2" and so on where that
 * is taken, before `extension` (".mp4"). Its path in a new string, or NULL. */
char *file_new_dated(const char *folder, const char *pattern, const char *extension);
/* Removes a file, or a folder and all in it: links are not followed and other
 * drives not entered. True if nothing is left; errno says why not. */
bool file_remove_tree(const char *path);
/* A flag that ends a removal under way once it is set (ECANCELED), for a
 * process that a signal tells to stop. NULL: none. */
void file_remove_stop(const volatile sig_atomic_t *stop);
/* rename(), taking over a name that is there only if it is to be replaced: one
 * that appeared since it was looked for is not (EEXIST). */
int file_rename(const char *from, const char *to, bool replacing);

/* Whether two paths are names of one entry of a folder, as "a" and "A" are on
 * a drive that does not tell capitals apart. */
bool file_same_entry(const char *a, const char *b);

/*
 * A file written anew, whole or not at all: into a new file beside it, which
 * takes its place once it is on the disk. A link is followed, and the file it
 * names is the one replaced. A file that was there keeps its mode, and its
 * owner where that may be given; a new one gets `mode`, as the umask allows,
 * in folders made for it if they are missing, the owner's alone.
 */
struct file_write {
	FILE *stream; /* to be written to */
	char *target, *temporary;
};
bool file_write_open(struct file_write *file, const char *path, mode_t mode);
/* Puts what was written in the file's place. False, with errno saying why and
 * the file as it was, if not all of it could be written. */
bool file_write_close(struct file_write *file);
/* Leaves the file as it was; errno is kept. */
void file_write_drop(struct file_write *file);

#endif

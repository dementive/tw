/*
 * What tw-files knows of a folder: its entries, sorted the way Thunar sorts
 * them. No Wayland and no drawing, so tests/files_test.c runs it alone.
 */
#ifndef TW_FILES_FS_H
#define TW_FILES_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

struct image;

struct entry {
	char *name;
	mode_t mode;     /* of what a link points at; of the link if it is broken */
	off_t size;
	time_t mtime;
	bool link;       /* the name is a symbolic link */
	bool hidden;     /* begins with a dot */
	int children;    /* of a folder: how many entries it has; -1 until asked for */
	bool selected;
	/* In the trash only: where it was, the trash it is in, and its name there. */
	char *original, *trash, *stored;
	/* What it looks like, worked out when it is first drawn: its type, a
	 * particular icon for it (a folder that is the Documents folder), and its
	 * thumbnail (see thumbs.h) as made for a box of `thumb_px` pixels. */
	const char *mime, *icon_hint;
	struct image *thumb;
	unsigned char thumb_state;
	int thumb_px;
};

enum sort_column {
	SORT_NAME,
	SORT_SIZE,
	SORT_TYPE,
	SORT_MTIME,
};

/* What the trash is called as a place: its folders are not in any one folder. */
#define TRASH_PATH "trash://"

struct folder {
	char *path;
	bool trash;      /* the trash, which is every trash there is */
	struct entry *entries;
	size_t count;
	size_t hidden;   /* entries left out because they are hidden */
};

/* Reads a folder; false, with errno, if it cannot be opened. Hidden entries
 * are counted in `hidden` and left out unless `show_hidden`. */
bool folder_read(struct folder *folder, const char *path, bool show_hidden);
/* The trash as a folder: an entry for each thing trashed, named as it was and
 * dated as it was trashed. */
bool folder_read_trash(struct folder *folder);
void folder_free(struct folder *folder);
/* The path of an entry on disk (in the trash, where its file is). In a new
 * string. */
char *entry_path(const struct folder *folder, const struct entry *entry);
/* Folders first, then by `column`, as Thunar does: names compare without
 * regard to case and with numbers as numbers ("2" before "10"). */
void folder_sort(struct folder *folder, enum sort_column column, bool descending);
/* Where `name` is in the folder, or -1. */
long folder_find(const struct folder *folder, const char *name);

bool entry_is_dir(const struct entry *entry);
/* How many entries a folder has, counting hidden ones only if asked; -1 if
 * it cannot be read. */
int folder_count(const char *path, bool hidden);
/* Natural order of two names, case folded; <0, 0, >0. */
int name_compare(const char *a, const char *b);
/* "4.1 KiB", "12 bytes": into `out`. */
void size_format(char *out, size_t length, off_t size);
/* "Today at 14:02", "Yesterday at ...", "Mon 3 Aug ...", with a year when it
 * is not this year: into `out`, for the date `then` seen at `now`. */
void time_format(char *out, size_t length, time_t then, time_t now);
/* A path's last part, as a pointer into it ("/" for the root). */
const char *path_base(const char *path);
/* The folder a path is in, in a new string. */
char *path_parent(const char *path);
/* `name` inside `folder`, in a new string. */
char *path_join(const char *folder, const char *name);

#endif

/*
 * What tw-files knows of a folder: its entries, sorted the way Thunar sorts
 * them. No Wayland and no drawing, so tests/files_test.c runs it alone.
 */
#ifndef TW_FILES_FS_H
#define TW_FILES_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#include "format.h"
#include "path.h"

struct image;

struct entry {
	char *name;
	mode_t mode;     /* of what a link points at; of the link if it is broken */
	off_t size;
	time_t mtime;
	bool link;       /* the name is a symbolic link */
	bool hidden;     /* begins with a dot */
	int children;    /* of a folder: how many entries it has; -1 until asked for, -2 on failure */
	/* Its own: no entry of any reading has the same, and folder_merge() hands
	 * it on, so that what points at an entry finds it again. */
	uint32_t id;
	bool selected;
	bool banded;     /* was selected as the rubber band now drawn began */
	/* In the trash only: where it was, the trash it is in, and its name there. */
	char *original, *trash, *stored;
	/* What it looks like, worked out when it is first drawn: its type, a
	 * particular icon for it (a folder that is the Documents folder), and its
	 * thumbnail (see thumbs.h) as made for a box of `thumb_px` pixels. */
	const char *mime, *icon_hint;
	struct image *thumb;
	unsigned char thumb_state;
	int thumb_px;
	int prefetch_px;   /* the size a thumbnail was asked for ahead of being shown, or 0 */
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
	struct names *names; /* ordinary entries share blocks of names */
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
/* Cached until the next folder read, including a failure to count. */
int entry_children(const struct folder *folder, struct entry *entry, bool show_hidden);
/* The path of an entry on disk (in the trash, where its file is). In a new
 * string. */
char *entry_path(const struct folder *folder, const struct entry *entry);
/* Folders first, then by `column`, as Thunar does: names compare without
 * regard to case and with numbers as numbers ("2" before "10"). */
void folder_sort(struct folder *folder, enum sort_column column, bool descending);
/* Where `name` is in the folder, or -1. */
long folder_find(const struct folder *folder, const char *name);
/* Where the entry with this id is, or -1 (also for 0, which none has). */
long folder_find_id(const struct folder *folder, uint32_t id);
/*
 * `next` is a new reading of the folder `old` is: an entry that was there
 * before, known by its name, or in the trash by what it is stored as and where,
 * takes over its id and whether it was selected, and, if the file is as it was,
 * what had been worked out of its looks, thumbnail included.
 */
void folder_merge(struct folder *next, struct folder *old);

bool entry_is_dir(const struct entry *entry);
/* How many entries a folder has, counting hidden ones only if asked; -1 if
 * it cannot be read. */
int folder_count(const char *path, bool hidden);

#endif

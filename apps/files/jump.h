/*
 * Finding a folder as its name is typed, in the location bar: a path typed
 * out is completed fuzzily one part at a time ("~/dv/t" gives ~/dev/tw), and
 * a name with no slash is looked for among the folders below the home folder
 * and the one shown, the ones the person pinned or has been in first. The
 * index of folders is made when the bar is opened, by looking at the disk for
 * at most a few tens of milliseconds, and let go of when it is shut: nothing is
 * kept in between and nothing runs when the bar is not there. No Wayland and
 * no drawing: tests/files_test.c runs it.
 */
#ifndef TW_FILES_JUMP_H
#define TW_FILES_JUMP_H

#include <stdbool.h>
#include <stddef.h>

struct jump {
	char **paths;
	unsigned char *boost;   /* for each: how much it counts for beyond its name */
	size_t count, room;
};

enum {
	jump_depth = 4,         /* how far below the home folder the index looks */
	jump_limit = 20000,     /* folders in it, at most */
	jump_ms = 40,           /* how long it may take to make */
};

/* Looks at the disk below `root` (and below `here` if that is somewhere else). */
void jump_build(struct jump *jump, const char *root, const char *here);
/* A folder the person knows: pinned, visited. Counts for more than one only found. */
void jump_add(struct jump *jump, const char *path, int boost);
void jump_free(struct jump *jump);

/* What to offer for `typed` (a path with ~ or / in it, or a name): at most
 * `max` absolute paths, best first, in new strings; returns how many. `home`
 * is what ~ is and `here` what a relative path is relative to. */
size_t jump_suggest(const struct jump *jump, const char *typed, const char *home, const char *here,
	char **found, size_t max);
/* Which of the characters of `text` a pattern matched, for showing: marks[i]
 * is set for each one. The pattern's spaces mean nothing. */
void jump_marks(const char *pattern, const char *text, bool *marks);

#endif

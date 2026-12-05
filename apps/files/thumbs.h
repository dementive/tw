/*
 * Thumbnails as the freedesktop.org Thumbnail Managing Standard has them, so
 * that the cache is shared with Thunar, tumbler and everything else that
 * follows it: a thumbnail of a file is ~/.cache/thumbnails/<size>/<md5 of its
 * URI>.png, made by a program named in a .thumbnailer file, valid while its
 * Thumb::MTime and Thumb::Size say the file is as it was. A file that cannot
 * be made a thumbnail of gets a mark in fail/, so that it is not tried again.
 *
 * The programs run in the background, a few at a time, and only for what is
 * shown. No Wayland and no drawing: tests/files_test.c runs it with a
 * program of its own.
 */
#ifndef TW_FILES_THUMBS_H
#define TW_FILES_THUMBS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <time.h>

#include "image.h"

enum thumb_state {
	THUMB_UNKNOWN,   /* not asked about yet */
	THUMB_PENDING,   /* being made: ask again when told it is ready */
	THUMB_NONE,      /* there is none, and none can be made */
	THUMB_READY,     /* the caller has it (not told by thumb_get(): it returns it) */
};

/* Where the cache and the .thumbnailer files are, for tests: the first is the
 * folder holding thumbnails/, the second one holding thumbnailers/. NULL for
 * $XDG_CACHE_HOME and $XDG_DATA_DIRS. */
void thumbs_test_dirs(const char *cache, const char *data);
/* `changed` is called when a thumbnail has been made (or has failed), from
 * the window's loop. */
void thumbs_init(void (*changed)(void));
/* The thumbnail of a file, scaled to fill a box of `box` pixels, or NULL: for
 * now (`*state` says if it is being made) or for good. The picture is the
 * caller's. */
struct image *thumb_get(const char *path, const char *mime, time_t mtime, off_t size, int box,
	enum thumb_state *state);
/* Starts making the thumbnail of a file that is about to be shown, if there is
 * none and one can be made; does nothing if there is one. */
void thumb_prefetch(const char *path, const char *mime, time_t mtime, off_t size, int box);
/* Gives up on what has not been started, for a folder left behind; what is
 * being made is finished. */
void thumbs_leave(void);
/* Gives up on what is not made yet. */
void thumbs_cancel(void);
/* True while any is being made. */
bool thumbs_busy(void);
void thumbs_close(void);

/* The pieces, for the tests. */
void thumb_md5(const char *text, char hex[33]);
char *thumb_uri(const char *path);
/* Which of the cache's folders a thumbnail of this size is kept in:
 * "normal" (128), "large" (256), "x-large" (512), "xx-large" (1024). */
const char *thumb_class(int box, int *pixels);

#endif

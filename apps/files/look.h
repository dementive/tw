/*
 * What an entry looks like: its thumbnail if it has one, else the icon the
 * theme has for its type, else nothing (and the view draws a stand-in). Worked
 * out for the entries that are drawn, once each, and let go of again when they
 * are scrolled far from view.
 */
#ifndef TW_FILES_LOOK_H
#define TW_FILES_LOOK_H

#include <stdbool.h>

#include "fs.h"
#include "image.h"

/* Opens the icon theme and the thumbnail cache. */
void look_init(void);
void look_close(void);
/* The picture of an entry in a box of `px` pixels (those of the screen), or
 * NULL. The thumbnail is the entry's own; an icon belongs to the cache and is
 * good until the next call. */
const struct image *look_entry(const struct folder *folder, struct entry *entry, int px);
/* The picture of a named icon, or NULL. */
const struct image *look_named(const char *name, int px);
/* Starts the thumbnail of an entry just off the screen, so that it is there by
 * the time it is scrolled to. */
void look_prefetch(const struct folder *folder, struct entry *entry, int px);
/* Another folder, `folder`, is shown: thumbnails waited for elsewhere are let
 * go, and those of this one asked for anew. */
void look_leave(struct folder *folder);
/* What was being made is ready or failed: asks again for the entries that
 * waited. */
void look_retry(struct folder *folder);
/* Lets go of the thumbnails of entries outside `first` to `last` (and a page
 * each way) when there are many. */
void look_trim(struct folder *folder, long first, long last);
/* Lets go of every thumbnail of a folder (its tab is not shown). */
void look_release(struct folder *folder);

#endif

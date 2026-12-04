/*
 * Icons from the icon theme, as the freedesktop.org Icon Theme
 * Specification has them: the theme named in GTK's settings (or in config.h),
 * the themes it inherits from and hicolor, the directory whose size is
 * nearest. A PNG is read as it is. An SVG is drawn by `rsvg-convert` (a
 * program of librsvg, which is out of this program's memory) the first time,
 * into a cache of PNGs that a later start finds ready, so no SVG code is in
 * tw-files and nothing is drawn twice. Without rsvg-convert an SVG is not
 * shown. No Wayland and no drawing: tests/files_test.c runs it alone.
 */
#ifndef TW_FILES_ICONS_H
#define TW_FILES_ICONS_H

#include <stdbool.h>
#include <stddef.h>

#include "image.h"

/* Where themes and the cache are, for tests: `data` is a folder holding
 * icons/, `cache` one holding tw-files/. NULL for the usual ones. */
void icons_test_dirs(const char *data, const char *cache);
/* Opens the theme `name`, or the one GTK's settings name, or `fallback`.
 * `changed` is called when an icon that was being drawn is ready. */
void icons_init(const char *name, const char *fallback, void (*changed)(void));
const char *icon_theme_name(void);
/* The picture of the first of `names` the theme has, `px` pixels on its
 * side, or NULL: it is being drawn, or the theme has none. It stays good
 * until the next call. */
const struct image *icon_get(const char *const *names, size_t count, int px);
/* The file the theme has for a name at a size, for the tests; in a new string. */
char *icon_find(const char *name, int px);
bool icons_busy(void);
void icons_close(void);

#endif

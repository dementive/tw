/*
 * `tw-view --thumbnail -s SIZE file out.png`: a picture of what the file is,
 * for the thumbnail cache, with no window and no compositor. A model is drawn
 * from a corner, text is the first lines in their colours. It is a
 * thumbnailer in the sense of the freedesktop.org standard (data/tw-view.thumbnailer),
 * so tw-files and Thunar show these through the cache they share.
 */
#ifndef TW_VIEW_THUMB_H
#define TW_VIEW_THUMB_H

#include <stdbool.h>

/* Makes the thumbnail; false (with a word on stderr) if the file is not one it can make. */
bool thumbnail_make(const char *path, int size, const char *output);

#endif

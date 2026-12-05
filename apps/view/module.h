/*
 * The formats whose libraries change their names with a release (video, WebP,
 * GIF, HEIC, camera RAW) are in modules of their own, loaded when a file needs
 * one. An update that renames such a library then costs that format until tw
 * is rebuilt, and not the whole viewer; and a viewer showing anything else
 * does not carry them.
 */
#ifndef TW_VIEW_MODULE_H
#define TW_VIEW_MODULE_H

#include <stddef.h>

/* The symbol `symbol` of the module `name` ("view-webp"), loading it if it is
 * not yet. It is looked for beside the program (the build tree), then where it
 * is installed. NULL with the reason in `error` if it will not load. */
const void *module_symbol(const char *name, const char *symbol, char *error, size_t error_length);

#endif

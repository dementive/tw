/* Folders and files, as tw's apps make, write and remove them. */
#ifndef TW_FILE_H
#define TW_FILE_H

#include <stdbool.h>
#include <sys/types.h>

/* Makes a folder and those above it that are missing, with `mode`. True if it
 * is there as a folder. */
bool file_make_path(const char *path, mode_t mode);
/* Removes a file, or a folder and all in it: links are not followed and other
 * drives not entered. True if nothing is left; errno says why not. */
bool file_remove_tree(const char *path);

#endif

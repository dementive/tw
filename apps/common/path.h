/* Paths as strings: the part after the last slash, the folder, a name in a
 * folder. */
#ifndef TW_PATH_H
#define TW_PATH_H

/* A path's last part, as a pointer into it ("/" for the root). */
const char *path_base(const char *path);
/* The folder a path is in, in a new string. */
char *path_parent(const char *path);
/* `name` inside `folder`, in a new string. */
char *path_join(const char *folder, const char *name);
/* The path from the root, without ".", ".." and doubled slashes, in a new
 * string; links in it are left as they are, so ".." after one leads back to
 * the folder that holds it. */
char *path_clean(const char *path);

#endif

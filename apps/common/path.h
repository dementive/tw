/* Paths as strings: the part after the last slash, the folder, a name in a
 * folder. */
#ifndef TW_PATH_H
#define TW_PATH_H

#include <stdbool.h>
#include <stddef.h>

/* After the last dot in the final component, or "". */
const char *path_extension(const char *path);
/* A case-insensitive match in a NULL-terminated list. */
bool extension_in(const char *const *list, const char *ext);

/* An absolute XDG home or its fallback below HOME, in a new string. */
char *path_home(const char *variable, const char *fallback);
/* A file below the configuration or cache directory, in a new string.
 * home may also come from the password database. */
char *path_config(const char *home, const char *name);
char *path_cache(const char *name);
/* The system data directories, colon-separated. */
const char *path_data_system(void);
/* Up to max folders in XDG search order, each in a new string. */
size_t path_data_dirs(char **dirs, size_t max, const char *name);

/* A path's last part, as a pointer into it ("/" for the root). */
const char *path_base(const char *path);
/* The folder a path is in, in a new string. */
char *path_parent(const char *path);
/* How many of the `length` bytes of `text` fit in `most`, cut between
 * characters of UTF-8: for a name that is to be made shorter. */
int path_fit(const char *text, size_t length, size_t most);
/* `name` inside `folder`, in a new string. */
char *path_join(const char *folder, const char *name);
/* The path from the root, without ".", ".." and doubled slashes, in a new
 * string; links in it are left as they are, so ".." after one leads back to
 * the folder that holds it. */
char *path_clean(const char *path);
/* The folder a line of ~/.config/user-dirs.dirs names, if it is the one for
 * `key` (XDG_PICTURES_DIR="$HOME/Pictures"), in a new string; NULL if it is
 * not, or names none. */
char *path_user_dir(const char *line, const char *key, const char *home);
/* The user's folder of that kind ("XDG_VIDEOS_DIR"), in a new string: the one
 * user-dirs.dirs names, else `fallback` in their home. NULL without a home. */
char *path_user_folder(const char *key, const char *fallback);

/* A local file URI in a new string. */
char *file_uri(const char *path);
/* As in a file URI, without the scheme. */
char *path_escape(const char *path);
/* As above in 3 * strlen(path) + 1 bytes, returning the terminating NUL. */
char *path_escape_into(char *at, const char *path);
/* Decodes percent escapes, leaving malformed ones alone. */
void path_decode(char *text); /* in place */
char *path_unescape(const char *text);

#endif

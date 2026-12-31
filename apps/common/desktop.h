#ifndef TW_DESKTOP_H
#define TW_DESKTOP_H

#include <stdbool.h>
#include <stddef.h>

/* Borrowed until the callback returns. An entry that is not shown still
 * hides later entries of its ID. */
struct desktop_entry {
	const char *file, *id, *name, *generic, *keywords, *exec, *path, *mimes;
	bool shown, terminal, gpu;
};

void desktop_scan(const char *dirs, void (*add)(const struct desktop_entry *, void *), void *data);
char **desktop_argv(const char *exec, const char *name, const char *file, char *const *paths, size_t count);
void argv_free(char **argv);

#endif

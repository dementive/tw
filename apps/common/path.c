#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "path.h"

const char *path_base(const char *path) {
	const char *slash = strrchr(path, '/');
	return slash == NULL || (slash == path && slash[1] == '\0') ? path : slash + 1;
}

char *path_parent(const char *path) {
	const char *slash = strrchr(path, '/');
	if (slash == NULL || slash == path) {
		return strdup("/");
	}
	return strndup(path, (size_t)(slash - path));
}

char *path_join(const char *folder, const char *name) {
	char *path = NULL;
	if (asprintf(&path, "%s%s%s", folder, strcmp(folder, "/") == 0 ? "" : "/", name) < 0) {
		return NULL;
	}
	return path;
}

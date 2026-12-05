#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

int path_fit(const char *text, size_t length, size_t most) {
	if (length > most) {
		for (length = most; length > 0 && ((unsigned char)text[length] & 0xc0) == 0x80; length--) {
		}
	}
	return (int)length;
}

char *path_join(const char *folder, const char *name) {
	char *path = NULL;
	if (asprintf(&path, "%s%s%s", folder, strcmp(folder, "/") == 0 ? "" : "/", name) < 0) {
		return NULL;
	}
	return path;
}

char *path_clean(const char *path) {
	char *whole = NULL;
	if (path[0] == '/') {
		whole = strdup(path);
	} else {
		char *here = getcwd(NULL, 0);
		whole = here != NULL ? path_join(here, path) : NULL;
		free(here);
	}
	/* It only gets shorter, but for the root of nothing. */
	char *clean = whole != NULL ? malloc(strlen(whole) + 2) : NULL;
	if (clean == NULL) {
		free(whole);
		return NULL;
	}
	size_t used = 0;
	char *rest = whole;
	for (char *part; (part = strsep(&rest, "/")) != NULL;) {
		if (strcmp(part, "..") == 0) {
			while (used > 0 && clean[--used] != '/') {
			}
		} else if (part[0] != '\0' && strcmp(part, ".") != 0) {
			clean[used++] = '/';
			memcpy(clean + used, part, strlen(part));
			used += strlen(part);
		}
	}
	if (used == 0) {
		clean[used++] = '/';
	}
	clean[used] = '\0';
	free(whole);
	return clean;
}

#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "utf8.h"
#include "path.h"

const char *path_extension(const char *path) {
	const char *dot = strrchr(path, '.');
	return dot != NULL && strchr(dot, '/') == NULL ? dot + 1 : "";
}

bool extension_in(const char *const *list, const char *ext) {
	for (size_t i = 0; list[i] != NULL; i++) {
		if (strcasecmp(list[i], ext) == 0) {
			return true;
		}
	}
	return false;
}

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
	return (int)utf8_fit(text, length, most);
}

char *path_join(const char *folder, const char *name) {
	char *path = NULL;
	if (asprintf(&path, "%s%s%s", folder, strcmp(folder, "/") == 0 ? "" : "/", name) < 0) {
		return NULL;
	}
	return path;
}

char *path_home(const char *variable, const char *fallback) {
	const char *set = getenv(variable), *home = getenv("HOME");
	return set != NULL && set[0] == '/' ? strdup(set) :
		home != NULL && home[0] != '\0' ? path_join(home, fallback) : NULL;
}

static char *below(const char *variable, const char *home, const char *fallback, const char *name) {
	const char *base = getenv(variable);
	if (base != NULL && base[0] == '/') {
		return path_join(base, name);
	}
	char *path = NULL;
	if (home == NULL || !*home || asprintf(&path, "%s%s%s/%s", home,
			strcmp(home, "/") == 0 ? "" : "/", fallback, name) < 0) {
		return NULL;
	}
	return path;
}

char *path_config(const char *home, const char *name) {
	return below("XDG_CONFIG_HOME", home, ".config", name);
}

char *path_cache(const char *name) {
	return below("XDG_CACHE_HOME", getenv("HOME"), ".cache", name);
}

const char *path_data_system(void) {
	const char *dirs = getenv("XDG_DATA_DIRS");
	return dirs != NULL && *dirs ? dirs : "/usr/local/share:/usr/share";
}

size_t path_data_dirs(char **dirs, size_t max, const char *name) {
	size_t count = 0;
	char *own = path_home("XDG_DATA_HOME", ".local/share");
	if (own != NULL && count < max) {
		dirs[count++] = path_join(own, name);
	}
	free(own);
	const char *home = getenv("HOME");
	if (strcmp(name, "icons") == 0 && home != NULL && home[0] != '\0' && count < max) {
		dirs[count++] = path_join(home, ".icons");
	}
	char *copy = strdup(path_data_system()), *rest = copy;
	for (char *at; count < max && (at = strsep(&rest, ":")) != NULL;) {
		if (at[0] == '/') {
			dirs[count++] = path_join(at, name);
		}
	}
	free(copy);
	return count;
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

char *path_user_dir(const char *line, const char *key, const char *home) {
	size_t length = strlen(key);
	if (strncmp(line, key, length) != 0 || line[length] != '=') {
		return NULL;
	}
	const char *value = line + length + 1;
	const char *end = value + strcspn(value, "\r\n");
	if (*value == '"') {
		value++;
		end = value + strcspn(value, "\"\r\n");
	}
	bool rooted = *value == '/';
	bool in_home = strncmp(value, "$HOME", 5) == 0 && (value[5] == '/' || value + 5 == end);
	if (in_home) {
		value += 5;
	}
	while (end > value && end[-1] == '/') {
		end--;
	}
	char *path = NULL;
	if ((!in_home && !rooted) || asprintf(&path, "%s%.*s", in_home ? home : "",
			(int)(end - value), value) < 0) {
		return NULL;
	}
	return path;
}

char *path_user_folder(const char *key, const char *fallback) {
	const char *home = getenv("HOME");
	if (home == NULL || home[0] != '/') {
		return NULL;
	}
	char *list = path_config(home, "user-dirs.dirs");
	FILE *in = list != NULL ? fopen(list, "re") : NULL;
	char *folder = NULL, *line = NULL;
	size_t room = 0;
	while (in != NULL && folder == NULL && getline(&line, &room, in) > 0) {
		folder = path_user_dir(line, key, home);
	}
	if (in != NULL) {
		fclose(in);
	}
	free(line);
	free(list);
	return folder != NULL ? folder : path_join(home, fallback);
}

char *path_escape_into(char *at, const char *path) {
	for (const unsigned char *c = (const unsigned char *)path; *c != '\0'; c++) {
		if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
				*c == '-' || *c == '_' || *c == '.' || *c == '~' || *c == '/') {
			*at++ = (char)*c;
		} else {
			at += sprintf(at, "%%%02X", *c);
		}
	}
	*at = '\0';
	return at;
}

static char *escape(const char *path, const char *prefix) {
	char *out = malloc(strlen(prefix) + strlen(path) * 3 + 1);
	if (out == NULL) {
		return NULL;
	}
	path_escape_into(stpcpy(out, prefix), path);
	return out;
}

char *path_escape(const char *path) {
	return escape(path, "");
}

char *file_uri(const char *path) {
	return escape(path, "file://");
}

void path_decode(char *text) {
	char *at = text;
	for (const char *c = text; *c != '\0'; c++) {
		if (c[0] == '%' && c[1] != '\0' && c[2] != '\0' && strchr("0123456789abcdefABCDEF", c[1]) &&
				strchr("0123456789abcdefABCDEF", c[2])) {
			char hex[3] = {c[1], c[2], '\0'};
			*at++ = (char)strtol(hex, NULL, 16);
			c += 2;
		} else {
			*at++ = *c;
		}
	}
	*at = '\0';
}

char *path_unescape(const char *text) {
	char *out = strdup(text);
	if (out != NULL) {
		path_decode(out);
	}
	return out;
}

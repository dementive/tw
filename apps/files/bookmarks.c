#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "file.h"
#include "../common/path.h"
#include "../common/trash.h"
#include "bookmarks.h"

char *bookmarks_file(void) {
	const char *config = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	char *base = config != NULL && config[0] == '/' ? strdup(config) :
		home != NULL && home[0] != '\0' ? path_join(home, ".config") : NULL;
	char *dir = base != NULL ? path_join(base, "gtk-3.0") : NULL;
	char *file = dir != NULL ? path_join(dir, "bookmarks") : NULL;
	free(base);
	free(dir);
	return file;
}

/* The lines of a file, each without its line break. False if it is there and
 * could not be read whole: it must not be written anew from what was. */
static bool lines_read(const char *file, char ***result, size_t *count) {
	FILE *in = fopen(file, "r");
	bool whole = in != NULL || errno == ENOENT;
	char **lines = NULL, *line = NULL;
	size_t room = 0, line_room = 0;
	*count = 0;
	while (in != NULL && getline(&line, &line_room, in) > 0) {
		line[strcspn(line, "\r\n")] = '\0';
		if (*count == room) {
			room = room == 0 ? 16 : room * 2;
			char **grown = realloc(lines, room * sizeof(*grown));
			if (grown == NULL) {
				whole = false;
				break;
			}
			lines = grown;
		}
		lines[*count] = strdup(line);
		if (lines[*count] == NULL) {
			whole = false;
			break;
		}
		(*count)++;
	}
	free(line);
	if (in != NULL) {
		whole = whole && !ferror(in);
		fclose(in);
	}
	*result = lines;
	return whole;
}

static void lines_free(char **lines, size_t count) {
	for (size_t i = 0; i < count; i++) {
		free(lines[i]);
	}
	free(lines);
}

/* A "file://" line as a path and a label, or false if it is not one. */
static bool line_parse(const char *line, char **path, char **label) {
	if (strncmp(line, "file://", 7) != 0) {
		return false;
	}
	const char *space = strchr(line + 7, ' ');
	char *escaped = space != NULL ? strndup(line + 7, (size_t)(space - line - 7)) : strdup(line + 7);
	*path = escaped != NULL ? trash_unescape(escaped) : NULL;
	free(escaped);
	*label = space != NULL && space[1] != '\0' ? strdup(space + 1) : NULL;
	if (*path != NULL && (*path)[0] == '/') {
		return true;
	}
	free(*path);
	free(*label);
	*path = *label = NULL;
	return false;
}

size_t bookmarks_read(const char *file, struct bookmark **list) {
	size_t count, used = 0;
	char **lines;
	lines_read(file, &lines, &count);
	*list = calloc(count + 1, sizeof(**list));
	for (size_t i = 0; *list != NULL && i < count; i++) {
		char *path, *label;
		if (line_parse(lines[i], &path, &label)) {
			(*list)[used++] = (struct bookmark){path, label};
		}
	}
	lines_free(lines, count);
	return used;
}

void bookmarks_free(struct bookmark *list, size_t count) {
	for (size_t i = 0; i < count; i++) {
		free(list[i].path);
		free(list[i].label);
	}
	free(list);
}

/* Writes the lines anew, whole or not at all. */
static bool lines_write(const char *file, char **lines, size_t count) {
	struct file_write out;
	if (!file_write_open(&out, file, 0666)) {
		return false;
	}
	for (size_t i = 0; i < count; i++) {
		fprintf(out.stream, "%s\n", lines[i]);
	}
	return file_write_close(&out);
}

bool bookmarks_add(const char *file, const char *path) {
	size_t count;
	char **lines;
	if (!lines_read(file, &lines, &count)) {
		lines_free(lines, count);
		return false;
	}
	for (size_t i = 0; i < count; i++) {
		char *there, *label;
		if (line_parse(lines[i], &there, &label)) {
			bool same = strcmp(there, path) == 0;
			free(there);
			free(label);
			if (same) {
				lines_free(lines, count);
				return true;
			}
		}
	}
	char *escaped = trash_escape(path), *line = NULL;
	bool ok = escaped != NULL && asprintf(&line, "file://%s", escaped) >= 0;
	free(escaped);
	if (ok) {
		char **grown = realloc(lines, (count + 1) * sizeof(*grown));
		if (grown != NULL) {
			lines = grown;
			lines[count++] = line;
			ok = lines_write(file, lines, count);
		} else {
			free(line);
			ok = false;
		}
	}
	lines_free(lines, count);
	return ok;
}

/* Rewrites the file with the line of `path` removed or given a label. */
static bool change(const char *file, const char *path, const char *label, bool remove_it) {
	size_t count;
	char **lines;
	if (!lines_read(file, &lines, &count)) {
		lines_free(lines, count);
		return false;
	}
	bool found = false;
	for (size_t i = 0; i < count; i++) {
		char *there, *old_label;
		if (!line_parse(lines[i], &there, &old_label)) {
			continue;
		}
		bool same = strcmp(there, path) == 0;
		free(there);
		free(old_label);
		if (!same) {
			continue;
		}
		found = true;
		if (remove_it) {
			free(lines[i]);
			memmove(&lines[i], &lines[i + 1], (count - i - 1) * sizeof(*lines));
			count--;
			i--;
		} else {
			char *escaped = trash_escape(path), *line = NULL;
			if (escaped != NULL && asprintf(&line, label[0] != '\0' ? "file://%s %s" : "file://%s", escaped, label) >= 0) {
				free(lines[i]);
				lines[i] = line;
			}
			free(escaped);
		}
	}
	bool ok = found && lines_write(file, lines, count);
	lines_free(lines, count);
	return ok;
}

bool bookmarks_remove(const char *file, const char *path) {
	return change(file, path, NULL, true);
}

bool bookmarks_rename(const char *file, const char *path, const char *label) {
	return change(file, path, label, false);
}

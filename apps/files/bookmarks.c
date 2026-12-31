#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "strlist.h"
#include "file.h"
#include "../common/path.h"
#include "bookmarks.h"

char *bookmarks_file(void) {
	return path_config(getenv("HOME"), "gtk-3.0/bookmarks");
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

/* Return the local path, optionally keeping its label. */
static char *line_path(const char *line, char **label) {
	if (strncmp(line, "file://", 7) != 0) {
		return NULL;
	}
	const char *name = line + 7;
	size_t length = strcspn(name, " ");
	char *path = strndup(name, length);
	if (path == NULL) {
		return NULL;
	}
	path_decode(path);
	if (path[0] != '/') {
		free(path);
		return NULL;
	}
	if (label != NULL) {
		*label = name[length] && name[length + 1] ? strdup(name + length + 1) : NULL;
	}
	return path;
}

static bool line_matches(const char *line, const char *path) {
	char *there = line_path(line, NULL);
	bool same = there != NULL && strcmp(there, path) == 0;
	free(there);
	return same;
}

size_t bookmarks_read(const char *file, struct bookmark **list) {
	size_t count, used = 0;
	char **lines;
	lines_read(file, &lines, &count);
	*list = calloc(count + 1, sizeof(**list));
	for (size_t i = 0; *list != NULL && i < count; i++) {
		char *label, *path = line_path(lines[i], &label);
		if (path != NULL) {
			(*list)[used++] = (struct bookmark){path, label};
		}
	}
	strings_free(lines, count);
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
		strings_free(lines, count);
		return false;
	}
	for (size_t i = 0; i < count; i++) {
		if (line_matches(lines[i], path)) {
			strings_free(lines, count);
			return true;
		}
	}
	char *line = file_uri(path);
	bool ok = line != NULL;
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
	strings_free(lines, count);
	return ok;
}

/* Rewrites the file with the line of `path` removed or given a label. */
static bool change(const char *file, const char *path, const char *label, bool remove_it) {
	size_t count;
	char **lines;
	if (!lines_read(file, &lines, &count)) {
		strings_free(lines, count);
		return false;
	}
	bool found = false;
	for (size_t i = 0; i < count; i++) {
		if (!line_matches(lines[i], path)) {
			continue;
		}
		found = true;
		if (remove_it) {
			free(lines[i]);
			memmove(&lines[i], &lines[i + 1], (count - i - 1) * sizeof(*lines));
			count--;
			i--;
		} else {
			char *line = file_uri(path);
			if (line != NULL && *label != '\0') {
				char *uri = line;
				if (asprintf(&line, "%s %s", uri, label) < 0) {
					line = NULL;
				}
				free(uri);
			}
			if (line == NULL) {
				strings_free(lines, count);
				return false;
			}
			free(lines[i]);
			lines[i] = line;
		}
	}
	bool ok = found && lines_write(file, lines, count);
	strings_free(lines, count);
	return ok;
}

bool bookmarks_remove(const char *file, const char *path) {
	return change(file, path, NULL, true);
}

bool bookmarks_rename(const char *file, const char *path, const char *label) {
	return change(file, path, label, false);
}

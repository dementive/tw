#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "file.h"
#include "../common/mime.h"
#include "../common/path.h"
#include "../common/trash.h"
#include "apps.h"
#include "proc.h"

/* --- Reading an entry -------------------------------------------------------------------- */

/* The value of a key of the [Desktop Entry] group, in a new string; the
 * entry's text is cut where the next group begins. */
static char *entry_value(const char *text, const char *key) {
	size_t length = strlen(key);
	for (const char *line = text; line != NULL && *line != '\0'; ) {
		const char *end = strchr(line, '\n');
		if (line[0] == '[' && strncmp(line, "[Desktop Entry]", 15) != 0) {
			break; /* an action or another group */
		}
		if (strncmp(line, key, length) == 0 && line[length] == '=') {
			const char *value = line + length + 1;
			return end != NULL ? strndup(value, (size_t)(end - value)) : strdup(value);
		}
		line = end != NULL ? end + 1 : NULL;
	}
	return NULL;
}

static bool is_true(const char *value) {
	return value != NULL && strcmp(value, "true") == 0;
}

/* Is `name` in the semicolon list `list`? */
static bool list_has(const char *list, const char *name) {
	size_t length = strlen(name);
	for (const char *at = list; at != NULL && *at != '\0'; ) {
		const char *end = strchr(at, ';');
		size_t part = end != NULL ? (size_t)(end - at) : strlen(at);
		if (part == length && strncmp(at, name, length) == 0) {
			return true;
		}
		at = end != NULL ? end + 1 : NULL;
	}
	return false;
}

/* Is the entry for this desktop? XDG_CURRENT_DESKTOP is a list too. */
static bool shown_here(const char *only, const char *not_in) {
	const char *current = getenv("XDG_CURRENT_DESKTOP");
	char names[256];
	snprintf(names, sizeof(names), "%s", current != NULL ? current : "");
	bool listed_only = false, listed_not = false;
	for (char *name = strtok(names, ":"); name != NULL; name = strtok(NULL, ":")) {
		listed_only = listed_only || (only != NULL && list_has(only, name));
		listed_not = listed_not || (not_in != NULL && list_has(not_in, name));
	}
	return !listed_not && (only == NULL || only[0] == '\0' || listed_only);
}

static char *read_all(const char *path) {
	FILE *file = fopen(path, "r");
	if (file == NULL) {
		return NULL;
	}
	size_t room = 4096, used = 0;
	char *text = malloc(room);
	while (text != NULL) {
		size_t got = fread(text + used, 1, room - used - 1, file);
		used += got;
		if (got == 0) {
			break;
		}
		if (room - used < 2) {
			char *grown = realloc(text, room *= 2);
			if (grown == NULL) {
				free(text);
				text = NULL;
				break;
			}
			text = grown;
		}
	}
	bool failed = ferror(file) != 0;
	fclose(file);
	if (text != NULL && failed) {
		free(text);
		errno = EIO; /* part of a file is not the file */
		return NULL;
	}
	if (text != NULL) {
		text[used] = '\0';
	}
	return text;
}

static void add_entry(struct apps *apps, const char *file, const char *id) {
	for (size_t i = 0; i < apps->count; i++) {
		if (strcmp(apps->list[i].id, id) == 0) {
			return; /* the first directory's entry hides the later ones */
		}
	}
	char *text = read_all(file);
	if (text == NULL) {
		return;
	}
	char *type = entry_value(text, "Type"), *name = entry_value(text, "Name"), *exec = entry_value(text, "Exec");
	char *hidden = entry_value(text, "Hidden"), *no_display = entry_value(text, "NoDisplay");
	char *only = entry_value(text, "OnlyShowIn"), *not_in = entry_value(text, "NotShowIn");
	char *try_exec = entry_value(text, "TryExec"), *mimes = entry_value(text, "MimeType"), *terminal = entry_value(text, "Terminal");
	bool ok = type != NULL && strcmp(type, "Application") == 0 && name != NULL && exec != NULL &&
		!is_true(hidden) && !is_true(no_display) && shown_here(only, not_in) &&
		(try_exec == NULL || proc_found(try_exec));
	struct app *grown = ok ? realloc(apps->list, (apps->count + 1) * sizeof(*grown)) : NULL;
	if (grown != NULL) {
		apps->list = grown;
		apps->list[apps->count++] = (struct app){strdup(id), name, exec, strdup(file), mimes != NULL ? mimes : strdup(""),
			is_true(terminal)};
		name = exec = mimes = NULL;
	}
	free(type);
	free(name);
	free(exec);
	free(hidden);
	free(no_display);
	free(only);
	free(not_in);
	free(try_exec);
	free(mimes);
	free(terminal);
	free(text);
}

/* The entries of one directory, and of the directories in it ("kde/foo.desktop"
 * has the id "kde-foo.desktop"). */
static void scan(struct apps *apps, const char *dir, const char *prefix) {
	DIR *open = opendir(dir);
	for (struct dirent *item; open != NULL && (item = readdir(open)) != NULL;) {
		if (item->d_name[0] == '.') {
			continue;
		}
		char *path = path_join(dir, item->d_name);
		char *id = NULL;
		size_t length = strlen(item->d_name);
		if (path == NULL || asprintf(&id, "%s%s", prefix, item->d_name) < 0) {
			free(path);
			continue;
		}
		if (length > 8 && strcmp(item->d_name + length - 8, ".desktop") == 0) {
			add_entry(apps, path, id);
		} else if (item->d_type == DT_DIR && prefix[0] == '\0') {
			char *sub_prefix = NULL;
			if (asprintf(&sub_prefix, "%s-", item->d_name) >= 0) {
				scan(apps, path, sub_prefix);
				free(sub_prefix);
			}
		}
		free(path);
		free(id);
	}
	if (open != NULL) {
		closedir(open);
	}
}

static int by_name(const void *a, const void *b) {
	return strcasecmp(((const struct app *)a)->name, ((const struct app *)b)->name);
}

void apps_load(struct apps *apps, const char *dirs) {
	*apps = (struct apps){0};
	char list[4096];
	if (dirs != NULL) {
		snprintf(list, sizeof(list), "%s", dirs);
	} else {
		const char *data_home = getenv("XDG_DATA_HOME"), *home = getenv("HOME"), *data_dirs = getenv("XDG_DATA_DIRS");
		char *own = data_home != NULL && data_home[0] == '/' ? strdup(data_home) :
			home != NULL ? path_join(home, ".local/share") : NULL;
		snprintf(list, sizeof(list), "%s:%s", own != NULL ? own : "",
			data_dirs != NULL && data_dirs[0] != '\0' ? data_dirs : "/usr/local/share:/usr/share");
		free(own);
	}
	for (char *at = list, *next; at != NULL; at = next) {
		next = strchr(at, ':');
		if (next != NULL) {
			*next++ = '\0';
		}
		char *dir = at[0] != '\0' ? path_join(at, "applications") : NULL;
		if (dir != NULL) {
			scan(apps, dir, "");
		}
		free(dir);
	}
	if (apps->count > 0) { /* none leaves no list to give qsort() */
		qsort(apps->list, apps->count, sizeof(*apps->list), by_name);
	}
}

void apps_free(struct apps *apps) {
	for (size_t i = 0; i < apps->count; i++) {
		free(apps->list[i].id);
		free(apps->list[i].name);
		free(apps->list[i].exec);
		free(apps->list[i].file);
		free(apps->list[i].mimes);
	}
	free(apps->list);
	*apps = (struct apps){0};
}

/* --- Which program for which type --------------------------------------------------------- */

/* The first program there is among those one mimeapps.list gives a type as
 * its default, or -1. */
static long listed_in(const struct apps *apps, const char *file, const char *type) {
	char *text = read_all(file);
	long found = -1;
	bool in_defaults = false;
	size_t length = strlen(type);
	for (const char *line = text; line != NULL && *line != '\0' && found < 0;) {
		const char *end = strchr(line, '\n');
		if (line[0] == '[') {
			in_defaults = strncmp(line, "[Default Applications]", 22) == 0;
		} else if (in_defaults && strncmp(line, type, length) == 0 && line[length] == '=') {
			for (const char *id = line + length + 1; found < 0 && *id != '\0' && *id != '\n';) {
				size_t part = strcspn(id, ";\n");
				for (size_t i = 0; i < apps->count && found < 0; i++) {
					if (strlen(apps->list[i].id) == part && strncmp(apps->list[i].id, id, part) == 0) {
						found = (long)i;
					}
				}
				id += part + (id[part] == ';');
			}
		}
		line = end != NULL ? end + 1 : NULL;
	}
	free(text);
	return found;
}

/* The lists of one folder: those named for the desktops one is on first. */
static long listed_under(const struct apps *apps, const char *folder, const char *type) {
	long found = -1;
	const char *desktops = getenv("XDG_CURRENT_DESKTOP");
	for (const char *at = desktops != NULL ? desktops : ""; *at != '\0' && found < 0;) {
		size_t part = strcspn(at, ":");
		char name[64];
		if (part > 0 && part < 40) {
			snprintf(name, sizeof(name), "%.*s-mimeapps.list", (int)part, at);
			for (char *c = name; *c != '\0'; c++) {
				*c = (char)tolower((unsigned char)*c);
			}
			char *file = path_join(folder, name);
			found = file != NULL ? listed_in(apps, file, type) : -1;
			free(file);
		}
		at += part + (at[part] == ':');
	}
	if (found < 0) {
		char *file = path_join(folder, "mimeapps.list");
		found = file != NULL ? listed_in(apps, file, type) : -1;
		free(file);
	}
	return found;
}

/* A folder from the environment, or one under the home folder where it names
 * none, in a new string. */
static char *own_folder(const char *variable, const char *below_home) {
	const char *set = getenv(variable), *home = getenv("HOME");
	return set != NULL && set[0] == '/' ? strdup(set) : home != NULL ? path_join(home, below_home) : NULL;
}

/* The program set to open a type, or -1: by the user's lists, then the
 * system's, in the order of the MIME applications specification. */
static long default_for(const struct apps *apps, const char *type) {
	const char *configs = getenv("XDG_CONFIG_DIRS"), *shared = getenv("XDG_DATA_DIRS");
	char *config = own_folder("XDG_CONFIG_HOME", ".config"), *data = own_folder("XDG_DATA_HOME", ".local/share");
	const struct {
		const char *folders, *below;
	} places[] = {
		{config, NULL},
		{configs != NULL && configs[0] != '\0' ? configs : "/etc/xdg", NULL},
		{data, "applications"},
		{shared != NULL && shared[0] != '\0' ? shared : "/usr/local/share:/usr/share", "applications"},
	};
	long found = -1;
	for (size_t i = 0; i < sizeof(places) / sizeof(places[0]) && found < 0; i++) {
		for (const char *at = places[i].folders; at != NULL && *at != '\0' && found < 0;) {
			size_t part = strcspn(at, ":");
			char *folder = part > 0 ? strndup(at, part) : NULL;
			if (folder != NULL && places[i].below != NULL) {
				char *under = path_join(folder, places[i].below);
				free(folder);
				folder = under;
			}
			found = folder != NULL ? listed_under(apps, folder, type) : -1;
			free(folder);
			at += part + (at[part] == ':');
		}
	}
	free(config);
	free(data);
	return found;
}

size_t apps_for(const struct apps *apps, const char *type, size_t *found, size_t max) {
	size_t used = 0;
	bool taken[1024] = {false};
	long preferred = default_for(apps, type);
	if (preferred >= 0 && preferred < 1024 && used < max) {
		found[used++] = (size_t)preferred;
		taken[preferred] = true;
	}
	/* Those that name the type itself, then those that name a type it is a kind
	 * of: of these, the one set to open that other type first. */
	for (int pass = 0; pass < 2; pass++) {
		size_t from = used;
		for (size_t i = 0; i < apps->count && i < 1024 && used < max; i++) {
			if (taken[i]) {
				continue;
			}
			bool hit = false, chosen = false;
			for (const char *at = apps->list[i].mimes; *at != '\0' && !hit;) {
				const char *end = strchr(at, ';');
				size_t part = end != NULL ? (size_t)(end - at) : strlen(at);
				char name[128];
				if (part > 0 && part < sizeof(name)) {
					snprintf(name, sizeof(name), "%.*s", (int)part, at);
					hit = pass == 0 ? strcmp(name, type) == 0 :
						strcmp(name, "application/octet-stream") != 0 && mime_is_a(type, name);
					chosen = hit && pass == 1 && preferred < 0 && default_for(apps, name) == (long)i;
				}
				at = end != NULL ? end + 1 : at + part;
			}
			if (hit) {
				found[used++] = i;
				taken[i] = true;
				if (chosen) {
					memmove(&found[from + 1], &found[from], (used - 1 - from) * sizeof(*found));
					found[from] = i;
					preferred = (long)i;
				}
			}
		}
	}
	return used;
}

/* The user's mimeapps.list, in a new string. */
static char *mimeapps_path(void) {
	const char *config = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	char *base = config != NULL && config[0] == '/' ? strdup(config) : home != NULL ? path_join(home, ".config") : NULL;
	char *file = base != NULL ? path_join(base, "mimeapps.list") : NULL;
	free(base);
	return file;
}

bool apps_set_default(const char *file, const char *type, const char *id) {
	char *own = file == NULL ? mimeapps_path() : NULL;
	const char *path = file != NULL ? file : own;
	if (path == NULL) {
		return false;
	}
	char *text = read_all(path);
	if (text == NULL && errno == ENOENT) {
		text = strdup(""); /* there is none yet: any other failing leaves it be */
	}
	char *out = text != NULL ? malloc(strlen(text) + strlen(type) + strlen(id) + 64) : NULL;
	if (out == NULL) {
		free(text);
		free(own);
		return false;
	}
	size_t used = 0, type_length = strlen(type);
	bool in_defaults = false, section_seen = false, written = false;
	size_t group_end = 0;
	/* Line by line: the line of the type in the group is replaced; if the group has none the line
	 * goes at the end of it; if there is no group it is made at the end of the file. */
	const char *line = text;
	while (*line != '\0') {
		const char *end = strchr(line, '\n');
		size_t length = end != NULL ? (size_t)(end - line) : strlen(line);
		bool header = line[0] == '[';
		if (header && in_defaults && !written) {
			/* After the last line of the group that has something in it, not after its blank ones. */
			char added[1024];
			size_t add = (size_t)snprintf(added, sizeof(added), "%s=%s;\n", type, id);
			memmove(out + group_end + add, out + group_end, used - group_end);
			memcpy(out + group_end, added, add);
			used += add;
			written = true;
		}
		if (header) {
			in_defaults = strncmp(line, "[Default Applications]", 22) == 0;
			section_seen = section_seen || in_defaults;
		}
		if (in_defaults && !header && length > type_length && strncmp(line, type, type_length) == 0 && line[type_length] == '=') {
			if (!written) {
				used += (size_t)sprintf(out + used, "%s=%s;\n", type, id);
				written = true;
			}
		} else {
			memcpy(out + used, line, length);
			used += length;
			if (end != NULL) {
				out[used++] = '\n';
			}
			if (in_defaults && length > 0) {
				group_end = used;
			}
		}
		line = end != NULL ? end + 1 : line + length;
	}
	out[used] = '\0';
	/* The text may be longer than room for the lines added: it was sized with some to spare. */
	char *result = NULL;
	if (!written) {
		bool newline = used > 0 && out[used - 1] != '\n';
		if (asprintf(&result, "%s%s%s%s=%s;\n", out, newline ? "\n" : "", section_seen ? "" : "[Default Applications]\n",
				type, id) < 0) {
			result = NULL;
		}
		free(out);
	} else {
		result = out;
	}
	free(text);
	bool ok = result != NULL;
	if (ok) {
		struct file_write out_file;
		ok = file_write_open(&out_file, path, 0666);
		if (ok) {
			fputs(result, out_file.stream);
			ok = file_write_close(&out_file);
		}
	}
	free(result);
	free(own);
	return ok;
}

/* --- Making the command ------------------------------------------------------------------ */

bool app_takes_many(const struct app *app) {
	for (const char *at = app->exec; *at != '\0'; at++) {
		if (at[0] == '%' && (at[1] == 'F' || at[1] == 'U')) {
			return true;
		}
		if (at[0] == '%' && at[1] != '\0') {
			at++;
		}
	}
	return false;
}

static void argv_push(char ***argv, size_t *count, char *value) {
	char **grown = realloc(*argv, (*count + 2) * sizeof(*grown));
	if (grown == NULL) {
		free(value);
		return;
	}
	*argv = grown;
	grown[(*count)++] = value;
	grown[*count] = NULL;
}

void argv_free(char **argv) {
	for (size_t i = 0; argv != NULL && argv[i] != NULL; i++) {
		free(argv[i]);
	}
	free(argv);
}

/* One path as a file: URI, for %u and %U. */
static char *uri_of(const char *path) {
	char *escaped = trash_escape(path), *uri = NULL;
	if (escaped == NULL || asprintf(&uri, "file://%s", escaped) < 0) {
		uri = NULL;
	}
	free(escaped);
	return uri;
}

char **app_argv(const struct app *app, char *const *paths, size_t count) {
	char **argv = NULL;
	size_t used = 0;
	const char *at = app->exec;
	while (*at != '\0') {
		while (*at == ' ' || *at == '\t') {
			at++;
		}
		if (*at == '\0') {
			break;
		}
		/* One argument: quotes group, a backslash in them escapes, and the field
		 * codes are filled in as they come. */
		char *word = strdup("");
		size_t length = 0;
		bool quoted = false, whole_many = false;
		const char *start = at;
		while (*at != '\0' && (quoted || (*at != ' ' && *at != '\t'))) {
			char piece[4096] = "";
			if (*at == '"') {
				quoted = !quoted;
				at++;
				continue;
			}
			if (quoted && *at == '\\' && at[1] != '\0') {
				at++;
			}
			if (*at == '%' && at[1] != '\0') {
				char code = at[1];
				at += 2;
				switch (code) {
				case '%':
					snprintf(piece, sizeof(piece), "%%");
					break;
				case 'f':
				case 'd':
					snprintf(piece, sizeof(piece), "%s", count > 0 ? paths[0] : "");
					break;
				case 'u': {
					char *uri = count > 0 ? uri_of(paths[0]) : NULL;
					snprintf(piece, sizeof(piece), "%s", uri != NULL ? uri : "");
					free(uri);
					break;
				}
				case 'F':
				case 'U':
					whole_many = (at - 2 == start) && (*at == '\0' || *at == ' ' || *at == '\t');
					if (!whole_many) {
						snprintf(piece, sizeof(piece), "%s", count > 0 ? paths[0] : "");
					}
					break;
				case 'c':
					snprintf(piece, sizeof(piece), "%s", app->name);
					break;
				case 'k':
					snprintf(piece, sizeof(piece), "%s", app->file);
					break;
				default: /* %i and the ones nobody uses any more */
					break;
				}
			} else {
				snprintf(piece, sizeof(piece), "%c", *at++);
			}
			size_t add = strlen(piece);
			char *grown = realloc(word, length + add + 1);
			if (grown == NULL) {
				break;
			}
			word = grown;
			memcpy(word + length, piece, add + 1);
			length += add;
		}
		if (whole_many) {
			for (size_t i = 0; i < count; i++) {
				char *value = at[-1] == 'U' ? uri_of(paths[i]) : strdup(paths[i]);
				argv_push(&argv, &used, value);
			}
			free(word);
		} else if (length > 0 || start != at) {
			if (length == 0) {
				free(word); /* a code that came to nothing leaves no empty argument */
			} else {
				argv_push(&argv, &used, word);
			}
		} else {
			free(word);
		}
	}
	if (used == 0) {
		argv_free(argv);
		return NULL;
	}
	return argv;
}

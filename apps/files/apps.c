#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "apps.h"
#include "file.h"
#include "../common/mime.h"
#include "../common/path.h"

/* --- Reading an entry -------------------------------------------------------------------- */

static void app_free(struct app *app) {
	free(app->id);
	free(app->name);
	free(app->exec);
	free(app->file);
	free(app->mimes);
}

struct loading {
	struct apps *apps;
	size_t room;
};

static void add_entry(const struct desktop_entry *entry, void *data) {
	struct loading *load = data;
	struct apps *apps = load->apps;
	for (size_t i = 0; i < apps->count; i++) {
		if (strcmp(apps->list[i].id, entry->id) == 0) {
			return;
		}
	}
	if (apps->count == load->room) {
		size_t more = load->room == 0 ? 16 : load->room * 2;
		struct app *grown = reallocarray(apps->list, more, sizeof(*grown));
		if (grown == NULL) {
			return;
		}
		apps->list = grown;
		load->room = more;
	}
	struct app app = {.id = strdup(entry->id), .terminal = entry->terminal};
	if (entry->shown) {
		app.name = strdup(entry->name);
		app.exec = strdup(entry->exec);
		app.file = strdup(entry->file);
		app.mimes = strdup(entry->mimes != NULL ? entry->mimes : "");
		if (!app.name || !app.exec || !app.file || !app.mimes) {
			app_free(&app);
			return;
		}
	}
	if (app.id != NULL) {
		apps->list[apps->count++] = app;
	} else {
		app_free(&app);
	}
}

static int by_name(const void *a, const void *b) {
	return strcasecmp(((const struct app *)a)->name, ((const struct app *)b)->name);
}

void apps_load(struct apps *apps, const char *dirs) {
	*apps = (struct apps){0};
	struct loading load = {.apps = apps};
	desktop_scan(dirs, add_entry, &load);
	/* Hidden IDs have done their job once all directories have been read. */
	size_t shown = 0;
	for (size_t i = 0; i < apps->count; i++) {
		if (apps->list[i].name != NULL) {
			apps->list[shown++] = apps->list[i];
		} else {
			free(apps->list[i].id);
		}
	}
	apps->count = shown;
	if (apps->count > 0) { /* none leaves no list to give qsort() */
		qsort(apps->list, apps->count, sizeof(*apps->list), by_name);
	}
}

void apps_free(struct apps *apps) {
	for (size_t i = 0; i < apps->count; i++) {
		app_free(&apps->list[i]);
	}
	free(apps->list);
	*apps = (struct apps){0};
}

/* --- Which program for which type --------------------------------------------------------- */

/* The first program there is among those one mimeapps.list gives a type as
 * its default, or -1. */
static long listed_in(const struct apps *apps, const char *file, const char *type) {
	char *text = file_read(file);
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

/* The program set to open a type, or -1: by the user's lists, then the
 * system's, in the order of the MIME applications specification. */
static long default_for(const struct apps *apps, const char *type) {
	const char *configs = getenv("XDG_CONFIG_DIRS");
	char *config = path_home("XDG_CONFIG_HOME", ".config"), *data = path_home("XDG_DATA_HOME", ".local/share");
	const struct {
		const char *folders, *below;
	} places[] = {
		{config, NULL},
		{configs != NULL && configs[0] != '\0' ? configs : "/etc/xdg", NULL},
		{data, "applications"},
		{path_data_system(), "applications"},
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
	char *base = path_home("XDG_CONFIG_HOME", ".config");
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
	char *text = file_read(path);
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

char **app_argv(const struct app *app, char *const *paths, size_t count) {
	return desktop_argv(app->exec, app->name, app->file, paths, count);
}

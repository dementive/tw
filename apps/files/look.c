#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/win.h"
#include "config.h"
#include "files.h"
#include "icons.h"
#include "look.h"
#include "mime.h"
#include "runner.h"
#include "thumbs.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

static void changed(void) {
	say("thumbnails ready");
	look_retry(&view->folder);
	win_redraw();
}

void look_init(void) {
	runner_init(win_watch);
	icons_init(NULL, icon_theme_fallback, changed);
	thumbs_init(changed);
}

void look_close(void) {
	thumbs_close();
	icons_close();
	runner_close();
	mime_close();
}

/* The runner's timeouts are looked at while something is running, no longer. */
static void timer_arm(void) {
	if (runner_busy() > 0) {
		timer_set(TIMER_RUNNER, 5000);
	}
}

void look_timer(void) {
	thumbs_check();
	timer_arm();
}

/* --- Icon names for a type, kept ------------------------------------------------------- */

static struct {
	const char *type;
	const char *names[14];
	size_t count;
} known[48];
static size_t known_count;

static size_t names_for(const char *type, const char *const **names) {
	for (size_t i = 0; i < known_count; i++) {
		if (known[i].type == type || strcmp(known[i].type, type) == 0) {
			*names = known[i].names;
			return known[i].count;
		}
	}
	if (known_count == LENGTH(known)) {
		known_count = 0; /* the few that are in use are found again at once */
	}
	known[known_count].type = type;
	known[known_count].count = mime_icon_names(type, known[known_count].names, LENGTH(known[0].names));
	*names = known[known_count].names;
	return known[known_count++].count;
}

/* The user's folders (Documents, Music and the rest) have icons of their own.
 * ~/.config/user-dirs.dirs says where they are. */
static struct {
	char *path;
	const char *icon;
} special[10];
static size_t special_count;
static bool special_read;

static void special_load(void) {
	special_read = true;
	const char *config = getenv("XDG_CONFIG_HOME");
	char *base = config != NULL && config[0] == '/' ? strdup(config) : path_join(home, ".config");
	char *file = base != NULL ? path_join(base, "user-dirs.dirs") : NULL;
	free(base);
	FILE *in = file != NULL ? fopen(file, "r") : NULL;
	free(file);
	static const struct {
		const char *key, *icon;
	} kinds[] = {
		{"XDG_DESKTOP_DIR", "user-desktop"}, {"XDG_DOCUMENTS_DIR", "folder-documents"},
		{"XDG_DOWNLOAD_DIR", "folder-download"}, {"XDG_MUSIC_DIR", "folder-music"},
		{"XDG_PICTURES_DIR", "folder-pictures"}, {"XDG_VIDEOS_DIR", "folder-videos"},
		{"XDG_PUBLICSHARE_DIR", "folder-publicshare"}, {"XDG_TEMPLATES_DIR", "folder-templates"},
	};
	char *line = NULL;
	size_t room = 0;
	while (in != NULL && getline(&line, &room, in) > 0) {
		for (size_t k = 0; k < LENGTH(kinds) && special_count < LENGTH(special); k++) {
			size_t length = strlen(kinds[k].key);
			if (strncmp(line, kinds[k].key, length) != 0 || line[length] != '=') {
				continue;
			}
			char *value = line + length + 1;
			value[strcspn(value, "\r\n")] = '\0';
			if (value[0] == '"') {
				value++;
				value[strcspn(value, "\"")] = '\0';
			}
			char *path = strncmp(value, "$HOME", 5) == 0 ? path_join(home, value[5] == '/' ? value + 6 : value + 5) :
				strdup(value);
			if (path != NULL) {
				special[special_count].path = path;
				special[special_count++].icon = kinds[k].icon;
			}
		}
	}
	free(line);
	if (in != NULL) {
		fclose(in);
	}
}

/* --- An entry --------------------------------------------------------------------------------- */

static void type_work_out(const struct folder *folder, struct entry *entry) {
	char *path = entry_path(folder, entry);
	entry->mime = mime_of_file(path, entry->name, entry->mode);
	if (entry_is_dir(entry) && !folder->trash && path != NULL) {
		if (!special_read) {
			special_load();
		}
		entry->icon_hint = strcmp(path, home) == 0 ? "user-home" : NULL;
		for (size_t i = 0; i < special_count && entry->icon_hint == NULL; i++) {
			if (strcmp(special[i].path, path) == 0) {
				entry->icon_hint = special[i].icon;
			}
		}
	}
	free(path);
}

const struct image *look_entry(const struct folder *folder, struct entry *entry, int px) {
	if (entry->mime == NULL) {
		type_work_out(folder, entry);
	}
	/* A thumbnail, once a file is known to have a type that makes one. */
	if (S_ISREG(entry->mode) && !folder->trash) {
		if (entry->thumb_px != px && entry->thumb != NULL) {
			image_free(entry->thumb);
			entry->thumb = NULL;
			entry->thumb_state = THUMB_UNKNOWN;
		}
		if (entry->thumb_state == THUMB_UNKNOWN || (entry->thumb_px != px && entry->thumb_state != THUMB_PENDING)) {
			char *path = entry_path(folder, entry);
			enum thumb_state state = THUMB_UNKNOWN;
			struct image *made = path != NULL ? thumb_get(path, entry->mime, entry->mtime, entry->size, px,
				&state) : NULL;
			free(path);
			entry->thumb_px = px;
			if (made != NULL) {
				entry->thumb = made;
				entry->thumb_state = THUMB_READY;
			} else {
				entry->thumb_state = state == THUMB_UNKNOWN ? THUMB_NONE : state;
				if (state == THUMB_PENDING) {
					timer_arm();
				}
			}
		}
		if (entry->thumb != NULL) {
			return entry->thumb;
		}
	}
	const char *names[18];
	size_t count = 0;
	if (entry->icon_hint != NULL) {
		names[count++] = entry->icon_hint;
	}
	const char *const *from;
	size_t more = names_for(entry->mime, &from);
	for (size_t i = 0; i < more && count < LENGTH(names); i++) {
		names[count++] = from[i];
	}
	return icon_get(names, count, px);
}

const struct image *look_named(const char *name, int px) {
	return icon_get(&name, 1, px);
}

void look_prefetch(const struct folder *folder, struct entry *entry, int px) {
	if (!S_ISREG(entry->mode) || folder->trash || entry->thumb != NULL || entry->prefetch_px == px) {
		return;
	}
	entry->prefetch_px = px;
	if (entry->mime == NULL) {
		type_work_out(folder, entry);
	}
	char *path = entry_path(folder, entry);
	if (path != NULL) {
		thumb_prefetch(path, entry->mime, entry->mtime, entry->size, px);
		timer_arm();
	}
	free(path);
}

void look_retry(struct folder *folder) {
	for (size_t i = 0; i < folder->count; i++) {
		if (folder->entries[i].thumb_state == THUMB_PENDING) {
			folder->entries[i].thumb_state = THUMB_UNKNOWN;
		}
	}
}

void look_release(struct folder *folder) {
	for (size_t i = 0; i < folder->count; i++) {
		struct entry *entry = &folder->entries[i];
		if (entry->thumb != NULL) {
			image_free(entry->thumb);
			entry->thumb = NULL;
		}
		if (entry->thumb_state != THUMB_PENDING) {
			entry->thumb_state = THUMB_UNKNOWN;
		}
	}
}

void look_trim(struct folder *folder, long first, long last) {
	long span = last - first + 1, held = 0;
	for (size_t i = 0; i < folder->count; i++) {
		held += folder->entries[i].thumb != NULL;
	}
	if (held <= span * 3 + 16) {
		return;
	}
	for (size_t i = 0; i < folder->count; i++) {
		struct entry *entry = &folder->entries[i];
		if (entry->thumb != NULL && ((long)i < first - span || (long)i > last + span)) {
			image_free(entry->thumb);
			entry->thumb = NULL;
			entry->thumb_state = THUMB_UNKNOWN;
		}
	}
}

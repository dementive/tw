#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "file.h"
#include "fs.h"
#include "icons.h"
#include "proc.h"
#include "thumbs.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

static const char *test_data, *test_cache;
static void (*changed_callback)(void);
static char *theme_name;

void icons_test_dirs(const char *data, const char *cache) {
	test_data = data;
	test_cache = cache;
}

/* --- Where themes are --------------------------------------------------------------- */

static char *bases[12];
static size_t base_count;

static void bases_load(void) {
	if (base_count > 0) {
		return;
	}
	if (test_data != NULL) {
		bases[base_count++] = path_join(test_data, "icons");
		return;
	}
	const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
	if (data != NULL && data[0] == '/') {
		bases[base_count++] = path_join(data, "icons");
	} else if (home != NULL && home[0] != '\0') {
		char *share = path_join(home, ".local/share");
		bases[base_count++] = share != NULL ? path_join(share, "icons") : NULL;
		free(share);
	}
	if (home != NULL && home[0] != '\0') {
		bases[base_count++] = path_join(home, ".icons");
	}
	const char *list = getenv("XDG_DATA_DIRS");
	char *copy = strdup(list != NULL && list[0] != '\0' ? list : "/usr/local/share:/usr/share");
	for (char *at = copy, *next; copy != NULL && at != NULL && base_count < LENGTH(bases); at = next) {
		next = strchr(at, ':');
		if (next != NULL) {
			*next++ = '\0';
		}
		if (at[0] == '/') {
			bases[base_count++] = path_join(at, "icons");
		}
	}
	free(copy);
}

/* --- Themes ------------------------------------------------------------------------------ */

enum dir_type {
	DIR_FIXED,
	DIR_SCALABLE,
	DIR_THRESHOLD,
};

struct icon_dir {
	char *path;
	int size, min, max, threshold;
	enum dir_type type;
};

struct theme {
	char *name;
	struct icon_dir *dirs;
	size_t dir_count;
	char **parents;
	size_t parent_count;
	bool exists;
};

static struct theme themes[16];
static size_t theme_count;

static void theme_free(struct theme *theme) {
	free(theme->name);
	for (size_t i = 0; i < theme->dir_count; i++) {
		free(theme->dirs[i].path);
	}
	free(theme->dirs);
	for (size_t i = 0; i < theme->parent_count; i++) {
		free(theme->parents[i]);
	}
	free(theme->parents);
	*theme = (struct theme){0};
}

/* Splits "a,b,c" in place. */
static size_t split(char *list, char **parts, size_t max) {
	size_t count = 0;
	for (char *at = list, *next; at != NULL && count < max; at = next) {
		next = strchr(at, ',');
		if (next != NULL) {
			*next++ = '\0';
		}
		while (*at == ' ') {
			at++;
		}
		if (*at != '\0') {
			parts[count++] = at;
		}
	}
	return count;
}

static void theme_parse(struct theme *theme, const char *file) {
	FILE *in = fopen(file, "r");
	if (in == NULL) {
		return;
	}
	char *line = NULL, *directories = NULL, *inherits = NULL, *section = NULL;
	size_t room = 0;
	struct icon_dir current = {0};
	bool in_theme = false;
	struct {
		char *section;
		struct icon_dir dir;
	} *sections = NULL;
	size_t section_count = 0, section_room = 0;
	while (getline(&line, &room, in) > 0) {
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '[') {
			char *end = strchr(line, ']');
			if (end == NULL) {
				continue;
			}
			*end = '\0';
			free(section);
			section = strdup(line + 1);
			in_theme = section != NULL && strcmp(section, "Icon Theme") == 0;
			current = (struct icon_dir){.type = DIR_THRESHOLD, .threshold = 2};
			if (!in_theme && section != NULL) {
				if (section_count == section_room) {
					section_room = section_room == 0 ? 64 : section_room * 2;
					void *grown = realloc(sections, section_room * sizeof(*sections));
					if (grown == NULL) {
						break;
					}
					sections = grown;
				}
				sections[section_count].section = strdup(section);
				sections[section_count].dir = current;
				section_count++;
			}
			continue;
		}
		char *value = strchr(line, '=');
		if (value == NULL) {
			continue;
		}
		*value++ = '\0';
		if (in_theme) {
			if (strcmp(line, "Directories") == 0 && directories == NULL) {
				directories = strdup(value);
			} else if (strcmp(line, "Inherits") == 0 && inherits == NULL) {
				inherits = strdup(value);
			}
		} else if (section_count > 0) {
			struct icon_dir *dir = &sections[section_count - 1].dir;
			if (strcmp(line, "Size") == 0) {
				dir->size = atoi(value);
			} else if (strcmp(line, "MinSize") == 0) {
				dir->min = atoi(value);
			} else if (strcmp(line, "MaxSize") == 0) {
				dir->max = atoi(value);
			} else if (strcmp(line, "Threshold") == 0) {
				dir->threshold = atoi(value);
			} else if (strcmp(line, "Type") == 0) {
				dir->type = strcmp(value, "Fixed") == 0 ? DIR_FIXED : strcmp(value, "Scalable") == 0 ?
					DIR_SCALABLE : DIR_THRESHOLD;
			} else if (strcmp(line, "Scale") == 0 && atoi(value) > 1) {
				dir->size = -1; /* for screens of a larger scale: not used */
			}
		}
	}
	free(line);
	free(section);
	fclose(in);
	char *names[512];
	size_t name_count = directories != NULL ? split(directories, names, LENGTH(names)) : 0;
	theme->dirs = calloc(name_count + 1, sizeof(*theme->dirs));
	for (size_t n = 0; theme->dirs != NULL && n < name_count; n++) {
		for (size_t s = 0; s < section_count; s++) {
			if (strcmp(sections[s].section, names[n]) == 0 && sections[s].dir.size > 0) {
				struct icon_dir dir = sections[s].dir;
				dir.path = strdup(names[n]);
				if (dir.min == 0) {
					dir.min = dir.size;
				}
				if (dir.max == 0) {
					dir.max = dir.size;
				}
				theme->dirs[theme->dir_count++] = dir;
				break;
			}
		}
	}
	char *parents[16];
	size_t parent_count = inherits != NULL ? split(inherits, parents, LENGTH(parents)) : 0;
	theme->parents = calloc(parent_count + 1, sizeof(*theme->parents));
	for (size_t i = 0; theme->parents != NULL && i < parent_count; i++) {
		theme->parents[theme->parent_count++] = strdup(parents[i]);
	}
	for (size_t s = 0; s < section_count; s++) {
		free(sections[s].section);
	}
	free(sections);
	free(directories);
	free(inherits);
	theme->exists = true;
}

/* A theme, read the first time it is wanted. */
static struct theme *theme_get(const char *name) {
	for (size_t i = 0; i < theme_count; i++) {
		if (strcmp(themes[i].name, name) == 0) {
			return &themes[i];
		}
	}
	if (theme_count == LENGTH(themes)) {
		return NULL;
	}
	bases_load();
	struct theme *theme = &themes[theme_count++];
	*theme = (struct theme){.name = strdup(name)};
	for (size_t b = 0; b < base_count && !theme->exists; b++) {
		char *folder = bases[b] != NULL ? path_join(bases[b], name) : NULL;
		char *index = folder != NULL ? path_join(folder, "index.theme") : NULL;
		if (index != NULL) {
			theme_parse(theme, index);
		}
		free(index);
		free(folder);
	}
	return theme;
}

/* How far a directory's size is from the one wanted. */
static int distance(const struct icon_dir *dir, int size) {
	switch (dir->type) {
	case DIR_FIXED:
		return abs(dir->size - size);
	case DIR_SCALABLE:
		return size < dir->min ? dir->min - size : size > dir->max ? size - dir->max : 0;
	case DIR_THRESHOLD:
		return size < dir->size - dir->threshold ? dir->size - dir->threshold - size :
			size > dir->size + dir->threshold ? size - dir->size - dir->threshold : 0;
	}
	return 0;
}

/* The file for a name in one theme (not its parents) at a size, in a new
 * string, or NULL. The nearest directory that has it wins; a larger one
 * before a smaller at the same distance. */
static char *theme_file(struct theme *theme, const char *name, int size) {
	if (!theme->exists || theme->dir_count == 0) {
		return NULL;
	}
	char *best = NULL;
	int best_distance = 1 << 30, best_size = 0;
	for (size_t d = 0; d < theme->dir_count; d++) {
		const struct icon_dir *dir = &theme->dirs[d];
		int far = distance(dir, size);
		if (far > best_distance || (far == best_distance && dir->size <= best_size)) {
			continue;
		}
		for (size_t b = 0; b < base_count; b++) {
			for (int kind = 0; kind < 2; kind++) {
				char *file = NULL;
				if (bases[b] != NULL && asprintf(&file, "%s/%s/%s/%s.%s", bases[b], theme->name, dir->path,
						name, kind == 0 ? "svg" : "png") >= 0) {
					if (access(file, R_OK) == 0) {
						free(best);
						best = file;
						best_distance = far;
						best_size = dir->size;
						goto next_directory;
					}
					free(file);
				}
			}
		}
	next_directory:;
	}
	return best;
}

/* The file for a name from a theme or what it inherits, hicolor last. */
static char *lookup(const char *theme_start, const char *name, int size, int depth) {
	struct theme *theme = theme_get(theme_start);
	if (theme == NULL || depth > 6) {
		return NULL;
	}
	char *file = theme_file(theme, name, size);
	for (size_t p = 0; file == NULL && p < theme->parent_count; p++) {
		file = lookup(theme->parents[p], name, size, depth + 1);
	}
	return file;
}

char *icon_find(const char *name, int px) {
	if (theme_name == NULL) {
		return NULL;
	}
	char *file = lookup(theme_name, name, px, 0);
	if (file == NULL && strcmp(theme_name, "hicolor") != 0) {
		file = lookup("hicolor", name, px, 0);
	}
	return file;
}

/* --- What is known of names --------------------------------------------------------------- */

/* A file for a name and size is looked up once. */
static struct {
	char *name;
	int px;
	char *file;
} found[256];
static size_t found_count;

static const char *file_for(const char *name, int px) {
	for (size_t i = 0; i < found_count; i++) {
		if (found[i].px == px && strcmp(found[i].name, name) == 0) {
			return found[i].file;
		}
	}
	if (found_count == LENGTH(found)) {
		free(found[0].name);
		free(found[0].file);
		memmove(&found[0], &found[1], (LENGTH(found) - 1) * sizeof(found[0]));
		found_count--;
	}
	found[found_count].name = strdup(name);
	found[found_count].px = px;
	found[found_count].file = icon_find(name, px);
	return found[found_count++].file;
}

/* --- The pictures -------------------------------------------------------------------------- */

static struct slot {
	char *key;               /* file and size */
	struct image *image;
	bool pending;
	bool failed;
} slots[96];
static size_t slot_count;

static struct slot *slot_for(const char *file, int px, bool create) {
	char *key = NULL;
	if (asprintf(&key, "%s@%d", file, px) < 0) {
		return NULL;
	}
	for (size_t i = 0; i < slot_count; i++) {
		if (strcmp(slots[i].key, key) == 0) {
			free(key);
			return &slots[i];
		}
	}
	if (!create) {
		free(key);
		return NULL;
	}
	if (slot_count == LENGTH(slots)) {
		/* The oldest that is not being drawn goes. */
		size_t victim = 0;
		while (victim + 1 < slot_count && slots[victim].pending) {
			victim++;
		}
		free(slots[victim].key);
		image_free(slots[victim].image);
		memmove(&slots[victim], &slots[victim + 1], (slot_count - victim - 1) * sizeof(slots[0]));
		slot_count--;
	}
	slots[slot_count] = (struct slot){.key = key};
	return &slots[slot_count++];
}

static char *cache_dir(void) {
	if (test_cache != NULL) {
		return path_join(test_cache, "tw-files/icons");
	}
	const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
	char *base = cache != NULL && cache[0] == '/' ? strdup(cache) :
		home != NULL && home[0] != '\0' ? path_join(home, ".cache") : NULL;
	char *dir = base != NULL ? path_join(base, "tw-files/icons") : NULL;
	free(base);
	return dir;
}

enum { drawing_limit_ms = 30000 }; /* rsvg-convert, drawing one icon */

struct drawing {
	char *key;       /* of the slot it draws for */
	char *temporary;
	char *final;
};

static void drawn(enum proc_end end, const char *output, void *data) {
	struct drawing *drawing = data;
	bool ok = end == PROC_OK && rename(drawing->temporary, drawing->final) == 0;
	if (!ok) {
		unlink(drawing->temporary);
	}
	if (end != PROC_OK) {
		/* A picture of nothing, so that it is not tried again. */
		struct image *none = image_new(1, 1);
		if (none != NULL) {
			image_save(drawing->final, none, NULL, NULL, 0);
			image_free(none);
		}
	}
	/* Only the slot this drew is done; the slot may be gone by now. */
	for (size_t i = 0; i < slot_count; i++) {
		if (strcmp(slots[i].key, drawing->key) == 0) {
			slots[i].pending = false;
			/* Kept here too: the mark in the cache may not have been saved. */
			slots[i].failed = !ok;
			break;
		}
	}
	free(drawing->key);
	free(drawing->temporary);
	free(drawing->final);
	free(drawing);
	if (changed_callback != NULL) {
		changed_callback();
	}
}

/* The picture of a file at a size: from memory, from the cache of what was
 * drawn before, or by drawing it now in the background. */
static const struct image *picture(const char *file, int px) {
	struct slot *slot = slot_for(file, px, true);
	if (slot == NULL || slot->failed) {
		return NULL;
	}
	if (slot->image != NULL) {
		return slot->image;
	}
	size_t length = strlen(file);
	if (length > 4 && strcmp(file + length - 4, ".png") == 0) {
		struct image *whole = image_load(file);
		slot->image = whole != NULL ? image_fit(whole, px, px) : NULL;
		image_free(whole);
		slot->failed = slot->image == NULL;
		return slot->image;
	}
	/* An SVG: drawn once into the cache, by name of file and size. */
	char *dir = cache_dir();
	char hex[33];
	thumb_md5(slot->key, hex);
	char *cached = NULL;
	if (dir == NULL || asprintf(&cached, "%s/%s.png", dir, hex) < 0) {
		free(dir);
		slot->failed = true;
		return NULL;
	}
	struct stat cache_info, source_info;
	if (stat(cached, &cache_info) == 0 && stat(file, &source_info) == 0 &&
			cache_info.st_mtime >= source_info.st_mtime) {
		struct image *whole = image_load(cached);
		/* One clear pixel is the mark that it could not be drawn. */
		slot->image = whole != NULL && whole->width > 1 ? whole : NULL;
		if (slot->image == NULL) {
			image_free(whole);
			slot->failed = true;
		}
		free(dir);
		free(cached);
		return slot->image;
	}
	if (!slot->pending && proc_found("rsvg-convert") && file_make_path(dir, 0700)) {
		struct drawing *drawing = calloc(1, sizeof(*drawing));
		char size[16];
		snprintf(size, sizeof(size), "%d", px);
		if (drawing != NULL && asprintf(&drawing->temporary, "%s/.%s.%d.tmp", dir,
				hex, (int)getpid()) >= 0) { /* another window may be drawing it too */
			drawing->key = strdup(slot->key);
			drawing->final = strdup(cached);
			const char *argv[] = {"rsvg-convert", "-w", size, "-h", size, "-a", "-o", drawing->temporary,
				file, NULL};
			if (drawing->key != NULL && drawing->final != NULL && proc_run(argv, drawing_limit_ms, 0, drawn, drawing)) {
				slot->pending = true;
				drawing = NULL;
			}
		}
		if (drawing != NULL) {
			free(drawing->key);
			free(drawing->temporary);
			free(drawing->final);
			free(drawing);
			slot->failed = true;
		}
	} else if (!slot->pending && !proc_found("rsvg-convert")) {
		slot->failed = true; /* nothing draws SVGs here */
	}
	free(dir);
	free(cached);
	return NULL;
}

const struct image *icon_get(const char *const *names, size_t count, int px) {
	for (size_t i = 0; i < count; i++) {
		const char *file = file_for(names[i], px);
		if (file != NULL) {
			return picture(file, px);
		}
	}
	return NULL;
}

bool icons_busy(void) {
	for (size_t i = 0; i < slot_count; i++) {
		if (slots[i].pending) {
			return true;
		}
	}
	return false;
}

/* --- Starting ----------------------------------------------------------------------------- */

/* gtk-icon-theme-name from the GTK 3 settings, in a new string. */
static char *gtk_theme(void) {
	const char *config = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	char *base = config != NULL && config[0] == '/' ? strdup(config) :
		home != NULL && home[0] != '\0' ? path_join(home, ".config") : NULL;
	char *file = base != NULL ? path_join(base, "gtk-3.0/settings.ini") : NULL;
	free(base);
	FILE *in = file != NULL ? fopen(file, "r") : NULL;
	free(file);
	char *name = NULL, *line = NULL;
	size_t room = 0;
	while (in != NULL && getline(&line, &room, in) > 0) {
		if (strncmp(line, "gtk-icon-theme-name", 19) == 0) {
			char *value = strchr(line, '=');
			if (value != NULL) {
				value++;
				while (*value == ' ') {
					value++;
				}
				value[strcspn(value, "\r\n")] = '\0';
				free(name);
				name = strdup(value);
			}
		}
	}
	free(line);
	if (in != NULL) {
		fclose(in);
	}
	return name;
}

void icons_init(const char *name, const char *fallback, void (*changed)(void)) {
	changed_callback = changed;
	free(theme_name);
	theme_name = name != NULL ? strdup(name) : gtk_theme();
	if (theme_name == NULL || theme_name[0] == '\0') {
		free(theme_name);
		theme_name = strdup(fallback != NULL ? fallback : "hicolor");
	}
}

const char *icon_theme_name(void) {
	return theme_name;
}

void icons_close(void) {
	for (size_t i = 0; i < slot_count; i++) {
		free(slots[i].key);
		image_free(slots[i].image);
	}
	slot_count = 0;
	for (size_t i = 0; i < found_count; i++) {
		free(found[i].name);
		free(found[i].file);
	}
	found_count = 0;
	for (size_t i = 0; i < theme_count; i++) {
		theme_free(&themes[i]);
	}
	theme_count = 0;
	for (size_t i = 0; i < base_count; i++) {
		free(bases[i]);
		bases[i] = NULL;
	}
	base_count = 0;
	free(theme_name);
	theme_name = NULL;
}

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fs.h"
#include "image.h"
#include "trash.h"

bool entry_is_dir(const struct entry *entry) {
	return S_ISDIR(entry->mode);
}

int folder_count(const char *path, bool hidden) {
	DIR *dir = opendir(path);
	if (dir == NULL) {
		return -1;
	}
	int count = 0;
	for (struct dirent *item; (item = readdir(dir)) != NULL;) {
		if (strcmp(item->d_name, ".") != 0 && strcmp(item->d_name, "..") != 0 &&
				(hidden || item->d_name[0] != '.')) {
			count++;
		}
	}
	closedir(dir);
	return count;
}

static uint32_t new_id(void) {
	static uint32_t last;
	return ++last != 0 ? last : ++last;
}

struct names {
	struct names *next;
	size_t left;
	char bytes[];
};

static char *name_copy(struct folder *folder, const char *name) {
	size_t length = strlen(name) + 1;
	struct names *block = folder->names;
	if (!block || block->left < length) {
		size_t room = folder->count < 32 ? 512 : 4096;
		if (length > room) {
			room = length;
		}
		block = malloc(sizeof(*block) + room);
		if (!block) {
			return NULL;
		}
		*block = (struct names){folder->names, room};
		folder->names = block;
	}
	block->left -= length;
	return memcpy(block->bytes + block->left, name, length);
}

bool folder_read(struct folder *folder, const char *path, bool show_hidden) {
	*folder = (struct folder){0};
	DIR *dir = opendir(path);
	if (dir == NULL) {
		return false;
	}
	int fd = dirfd(dir);
	size_t room = 0;
	for (struct dirent *item; (item = readdir(dir)) != NULL;) {
		const char *name = item->d_name;
		if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
			continue;
		}
		bool hidden = name[0] == '.';
		if (hidden && !show_hidden) {
			folder->hidden++;
			continue;
		}
		if (folder->count == room) {
			size_t more = room == 0 ? 64 : room * 2;
			struct entry *grown = realloc(folder->entries, more * sizeof(*grown));
			if (grown == NULL) {
				break;
			}
			folder->entries = grown;
			room = more;
		}
		struct stat info;
		if (fstatat(fd, name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
			continue;
		}
		bool link = S_ISLNK(info.st_mode);
		struct stat target;
		if (link && fstatat(fd, name, &target, 0) == 0) {
			info = target; /* A broken link keeps its own metadata. */
		}
		char *copy = name_copy(folder, name);
		if (copy == NULL) {
			break;
		}
		folder->entries[folder->count++] = (struct entry){
			.name = copy,
			.mode = info.st_mode,
			.size = info.st_size,
			.mtime = info.st_mtime,
			.link = link,
			.hidden = hidden,
			.children = -1,
			.id = new_id(),
		};
	}
	closedir(dir);
	folder->path = strdup(path);
	if (folder->path == NULL) {
		folder_free(folder);
		errno = ENOMEM;
		return false;
	}
	return true;
}

void folder_free(struct folder *folder) {
	for (size_t i = 0; i < folder->count; i++) {
		if (!folder->names) {
			free(folder->entries[i].name);
		}
		free(folder->entries[i].original);
		free(folder->entries[i].trash);
		free(folder->entries[i].stored);
		image_free(folder->entries[i].thumb);
	}
	while (folder->names) {
		struct names *block = folder->names;
		folder->names = block->next;
		free(block);
	}
	free(folder->entries);
	free(folder->path);
	*folder = (struct folder){0};
}

bool folder_read_trash(struct folder *folder) {
	*folder = (struct folder){.trash = true};
	struct trashed *list;
	size_t count = trash_list(&list);
	folder->entries = calloc(count > 0 ? count : 1, sizeof(*folder->entries));
	folder->path = strdup(TRASH_PATH);
	if (folder->entries == NULL || folder->path == NULL) {
		trash_list_free(list, count);
		folder_free(folder);
		errno = ENOMEM;
		return false;
	}
	/* trash_list groups each drive's entries. Reuse its directory for
	 * metadata, even if an info file no longer has a matching file. */
	int files = -1;
	const char *root = NULL;
	for (size_t i = 0; i < count; i++) {
		struct entry *entry = &folder->entries[folder->count];
		if (root == NULL || strcmp(root, list[i].trash) != 0) {
			if (files >= 0) {
				close(files);
			}
			root = list[i].trash;
			char *dir = path_join(root, "files");
			files = dir ? open(dir, O_PATH | O_DIRECTORY | O_CLOEXEC) : -1;
			free(dir);
		}
		struct stat info;
		if (files < 0 || fstatat(files, list[i].name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
			continue;
		}
		struct tm when = {0};
		bool dated = strptime(list[i].deleted, "%Y-%m-%dT%H:%M:%S", &when) != NULL;
		when.tm_isdst = -1;
		*entry = (struct entry){
			.name = strdup(path_base(list[i].original)),
			.mode = info.st_mode,
			.size = info.st_size,
			.mtime = dated ? mktime(&when) : info.st_mtime,
			.link = S_ISLNK(info.st_mode),
			.hidden = false,
			.children = -1,
			.original = list[i].original,
			.trash = list[i].trash,
			.stored = list[i].name,
			.id = new_id(),
		};
		if (!entry->name) {
			continue;
		}
		list[i].original = list[i].trash = list[i].name = NULL;
		folder->count++;
	}
	if (files >= 0) {
		close(files);
	}
	trash_list_free(list, count);
	return true;
}

char *entry_path(const struct folder *folder, const struct entry *entry) {
	if (folder->trash && entry->trash != NULL && entry->stored != NULL) {
		char *files = path_join(entry->trash, "files");
		char *path = files != NULL ? path_join(files, entry->stored) : NULL;
		free(files);
		return path;
	}
	return path_join(folder->path, entry->name);
}

int entry_children(const struct folder *folder, struct entry *entry, bool show_hidden) {
	if (entry->children == -1) {
		char *path = entry_path(folder, entry);
		int count = path != NULL ? folder_count(path, show_hidden) : -1;
		free(path);
		entry->children = count < 0 ? -2 : count;
	}
	return entry->children;
}

long folder_find(const struct folder *folder, const char *name) {
	for (size_t i = 0; i < folder->count; i++) {
		if (strcmp(folder->entries[i].name, name) == 0) {
			return (long)i;
		}
	}
	return -1;
}

long folder_find_id(const struct folder *folder, uint32_t id) {
	for (size_t i = 0; id != 0 && i < folder->count; i++) {
		if (folder->entries[i].id == id) {
			return (long)i;
		}
	}
	return -1;
}

/* What an entry is known by from one reading of its folder to the next: its
 * name, and in the trash, where many things may have had one name, the name it
 * is stored under and the trash it is in. */
static int key_compare(const struct entry *a, const struct entry *b) {
	if (a->stored == NULL || b->stored == NULL) {
		return strcmp(a->name, b->name);
	}
	int order = strcmp(a->stored, b->stored);
	return order != 0 ? order : strcmp(a->trash, b->trash);
}

/* Temporary slots contain indices plus one. Only matching names need
 * the full comparison (including the trash they came from). */
static size_t key_slot(const struct folder *old, const size_t *slots, size_t mask,
		const struct entry *entry) {
	const char *name = entry->stored ? entry->stored : entry->name;
	size_t hash = 5381;
	for (; *name; name++) {
		hash = hash * 33 + (unsigned char)*name;
	}
	size_t slot = hash & mask;
	while (slots[slot] && key_compare(&old->entries[slots[slot] - 1], entry)) {
		slot = (slot + 1) & mask;
	}
	return slot;
}

void folder_merge(struct folder *next, struct folder *old) {
	if (!old->count || !next->count) {
		return;
	}
	size_t room = 8;
	while (room < old->count + old->count / 2 + 1) {
		room *= 2;
	}
	size_t *before = calloc(room, sizeof(*before));
	if (!before) {
		return;
	}
	for (size_t i = 0; i < old->count; i++) {
		before[key_slot(old, before, room - 1, &old->entries[i])] = i + 1;
	}
	for (size_t i = 0; i < next->count; i++) {
		struct entry *entry = &next->entries[i];
		size_t found = before[key_slot(old, before, room - 1, entry)];
		if (!found) {
			continue;
		}
		struct entry *was = &old->entries[found - 1];
		entry->id = was->id;
		entry->selected = was->selected;
		entry->banded = was->banded;
		if (was->mode != entry->mode || was->size != entry->size ||
				was->mtime != entry->mtime || was->link != entry->link) {
			continue;
		}
		entry->mime = was->mime;
		entry->icon_hint = was->icon_hint;
		entry->thumb = was->thumb;
		was->thumb = NULL;
		entry->thumb_state = was->thumb_state;
		entry->thumb_px = was->thumb_px;
		entry->prefetch_px = was->prefetch_px;
	}
	free(before);
}

/* --- Order ------------------------------------------------------------------- */

static const char *extension(const char *name) {
	const char *dot = strrchr(name, '.');
	return dot != NULL && dot != name ? dot + 1 : "";
}

static enum sort_column sort_by;
static bool sort_down;

static int entry_compare(const void *left, const void *right) {
	const struct entry *a = left, *b = right;
	bool dir_a = entry_is_dir(a), dir_b = entry_is_dir(b);
	if (dir_a != dir_b) {
		return dir_a ? -1 : 1; /* folders first, whichever way it is sorted */
	}
	int order = 0;
	switch (sort_by) {
	case SORT_NAME:
		break;
	case SORT_SIZE:
		/* A folder has no size to speak of: by name. */
		order = dir_a ? 0 : a->size < b->size ? -1 : a->size > b->size;
		break;
	case SORT_TYPE:
		order = dir_a ? 0 : name_compare(extension(a->name), extension(b->name));
		break;
	case SORT_MTIME:
		order = a->mtime < b->mtime ? -1 : a->mtime > b->mtime;
		break;
	}
	if (order == 0) {
		/* The name settles it, in the order asked for only when it is what
		 * is sorted by, so that equal sizes list A to Z either way. */
		order = name_compare(a->name, b->name);
		if (order == 0) {
			order = strcmp(a->name, b->name); /* "A" and "a": the same each time */
		}
		return sort_by == SORT_NAME && sort_down ? -order : order;
	}
	return sort_down ? -order : order;
}

void folder_sort(struct folder *folder, enum sort_column column, bool descending) {
	sort_by = column;
	sort_down = descending;
	if (folder->count > 1) {
		qsort(folder->entries, folder->count, sizeof(*folder->entries), entry_compare);
	}
}

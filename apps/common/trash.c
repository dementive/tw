#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "file.h"
#include "path.h"
#include "trash.h"

static const char *test_home;

void trash_test_home(const char *data_home) {
	test_home = data_home;
}

/* --- Paths in the info files --------------------------------------------------- */

static char *escape(const char *path, const char *prefix) {
	char *out = malloc(strlen(prefix) + strlen(path) * 3 + 1);
	if (out == NULL) {
		return NULL;
	}
	char *at = stpcpy(out, prefix);
	for (const unsigned char *c = (const unsigned char *)path; *c != '\0'; c++) {
		if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
				*c == '-' || *c == '_' || *c == '.' || *c == '~' || *c == '/') {
			*at++ = (char)*c;
		} else {
			at += sprintf(at, "%%%02X", *c);
		}
	}
	*at = '\0';
	return out;
}

char *trash_escape(const char *path) {
	return escape(path, "");
}

char *file_uri(const char *path) {
	return escape(path, "file://");
}

char *trash_unescape(const char *text) {
	char *out = malloc(strlen(text) + 1), *at = out;
	if (out == NULL) {
		return NULL;
	}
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
	return out;
}

/* --- Where the trash is ---------------------------------------------------------- */

static char *home_trash(void) {
	if (test_home != NULL) {
		return path_join(test_home, "Trash");
	}
	const char *data = getenv("XDG_DATA_HOME");
	if (data != NULL && data[0] == '/') {
		return path_join(data, "Trash");
	}
	const char *home = getenv("HOME");
	if (home == NULL || home[0] == '\0') {
		const struct passwd *user = getpwuid(getuid());
		home = user != NULL ? user->pw_dir : NULL;
	}
	if (home == NULL) {
		return NULL;
	}
	char *share = path_join(home, ".local/share");
	char *trash = share != NULL ? path_join(share, "Trash") : NULL;
	free(share);
	return trash;
}

char *trash_home(void) {
	return home_trash();
}

/* Makes <trash>/files and <trash>/info. */
static bool trash_prepare(const char *trash) {
	char *files = path_join(trash, "files"), *info = path_join(trash, "info");
	bool ok = files != NULL && info != NULL && file_make_path(files, 0700) && file_make_path(info, 0700);
	free(files);
	free(info);
	return ok;
}

/* Whether `path` is a folder of the user's own and not a link to one: on a
 * filesystem others write to, anyone can have made .Trash-<uid> first. */
static bool own_folder(const char *path) {
	struct stat info;
	return lstat(path, &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == getuid();
}

/* The same for a trash on a mounted filesystem and its two folders: emptying
 * one whose files/ is a link would empty the folder it points to. */
static bool own_trash(const char *trash) {
	char *files = path_join(trash, "files"), *info = path_join(trash, "info");
	bool ok = files != NULL && info != NULL && own_folder(trash) && own_folder(files) &&
		own_folder(info);
	free(files);
	free(info);
	return ok;
}

/* The highest folder above `path` on the filesystem `path` is on: where that
 * filesystem is mounted. */
static char *top_directory(const char *path) {
	struct stat first;
	char *current = strdup(path);
	if (current == NULL || stat(path, &first) != 0) {
		free(current);
		return NULL;
	}
	for (;;) {
		char *parent = path_parent(current);
		struct stat above;
		if (parent == NULL || strcmp(parent, current) == 0 || stat(parent, &above) != 0 ||
				above.st_dev != first.st_dev) {
			free(parent);
			return current;
		}
		free(current);
		current = parent;
	}
}

/* The device the nearest existing folder at or above `path` is on. */
static bool device_near(const char *path, dev_t *device) {
	char *probe = strdup(path);
	bool found = false;
	while (probe != NULL) {
		struct stat info;
		if (stat(probe, &info) == 0) {
			*device = info.st_dev;
			found = true;
			break;
		}
		char *up = path_parent(probe);
		bool top = up == NULL || strcmp(up, probe) == 0;
		free(probe);
		probe = top ? NULL : up;
		if (top) {
			free(up);
		}
	}
	free(probe);
	return found;
}

/*
 * The trash `path` (an absolute path to what is to be trashed) goes to, made
 * if it is not there yet; *topdir is where its filesystem is mounted, or NULL
 * for the home trash. NULL with errno if there is none it may use.
 */
static char *trash_for(const char *path, char **topdir) {
	*topdir = NULL;
	char *home = home_trash();
	if (home == NULL) {
		errno = ENOENT;
		return NULL;
	}
	dev_t home_device;
	char *parent = path_parent(path);
	struct stat file;
	bool on_home = parent != NULL && stat(parent, &file) == 0 && device_near(home, &home_device) &&
		file.st_dev == home_device;
	if (on_home) {
		free(parent);
		if (trash_prepare(home)) {
			return home;
		}
		free(home);
		return NULL;
	}
	free(home);
	/* From the folder it is in: the entry itself may be a link to anywhere. */
	char *top = parent != NULL ? top_directory(parent) : NULL;
	free(parent);
	if (top == NULL) {
		errno = ENOENT;
		return NULL;
	}
	char name[64];
	/* $topdir/.Trash/$uid, if the administrator made .Trash right: a folder,
	 * not a link, with the sticky bit. */
	char *shared = path_join(top, ".Trash");
	struct stat shared_info;
	if (shared != NULL && lstat(shared, &shared_info) == 0 && S_ISDIR(shared_info.st_mode) &&
			(shared_info.st_mode & S_ISVTX) != 0) {
		snprintf(name, sizeof(name), "%u", (unsigned)getuid());
		char *own = path_join(shared, name);
		if (own != NULL && file_make_path(own, 0700) && own_folder(own) && trash_prepare(own) &&
				own_trash(own)) {
			free(shared);
			*topdir = top;
			return own;
		}
		free(own);
	}
	free(shared);
	snprintf(name, sizeof(name), ".Trash-%u", (unsigned)getuid());
	char *own = path_join(top, name);
	if (own != NULL && file_make_path(own, 0700) && own_folder(own) && trash_prepare(own) &&
			own_trash(own)) {
		*topdir = top;
		return own;
	}
	free(own);
	free(top);
	errno = EXDEV; /* nowhere on that filesystem to put one */
	return NULL;
}

/* --- Putting something in --------------------------------------------------------- */

/* An absolute path to `path` that does not follow it if it is a link. */
static char *absolute(const char *path) {
	char *copy = strdup(path), *parent = NULL, *full = NULL;
	if (copy == NULL) {
		return NULL;
	}
	if (copy[0] != '/') {
		char cwd[PATH_MAX];
		if (getcwd(cwd, sizeof(cwd)) == NULL) {
			free(copy);
			return NULL;
		}
		full = path_join(cwd, copy);
		free(copy);
		copy = full;
		if (copy == NULL) {
			return NULL;
		}
	}
	parent = path_parent(copy);
	char *real = parent != NULL ? realpath(parent, NULL) : NULL;
	char *result = real != NULL ? path_join(real, path_base(copy)) : NULL;
	free(real);
	free(parent);
	free(copy);
	return result;
}

bool trash_put(const char *path, char **stored, char **where, time_t now) {
	*stored = NULL;
	if (where != NULL) {
		*where = NULL;
	}
	struct stat info;
	if (lstat(path, &info) != 0) {
		return false;
	}
	char *full = absolute(path);
	if (full == NULL) {
		return false;
	}
	if (strcmp(full, "/") == 0) {
		free(full);
		errno = EINVAL;
		return false;
	}
	char *top;
	char *trash = trash_for(full, &top);
	if (trash == NULL) {
		int saved = errno;
		free(full);
		errno = saved != 0 ? saved : EXDEV;
		return false;
	}
	/* What the info file says: absolute in the home trash, from the topdir
	 * in the others. */
	const char *recorded = full;
	if (top != NULL && strncmp(full, top, strlen(top)) == 0) {
		recorded = full + strlen(top) + (strcmp(top, "/") == 0 ? 0 : 1);
	}
	char *escaped = trash_escape(recorded);
	char stamp[32];
	struct tm local;
	localtime_r(&now, &local);
	strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &local);
	char *infos = path_join(trash, "info"), *files = path_join(trash, "files");
	char *name = NULL, *info_path = NULL, *file_path = NULL;
	bool ok = false;
	/* The name is taken by making its info file, which only one can: two
	 * programs trashing a "notes" at once cannot both get it. */
	const char *base = path_base(full);
	for (int n = 1; n < 10000 && infos != NULL && files != NULL; n++) {
		free(name);
		free(info_path);
		free(file_path);
		name = NULL;
		char number[16] = "";
		if (n > 1) {
			snprintf(number, sizeof(number), ".%d", n);
		}
		/* The info file's name is the longer of the two: where it would not fit,
		 * the file is kept under a shorter name, and the info says the whole. */
		if (asprintf(&name, "%.*s%s", path_fit(base, strlen(base),
				NAME_MAX - strlen(".trashinfo") - strlen(number)), base, number) < 0) {
			name = NULL;
		}
		char *suffixed = NULL;
		if (name == NULL || asprintf(&suffixed, "%s.trashinfo", name) < 0) {
			info_path = file_path = NULL;
			break;
		}
		info_path = path_join(infos, suffixed);
		free(suffixed);
		file_path = path_join(files, name);
		struct stat taken;
		if (info_path == NULL || file_path == NULL || lstat(file_path, &taken) == 0) {
			continue; /* a file of that name is there without its info */
		}
		int fd = open(info_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (fd < 0) {
			if (errno == EEXIST) {
				continue;
			}
			break;
		}
		char *text = NULL;
		int length = asprintf(&text, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", escaped, stamp);
		bool written = length > 0 && write(fd, text, (size_t)length) == length;
		free(text);
		close(fd);
		if (!written) {
			unlink(info_path);
			break;
		}
		if (rename(full, file_path) != 0) {
			int saved = errno;
			unlink(info_path);
			errno = saved;
			break;
		}
		ok = true;
		break;
	}
	if (ok) {
		*stored = name;
		name = NULL;
		if (where != NULL) {
			*where = trash;
			trash = NULL;
		}
	}
	int saved = errno;
	free(name);
	free(info_path);
	free(file_path);
	free(infos);
	free(files);
	free(escaped);
	free(trash);
	free(top);
	free(full);
	errno = saved;
	return ok;
}

/* --- Reading it --------------------------------------------------------------------- */

/* The name in files/ that an info file goes with, in a new string. NULL if it
 * is no info file, or its name is made up to lead out of files/: that of
 * "...trashinfo" would be the whole trash. */
static char *stored_name(const char *info_name) {
	size_t length = strlen(info_name);
	if (length <= 10 || strcmp(info_name + length - 10, ".trashinfo") != 0) {
		return NULL;
	}
	char *name = strndup(info_name, length - 10);
	if (name != NULL && (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)) {
		free(name);
		return NULL;
	}
	return name;
}

/* An info file, to read. The trash may be a drive's from anywhere: nothing
 * that is not a small file, which reading could wait for or never end. */
static FILE *info_open(const char *path) {
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	struct stat info;
	FILE *file = fd >= 0 && fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
		info.st_size <= 1 << 16 ? fdopen(fd, "r") : NULL;
	if (file == NULL && fd >= 0) {
		close(fd);
	}
	return file;
}

static void add_entry(struct trashed **list, size_t *count, size_t *room, const char *trash,
		const char *top, const char *name_with_suffix) {
	char *name = stored_name(name_with_suffix);
	if (name == NULL) {
		return;
	}
	char *info_dir = path_join(trash, "info");
	char *info_path = info_dir != NULL ? path_join(info_dir, name_with_suffix) : NULL;
	free(info_dir);
	FILE *file = info_path != NULL ? info_open(info_path) : NULL;
	free(info_path);
	if (file == NULL) {
		free(name);
		return;
	}
	char *path = NULL, *date = NULL, *line = NULL;
	size_t line_room = 0;
	while (getline(&line, &line_room, file) > 0) {
		line[strcspn(line, "\r\n")] = '\0';
		if (strncmp(line, "Path=", 5) == 0 && path == NULL) {
			path = trash_unescape(line + 5);
		} else if (strncmp(line, "DeletionDate=", 13) == 0 && date == NULL) {
			date = strdup(line + 13);
		}
	}
	free(line);
	fclose(file);
	if (path == NULL) {
		free(name);
		free(date);
		return;
	}
	char *original = path;
	if (path[0] != '/' && top != NULL) {
		original = path_join(top, path);
		free(path);
	}
	if (*count == *room) {
		size_t more = *room == 0 ? 16 : *room * 2;
		struct trashed *grown = realloc(*list, more * sizeof(**list));
		if (grown == NULL) {
			free(name);
			free(original);
			free(date);
			return;
		}
		*list = grown;
		*room = more;
	}
	(*list)[(*count)++] = (struct trashed){
		.name = name,
		.original = original,
		.deleted = date != NULL ? date : strdup(""),
		.trash = strdup(trash),
	};
}

static void read_trash(struct trashed **list, size_t *count, size_t *room, const char *trash,
		const char *top) {
	char *info = path_join(trash, "info");
	DIR *dir = info != NULL ? opendir(info) : NULL;
	free(info);
	for (struct dirent *item; dir != NULL && (item = readdir(dir)) != NULL;) {
		add_entry(list, count, room, trash, top, item->d_name);
	}
	if (dir != NULL) {
		closedir(dir);
	}
}

/* Whether `mount` is `folder` or under it: /devel is not under /dev. */
static bool under(const char *mount, const char *folder) {
	size_t length = strlen(folder);
	return strncmp(mount, folder, length) == 0 && (mount[length] == '/' || mount[length] == '\0');
}

/* The mount points, from /proc/self/mountinfo: the fifth field of each line,
 * with its octal escapes undone. $TW_MOUNTINFO names another file to read
 * instead, as tw's $TW_SYS names another /sys: the tests use an empty one, so
 * that emptying a trash there can never reach a trash on this machine's own
 * drives. */
static void each_mount(void (*each)(const char *mount, void *data), void *data) {
	const char *mounts = getenv("TW_MOUNTINFO");
	FILE *file = fopen(mounts != NULL && mounts[0] != '\0' ? mounts : "/proc/self/mountinfo", "r");
	char *line = NULL;
	size_t room = 0;
	while (file != NULL && getline(&line, &room, file) > 0) {
		char *at = line;
		for (int field = 0; field < 4 && at != NULL; field++) {
			at = strchr(at, ' ');
			at = at != NULL ? at + 1 : NULL;
		}
		if (at == NULL) {
			continue;
		}
		char *end = strchr(at, ' ');
		if (end == NULL) {
			continue;
		}
		*end = '\0';
		char mount[PATH_MAX];
		size_t out = 0;
		for (const char *c = at; *c != '\0' && out + 1 < sizeof(mount); c++) {
			if (c[0] == '\\' && c[1] >= '0' && c[1] <= '3' && c[2] != '\0' && c[3] != '\0') {
				mount[out++] = (char)((c[1] - '0') * 64 + (c[2] - '0') * 8 + (c[3] - '0'));
				c += 3;
			} else {
				mount[out++] = *c;
			}
		}
		mount[out] = '\0';
		if (!under(mount, "/proc") && !under(mount, "/sys") && !under(mount, "/dev") &&
				!under(mount, "/run/user")) {
			each(mount, data);
		}
	}
	free(line);
	if (file != NULL) {
		fclose(file);
	}
}

/* What is done to each trash there is: its folder, and the top of its
 * filesystem, NULL for the home one. */
struct visit {
	void (*each)(const char *trash, const char *top, void *data);
	void *data;
};

static void mount_trashes(const char *mount, void *data) {
	const struct visit *visit = data;
	char name[64];
	snprintf(name, sizeof(name), "%u", (unsigned)getuid());
	char *shared = path_join(mount, ".Trash"), *own = shared != NULL ? path_join(shared, name) : NULL;
	struct stat info;
	if (own != NULL && lstat(shared, &info) == 0 && S_ISDIR(info.st_mode) &&
			(info.st_mode & S_ISVTX) != 0 && own_trash(own)) {
		visit->each(own, mount, visit->data);
	}
	free(own);
	free(shared);
	snprintf(name, sizeof(name), ".Trash-%u", (unsigned)getuid());
	own = path_join(mount, name);
	if (own != NULL && own_trash(own)) {
		visit->each(own, mount, visit->data);
	}
	free(own);
}

/* The home trash, then those of the mounted filesystems. */
static void each_trash(void (*each)(const char *trash, const char *top, void *data), void *data) {
	char *home = home_trash();
	if (home != NULL) {
		each(home, NULL, data);
	}
	free(home);
	if (test_home == NULL) {
		struct visit visit = {each, data};
		each_mount(mount_trashes, &visit);
	}
}

struct listing {
	struct trashed **list;
	size_t count, room;
};

static void list_one(const char *trash, const char *top, void *data) {
	struct listing *listing = data;
	read_trash(listing->list, &listing->count, &listing->room, trash, top);
}

size_t trash_list(struct trashed **list) {
	*list = NULL;
	struct listing listing = {.list = list};
	each_trash(list_one, &listing);
	return listing.count;
}

void trash_list_free(struct trashed *list, size_t count) {
	for (size_t i = 0; i < count; i++) {
		free(list[i].name);
		free(list[i].original);
		free(list[i].deleted);
		free(list[i].trash);
	}
	free(list);
}

/* Whether a trash holds anything: the first info file with something to go
 * with it settles it. */
static void holds_any(const char *trash, const char *top, void *data) {
	bool *found = data;
	if (*found) {
		return;
	}
	char *info = path_join(trash, "info"), *files = path_join(trash, "files");
	DIR *dir = info != NULL && files != NULL ? opendir(info) : NULL;
	for (struct dirent *item; !*found && dir != NULL && (item = readdir(dir)) != NULL;) {
		char *name = stored_name(item->d_name);
		char *file = name != NULL ? path_join(files, name) : NULL;
		struct stat there;
		*found = file != NULL && lstat(file, &there) == 0;
		free(file);
		free(name);
	}
	if (dir != NULL) {
		closedir(dir);
	}
	free(info);
	free(files);
}

bool trash_has_entries(void) {
	bool found = false;
	each_trash(holds_any, &found);
	return found;
}

/* --- Taking something out ------------------------------------------------------------ */

static char *entry_file(const struct trashed *entry) {
	char *files = path_join(entry->trash, "files");
	char *path = files != NULL ? path_join(files, entry->name) : NULL;
	free(files);
	return path;
}

static char *entry_info(const struct trashed *entry) {
	char *infos = path_join(entry->trash, "info"), *name = NULL, *path = NULL;
	if (infos != NULL && asprintf(&name, "%s.trashinfo", entry->name) >= 0) {
		path = path_join(infos, name);
	}
	free(infos);
	free(name);
	return path;
}

bool trash_restore(const struct trashed *entry) {
	char *from = entry_file(entry), *info = entry_info(entry);
	bool ok = false;
	struct stat there;
	if (from == NULL || info == NULL) {
		errno = ENOMEM;
	} else if (lstat(entry->original, &there) == 0) {
		errno = EEXIST;
	} else {
		char *parent = path_parent(entry->original);
		if (parent != NULL && file_make_path(parent, 0755) &&
				file_rename(from, entry->original, false) == 0) {
			unlink(info);
			ok = true;
		}
		free(parent);
	}
	int saved = errno;
	free(from);
	free(info);
	errno = saved;
	return ok;
}

bool trash_delete(const struct trashed *entry) {
	char *file = entry_file(entry), *info = entry_info(entry);
	bool ok = file != NULL && info != NULL && file_remove_tree(file);
	if (ok) {
		unlink(info);
	}
	int saved = errno;
	free(file);
	free(info);
	errno = saved;
	return ok;
}

/* Whether the file an info file is about is still there, as far as can be
 * told. */
static bool still_there(const char *files, const char *info_name) {
	char *name = stored_name(info_name);
	if (name == NULL) {
		return false;
	}
	char *file = path_join(files, name);
	struct stat there;
	bool is = file == NULL || lstat(file, &there) == 0 || errno != ENOENT;
	free(file);
	free(name);
	return is;
}

/* Removes what is in `directory`. In a trash's info/, `files` is its files/:
 * the info of what could not be removed stays, so that it is still listed. */
static size_t empty_directory(const char *directory, const char *files) {
	DIR *dir = opendir(directory);
	size_t gone = 0;
	for (struct dirent *item; dir != NULL && (item = readdir(dir)) != NULL;) {
		if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0 ||
				(files != NULL && still_there(files, item->d_name))) {
			continue;
		}
		char *path = path_join(directory, item->d_name);
		/* An info file by itself first: that of what is gone goes too when a
		 * removal is stopped. */
		if (path != NULL && ((files != NULL && unlink(path) == 0) || file_remove_tree(path))) {
			gone++;
		}
		free(path);
	}
	if (dir != NULL) {
		closedir(dir);
	}
	return gone;
}

static void empty_trash(const char *trash, size_t *gone) {
	char *files = path_join(trash, "files"), *infos = path_join(trash, "info");
	char *sizes = path_join(trash, "directorysizes");
	if (files != NULL) {
		*gone += empty_directory(files, NULL);
	}
	if (files != NULL && infos != NULL) {
		empty_directory(infos, files);
	}
	if (sizes != NULL) {
		unlink(sizes); /* a cache of what is no longer there */
	}
	free(files);
	free(infos);
	free(sizes);
}

static void mount_empty(const char *mount, void *data) {
	size_t *gone = data;
	char name[64];
	snprintf(name, sizeof(name), "%u", (unsigned)getuid());
	char *shared = path_join(mount, ".Trash"), *own = shared != NULL ? path_join(shared, name) : NULL;
	struct stat info;
	if (own != NULL && lstat(shared, &info) == 0 && S_ISDIR(info.st_mode) &&
			(info.st_mode & S_ISVTX) != 0 && own_trash(own)) {
		empty_trash(own, gone);
	}
	free(own);
	free(shared);
	snprintf(name, sizeof(name), ".Trash-%u", (unsigned)getuid());
	own = path_join(mount, name);
	if (own != NULL && own_trash(own)) {
		empty_trash(own, gone);
	}
	free(own);
}

size_t trash_empty(void) {
	size_t gone = 0;
	char *home = home_trash();
	if (home != NULL) {
		empty_trash(home, &gone);
	}
	free(home);
	if (test_home == NULL) {
		each_mount(mount_empty, &gone);
	}
	return gone;
}

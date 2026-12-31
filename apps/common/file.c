#define _GNU_SOURCE
#include "file.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

bool file_home_path(char *path, size_t size, const char *variable, const char *fallback, const char *name) {
	const char *dir = getenv(variable);
	int length = dir != NULL && *dir ? snprintf(path, size, "%s/%s", dir, name) :
		snprintf(path, size, "%s/%s/%s", getenv("HOME") ?: "", fallback, name);
	return length > 0 && (size_t)length < size;
}

char *file_read(const char *path) {
	FILE *file = fopen(path, "re");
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

bool file_make_path(const char *path, mode_t mode) {
	char *copy = strdup(path);
	if (copy == NULL) {
		return false;
	}
	bool ok = true;
	for (char *at = copy + 1; ok; at++) {
		char saved = *at;
		if (saved == '/' || saved == '\0') {
			*at = '\0';
			if (mkdir(copy, mode) != 0 && errno != EEXIST) {
				ok = false;
			}
			*at = saved;
		}
		if (saved == '\0') {
			break;
		}
	}
	free(copy);
	if (ok) {
		struct stat info;
		ok = stat(path, &info) == 0 && S_ISDIR(info.st_mode);
	}
	return ok;
}

static const volatile sig_atomic_t *remove_stop;

void file_remove_stop(const volatile sig_atomic_t *stop) {
	remove_stop = stop;
}

/* Removes `name` in `folder`, and all in it. By descriptors and not by paths:
 * a folder of the tree that somebody exchanges for a link meanwhile leads
 * nowhere else. Another drive (`device` is the tree's) is not entered. */
static bool remove_in(int folder, const char *name, dev_t device) {
	struct stat info;
	if (remove_stop != NULL && *remove_stop) {
		errno = ECANCELED;
		return false;
	}
	if (fstatat(folder, name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
		return errno == ENOENT;
	}
	if (!S_ISDIR(info.st_mode)) {
		return unlinkat(folder, name, 0) == 0;
	}
	if (info.st_dev == device) {
		const int how = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
		int fd = openat(folder, name, how);
		if (fd < 0 && errno == EACCES && fchmodat(folder, name, 0700, AT_SYMLINK_NOFOLLOW) == 0) {
			fd = openat(folder, name, how);
		}
		if (fd < 0) {
			return false;
		}
		/* One that may not be written to, as a Go module cache has them. */
		if ((info.st_mode & 0700) != 0700) {
			fchmod(fd, 0700);
		}
		DIR *dir = fdopendir(fd);
		if (dir == NULL) {
			close(fd);
			return false;
		}
		/* Again until a pass finds nothing: what is removed while a folder is
		 * read may have it leave out others. */
		bool ok = true, found = true;
		while (ok && found) {
			found = false;
			rewinddir(dir);
			struct dirent *item;
			while (ok && (errno = 0, item = readdir(dir)) != NULL) {
				if (strcmp(item->d_name, ".") != 0 && strcmp(item->d_name, "..") != 0) {
					found = true;
					ok = remove_in(fd, item->d_name, device);
				}
			}
			ok = ok && errno == 0;
		}
		int error = errno;
		closedir(dir);
		errno = error;
		if (!ok) {
			return false;
		}
	}
	return unlinkat(folder, name, AT_REMOVEDIR) == 0;
}

char *file_new_dated(const char *folder, const char *pattern, const char *extension) {
	char name[256];
	time_t now = time(NULL);
	struct tm local;
	if (localtime_r(&now, &local) == NULL || strftime(name, sizeof(name), pattern, &local) == 0) {
		return NULL;
	}
	for (int i = 1; i < 1000; i++) {
		char suffix[16] = "", *path;
		if (i > 1) {
			snprintf(suffix, sizeof(suffix), "-%d", i);
		}
		if (asprintf(&path, "%s/%s%s%s", folder, name, suffix, extension) < 0) {
			return NULL;
		}
		int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (fd >= 0) {
			close(fd);
			return path;
		}
		int why = errno;
		free(path);
		errno = why;
		if (why != EEXIST) {
			return NULL;
		}
	}
	return NULL;
}

bool file_remove_tree(const char *path) {
	struct stat info;
	if (lstat(path, &info) != 0) {
		return errno == ENOENT;
	}
	return remove_in(AT_FDCWD, path, info.st_dev);
}

int file_rename(const char *from, const char *to, bool replacing) {
	int renamed = renameat2(AT_FDCWD, from, AT_FDCWD, to, replacing ? 0 : RENAME_NOREPLACE);
	if (renamed != 0 && !replacing && (errno == EINVAL || errno == ENOSYS)) {
		/* A filesystem that has no such flag: looked at first. */
		struct stat info;
		if (lstat(to, &info) == 0) {
			errno = EEXIST;
			return -1;
		}
		renamed = rename(from, to);
	}
	return renamed;
}

bool file_same_entry(const char *a, const char *b) {
	struct stat x, y;
	/* With more than one link they may be two names of one file. */
	return lstat(a, &x) == 0 && lstat(b, &y) == 0 && x.st_dev == y.st_dev &&
		x.st_ino == y.st_ino && (S_ISDIR(x.st_mode) || x.st_nlink == 1);
}

/* The folder a path is in, in a new string. */
static char *folder_of(const char *path) {
	const char *slash = strrchr(path, '/');
	return slash == NULL ? strdup(".") : slash == path ? strdup("/") :
		strndup(path, (size_t)(slash - path));
}

/* The file `path` names once its links are followed, whether or not it is
 * there, in a new string. */
static char *followed(const char *path) {
	char *at = strdup(path);
	for (int links = 0; at != NULL; links++) {
		char to[PATH_MAX];
		ssize_t length = readlink(at, to, sizeof(to) - 1);
		if (length < 0) {
			if (errno == EINVAL || errno == ENOENT) {
				return at; /* not a link, or nothing yet */
			}
			break;
		}
		to[length] = '\0';
		char *folder = folder_of(at), *next = NULL;
		if (links == 40) {
			errno = ELOOP;
		} else if (to[0] == '/') {
			next = strdup(to);
		} else if (folder != NULL && asprintf(&next, "%s/%s", folder, to) < 0) {
			next = NULL;
		}
		free(folder);
		free(at);
		at = next;
	}
	free(at);
	return NULL;
}

static void file_write_free(struct file_write *file) {
	free(file->target);
	free(file->temporary);
	*file = (struct file_write){0};
}

bool file_write_open(struct file_write *file, const char *path, mode_t mode) {
	*file = (struct file_write){.target = followed(path)};
	if (file->target == NULL) {
		return false;
	}
	struct stat old;
	bool there = stat(file->target, &old) == 0;
	if (!there && errno != ENOENT) {
		goto failed;
	}
	if (there && !S_ISREG(old.st_mode)) {
		errno = S_ISDIR(old.st_mode) ? EISDIR : EINVAL;
		goto failed;
	}
	char *folder = folder_of(file->target);
	if (folder == NULL || (!there && !file_make_path(folder, 0700))) {
		free(folder);
		goto failed;
	}
	/* A short name of its own: the file's may be as long as a name can be. */
	int fd = -1;
	static unsigned int made;
	for (int tries = 0; fd < 0 && tries < 100; tries++) {
		free(file->temporary);
		if (asprintf(&file->temporary, "%s/.tw-new-%ld-%u", folder, (long)getpid(),
				made++) < 0) {
			file->temporary = NULL;
			break;
		}
		fd = open(file->temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
			there ? 0600 : mode);
		if (fd < 0 && errno != EEXIST) {
			break;
		}
	}
	free(folder);
	if (fd < 0) {
		goto failed;
	}
	if (there) {
		mode_t keep = old.st_mode & 07777;
		if (fchown(fd, old.st_uid, old.st_gid) != 0) {
			/* Not this user's to give: the new file is theirs, in the group
			 * it was in if they are too, and runs as nobody else. */
			keep &= 0777;
			if (fchown(fd, (uid_t)-1, old.st_gid) != 0) {
				/* nor is the group */
			}
		}
		fchmod(fd, keep);
	}
	file->stream = fdopen(fd, "w");
	if (file->stream == NULL) {
		close(fd);
		unlink(file->temporary);
		goto failed;
	}
	return true;
failed:;
	int error = errno;
	file_write_free(file);
	errno = error;
	return false;
}

bool file_write_close(struct file_write *file) {
	errno = EIO; /* for a failure that left no reason */
	bool ok = !ferror(file->stream) && fflush(file->stream) == 0 &&
		fsync(fileno(file->stream)) == 0;
	int error = errno;
	if (fclose(file->stream) != 0 && ok) {
		ok = false;
		error = errno;
	}
	if (ok && rename(file->temporary, file->target) != 0) {
		ok = false;
		error = errno;
	}
	if (!ok) {
		unlink(file->temporary);
	}
	file_write_free(file);
	errno = error;
	return ok;
}

void file_write_drop(struct file_write *file) {
	int error = errno;
	fclose(file->stream);
	unlink(file->temporary);
	file_write_free(file);
	errno = error;
}

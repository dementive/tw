#define _GNU_SOURCE
#include "file.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

/* A folder that could not be read was made readable: another pass over the tree
 * takes what is in it. */
static bool opened_up;
static int remove_error;

static int remove_one(const char *path, const struct stat *info, int flag, struct FTW *ftw) {
	bool folder = flag == FTW_D || flag == FTW_DP || flag == FTW_DNR;
	if ((folder ? rmdir(path) : unlink(path)) == 0) {
		return 0;
	}
	if ((errno == EACCES || errno == EPERM) && ftw->level > 0) {
		/* In a folder of the tree that may not be written to, as a Go module
		 * cache has them. Never the one the tree itself is in. */
		char *parent = strndup(path, (size_t)ftw->base - 1);
		bool made = parent != NULL && chmod(parent, 0700) == 0;
		free(parent);
		if (made && (folder ? rmdir(path) : unlink(path)) == 0) {
			return 0;
		}
	}
	remove_error = errno;
	if (flag == FTW_DNR && errno == ENOTEMPTY && chmod(path, 0700) == 0) {
		opened_up = true;
		return 0;
	}
	/* One that still holds what the next pass will take. */
	return remove_error == ENOTEMPTY && opened_up ? 0 : -1;
}

bool file_remove_tree(const char *path) {
	struct stat info;
	if (lstat(path, &info) != 0) {
		return errno == ENOENT;
	}
	if (!S_ISDIR(info.st_mode)) {
		return unlink(path) == 0;
	}
	chmod(path, 0700);
	for (int pass = 0; pass < 64; pass++) {
		opened_up = false;
		remove_error = 0;
		int result = nftw(path, remove_one, 32, FTW_DEPTH | FTW_PHYS | FTW_MOUNT);
		if (!opened_up) {
			if (result != 0 && remove_error != 0) {
				errno = remove_error;
			}
			return result == 0;
		}
	}
	errno = remove_error;
	return false;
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
		if (fchown(fd, old.st_uid, old.st_gid) != 0) {
			/* not this user's to give: the new file is theirs */
		}
		fchmod(fd, old.st_mode & 07777);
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

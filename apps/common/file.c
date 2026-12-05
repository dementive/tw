#define _GNU_SOURCE
#include "file.h"

#include <errno.h>
#include <ftw.h>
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

static int remove_one(const char *path, const struct stat *info, int flag, struct FTW *ftw) {
	if (flag == FTW_DP || flag == FTW_D) {
		chmod(path, 0700);
		return rmdir(path);
	}
	return unlink(path);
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
	return nftw(path, remove_one, 32, FTW_DEPTH | FTW_PHYS | FTW_MOUNT) == 0;
}

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "file.h"
#include "path.h"
#include "save.h"

/* The user's pictures folder, in a new string: the one named in
 * user-dirs.dirs, else ~/Pictures. NULL without a home. */
static char *pictures_folder(void) {
	const char *home = getenv("HOME"), *config = getenv("XDG_CONFIG_HOME");
	if (home == NULL || home[0] != '/') {
		return NULL;
	}
	char *base = config != NULL && config[0] == '/' ? strdup(config) : path_join(home, ".config");
	char *list = base != NULL ? path_join(base, "user-dirs.dirs") : NULL;
	FILE *in = list != NULL ? fopen(list, "re") : NULL;
	char *folder = NULL, *line = NULL;
	size_t room = 0;
	while (in != NULL && folder == NULL && getline(&line, &room, in) > 0) {
		folder = path_user_dir(line, "XDG_PICTURES_DIR", home);
	}
	if (in != NULL) {
		fclose(in);
	}
	free(line);
	free(list);
	free(base);
	return folder != NULL ? folder : path_join(home, "Pictures");
}

/* A new file for the picture, named after the time; its path in a new string.
 * It is made here, empty, so that no other can take the name. */
static char *file_new(const char *folder, const char *ending) {
	char name[256];
	time_t now = time(NULL);
	struct tm local;
	if (localtime_r(&now, &local) == NULL ||
			strftime(name, sizeof(name), file_name, &local) == 0) {
		return NULL;
	}
	for (int i = 1; i < 1000; i++) {
		char suffix[16] = "", *path;
		if (i > 1) {
			snprintf(suffix, sizeof(suffix), "-%d", i);
		}
		if (asprintf(&path, "%s/%s%s%s", folder, name, suffix, ending) < 0) {
			return NULL;
		}
		int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (fd >= 0) {
			close(fd);
			return path;
		}
		free(path);
		if (errno != EEXIST) {
			return NULL;
		}
	}
	return NULL;
}

char *save_picture(const unsigned char *bytes, size_t size, const char *ending) {
	char *folder = pictures_folder();
	char *path = folder != NULL && file_make_path(folder, 0755) ? file_new(folder, ending) : NULL;
	struct file_write file;
	bool ok = false;
	if (path != NULL) {
		if (file_write_open(&file, path, 0644)) {
			fwrite(bytes, 1, size, file.stream);
			ok = file_write_close(&file);
		}
		if (!ok) {
			int why = errno;
			unlink(path);
			errno = why;
		}
	}
	if (!ok) {
		fprintf(stderr, "tw-shot: cannot save it in %s: %s\n",
			folder != NULL ? folder : "the pictures folder", strerror(errno));
		free(path);
		path = NULL;
	}
	free(folder);
	return path;
}

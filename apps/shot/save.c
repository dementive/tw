#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "config.h"
#include "file.h"
#include "path.h"
#include "save.h"

char *save_picture(const unsigned char *bytes, size_t size, const char *ending) {
	char *folder = path_user_folder("XDG_PICTURES_DIR", "Pictures");
	char *path = folder != NULL && file_make_path(folder, 0755) ? file_new_dated(folder, file_name, ending) : NULL;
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

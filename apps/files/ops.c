#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "file.h"
#include "fs.h"
#include "ops.h"
#include "trash.h"

/* --- Steps -------------------------------------------------------------------- */

struct step step_make(enum step_kind kind, const char *a, const char *b, const char *c) {
	return (struct step){
		.kind = kind,
		.a = a != NULL ? strdup(a) : NULL,
		.b = b != NULL ? strdup(b) : NULL,
		.c = c != NULL ? strdup(c) : NULL,
	};
}

void steps_free(struct step *steps, size_t count) {
	if (steps == NULL) {
		return;
	}
	for (size_t i = 0; i < count; i++) {
		free(steps[i].a);
		free(steps[i].b);
		free(steps[i].c);
	}
	free(steps);
}

char *name_unique(const char *folder, const char *name, bool link) {
	/* "photo.tar.gz" is "photo (copy 1).tar.gz": the extensions stay together.
	 * A link's name, and one with no end of that kind, is added to as a whole. */
	size_t length = strlen(name), stem = length;
	const char *dot = link ? NULL : strchr(name + (name[0] == '.' ? 1 : 0), '.');
	if (dot != NULL && strlen(dot) <= NAME_MAX / 2) {
		stem = (size_t)(dot - name);
	}
	for (int n = 1; n < 10000; n++) {
		char before[32] = "", after[32] = "";
		if (!link) {
			snprintf(after, sizeof(after), " (copy %d)", n);
		} else if (n == 1) {
			snprintf(before, sizeof(before), "link to ");
		} else {
			snprintf(before, sizeof(before), "link %d to ", n);
		}
		/* The name gives way where the two would not fit. */
		size_t added = strlen(before) + strlen(after) + (length - stem);
		char *candidate = NULL;
		if (asprintf(&candidate, "%s%.*s%s%s", before, path_fit(name, stem, NAME_MAX - added), name,
				after, name + stem) < 0) {
			return NULL;
		}
		char *path = path_join(folder, candidate);
		struct stat info;
		bool taken = path != NULL && lstat(path, &info) == 0;
		free(path);
		if (!taken) {
			return candidate;
		}
		free(candidate);
	}
	return NULL;
}

/* --- The child ------------------------------------------------------------------ */

static int to_parent = -1, from_parent = -1;
static volatile sig_atomic_t stopped;
static bool replace_all, skip_all;
static long long copied, total;
static long long last_report;
static struct step *done_steps;
static size_t done_count;

static void on_term(int signal) {
	(void)signal;
	stopped = 1;
}

static long long clock_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* A line to the window. Fields are escaped so that no name can break it. */
static void tell(char tag, const char *first, const char *second, const char *third) {
	char *a = first != NULL ? trash_escape(first) : strdup("");
	char *b = second != NULL ? trash_escape(second) : strdup("");
	char *c = third != NULL ? trash_escape(third) : strdup("");
	char *line = NULL;
	int length = asprintf(&line, "%c %s %s %s\n", tag, a, b, c);
	if (length > 0 && write(to_parent, line, (size_t)length) < 0) {
		stopped = 1; /* the window is gone */
	}
	free(line);
	free(a);
	free(b);
	free(c);
}

static void report(const char *what, bool force) {
	long long now = clock_ms();
	if (!force && now - last_report < 100) {
		return;
	}
	last_report = now;
	char numbers[64];
	snprintf(numbers, sizeof(numbers), "%lld %lld", copied, total);
	tell('P', numbers, what, NULL);
}

static void did(enum step_kind kind, const char *a, const char *b, const char *c) {
	struct step *grown = realloc(done_steps, (done_count + 1) * sizeof(*grown));
	if (grown != NULL) {
		done_steps = grown;
		done_steps[done_count++] = step_make(kind, a, b, c);
	}
	char kind_text[8];
	snprintf(kind_text, sizeof(kind_text), "%d", (int)kind);
	char *both = NULL;
	if (asprintf(&both, "%s %s", kind_text, a != NULL ? a : "") >= 0) {
		tell('S', both, b, c);
		free(both);
	}
}

static void failed(const char *what, int error) {
	tell('E', what, strerror(error), NULL);
}

/*
 * What a move that is a copy and a delete has copied, in the order it was
 * done, a folder after what is in it. That, and only that, is deleted
 * afterwards: what was skipped stays, and so does what came or was written to
 * meanwhile, as a file still being downloaded is, which the copy lacks.
 */
struct taken {
	char *path;
	mode_t mode;
	off_t size;
	struct timespec modified; /* as they were before it was read */
};
static struct taken *taken;
static size_t taken_count, taken_room;
static bool taking;  /* a move is copying */
static bool skipped; /* ...and something of it was left out */

static void take(const char *path, const struct stat *info) {
	if (!taking) {
		return;
	}
	if (taken_count == taken_room) {
		size_t more = taken_room == 0 ? 64 : taken_room * 2;
		struct taken *grown = realloc(taken, more * sizeof(*grown));
		if (grown == NULL) {
			return; /* not remembered, so it stays */
		}
		taken = grown;
		taken_room = more;
	}
	char *copy = strdup(path);
	if (copy != NULL) {
		taken[taken_count++] = (struct taken){copy, info->st_mode, info->st_size, info->st_mtim};
	}
}

static void taken_clear(void) {
	for (size_t i = 0; i < taken_count; i++) {
		free(taken[i].path);
	}
	free(taken);
	taken = NULL;
	taken_count = taken_room = 0;
}

/* Deletes what was taken. True if all that was to be moved is gone. */
static bool taken_remove(void) {
	bool all = !skipped, told = skipped;
	for (size_t i = 0; i < taken_count; i++) {
		const struct taken *at = &taken[i];
		struct stat now;
		if (lstat(at->path, &now) != 0) {
			if (errno != ENOENT) {
				failed(at->path, errno);
				all = false;
			}
			continue;
		}
		bool folder = S_ISDIR(at->mode);
		if ((now.st_mode & S_IFMT) != (at->mode & S_IFMT) || (!folder && (now.st_size != at->size ||
				now.st_mtim.tv_sec != at->modified.tv_sec || now.st_mtim.tv_nsec != at->modified.tv_nsec))) {
			tell('E', at->path, "It changed while it was being copied. The original is kept, beside the copy.", NULL);
			told = true;
			all = false;
			continue;
		}
		int gone = folder ? rmdir(at->path) : unlink(at->path);
		if (gone != 0 && (errno == EACCES || errno == EPERM) && i + 1 < taken_count) {
			/* In a folder of the tree that may not be written to. Not for the
			 * last, which is the tree itself: what it is in is not of it. */
			char *parent = path_parent(at->path);
			if (parent != NULL && chmod(parent, 0700) == 0) {
				gone = folder ? rmdir(at->path) : unlink(at->path);
			}
			free(parent);
		}
		if (gone == 0) {
			continue;
		}
		all = false;
		if (!folder || (errno != ENOTEMPTY && errno != EEXIST)) {
			failed(at->path, errno);
			continue;
		}
		chmod(at->path, at->mode & 07777); /* it stays, as it was */
		if (!told) {
			tell('E', at->path, "Something was put in it while it was being copied. That is kept here.", NULL);
			told = true;
		}
	}
	return all;
}

/* Whether `path`, or a folder it is in, is `folder`: by what they are and not
 * what they are called, so that a link on the way hides nothing. The path
 * itself need not be there. */
static bool inside(const char *path, const struct stat *folder) {
	struct stat info;
	if (lstat(path, &info) == 0 && info.st_dev == folder->st_dev && info.st_ino == folder->st_ino) {
		return true;
	}
	char *parent = path_parent(path);
	char *at = parent != NULL ? realpath(parent, NULL) : NULL;
	free(parent);
	bool found = false;
	while (at != NULL && !found) {
		found = stat(at, &info) == 0 && info.st_dev == folder->st_dev && info.st_ino == folder->st_ino;
		char *up = strcmp(at, "/") != 0 ? path_parent(at) : NULL;
		free(at);
		at = up;
	}
	free(at);
	return found;
}

/* How many bytes a tree holds, for the progress bar. */
static long long tree_size(const char *path) {
	struct stat info;
	if (lstat(path, &info) != 0) {
		return 0;
	}
	if (!S_ISDIR(info.st_mode)) {
		return S_ISREG(info.st_mode) ? info.st_size : 0;
	}
	long long sum = 0;
	DIR *dir = opendir(path);
	for (struct dirent *item; dir != NULL && (item = readdir(dir)) != NULL;) {
		if (strcmp(item->d_name, ".") != 0 && strcmp(item->d_name, "..") != 0) {
			char *child = path_join(path, item->d_name);
			sum += child != NULL ? tree_size(child) : 0;
			free(child);
		}
	}
	if (dir != NULL) {
		closedir(dir);
	}
	return sum;
}

/* What to do about a name that is taken. 0: go ahead; 1: leave this one;
 * -1: stop. *target may be changed to another name. */
static int resolve(const char *source, char **target, bool folder, bool *replacing) {
	*replacing = false;
	struct stat info;
	if (lstat(*target, &info) != 0) {
		return 0;
	}
	if (skip_all) {
		return 1;
	}
	if (!replace_all) {
		/* One folder is merged into another; anything else is replaced. */
		tell('C', source, *target, folder && S_ISDIR(info.st_mode) ? "1" : "0");
		char line[32] = "";
		size_t used = 0;
		while (used + 1 < sizeof(line)) {
			char c;
			ssize_t got = read(from_parent, &c, 1);
			if (got <= 0) {
				return -1;
			}
			if (c == '\n') {
				break;
			}
			line[used++] = c;
		}
		line[used] = '\0';
		switch ((enum answer)atoi(line)) {
		case ANSWER_REPLACE:
			break;
		case ANSWER_REPLACE_ALL:
			replace_all = true;
			break;
		case ANSWER_SKIP:
			return 1;
		case ANSWER_SKIP_ALL:
			skip_all = true;
			return 1;
		case ANSWER_KEEP_BOTH: {
			char *folder_path = path_parent(*target);
			char *fresh = folder_path != NULL ? name_unique(folder_path, path_base(*target), false) : NULL;
			char *full = fresh != NULL ? path_join(folder_path, fresh) : NULL;
			free(folder_path);
			free(fresh);
			if (full == NULL) {
				return -1;
			}
			free(*target);
			*target = full;
			return 0;
		}
		case ANSWER_CANCEL:
			return -1;
		}
	}
	*replacing = true;
	return 0;
}

/* Copies the bytes of one file, through a temporary name beside it that is
 * renamed over the target at the end, so that a copy that stops half way
 * leaves nothing and a replaced file is replaced only by a whole one. */
static bool copy_file(const char *source, const char *target, bool replacing) {
	/* Not blocking: what was a file when it was looked at may be a pipe by
	 * now, and opening that would wait for ever. */
	int in = open(source, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	struct stat opened;
	if (in >= 0 && (fstat(in, &opened) != 0 || !S_ISREG(opened.st_mode))) {
		close(in);
		in = -1;
		errno = EINVAL;
	}
	if (in < 0) {
		failed(source, errno);
		return false;
	}
	/* A short name of its own: the target's may be as long as a name may be. */
	static unsigned copies;
	char partial[48];
	snprintf(partial, sizeof(partial), ".tw-partial-%d-%u", (int)getpid(), copies++);
	char *folder = path_parent(target);
	char *temporary = folder != NULL ? path_join(folder, partial) : NULL;
	free(folder);
	if (temporary == NULL) {
		close(in);
		return false;
	}
	int out = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (out < 0) {
		failed(target, errno);
		close(in);
		free(temporary);
		return false;
	}
	bool ok = true;
	/* Where the filesystem can share the blocks, it does: no bytes move. */
	if (ioctl(out, FICLONE, in) == 0) {
		copied += opened.st_size;
	} else {
		/* To its end, and not to the size it had: it may be growing, and some
		 * files (/proc, some network drives) say 0 and hold something. */
		static char buffer[1 << 16];
		bool ranged = true;
		while (ok && !stopped) {
			ssize_t got = 0;
			if (ranged) {
				got = copy_file_range(in, NULL, out, NULL, 1 << 24, 0);
				/* Also after "nothing left", which read() is asked to confirm. */
				ranged = got > 0;
				if (got < 0 && errno != EXDEV && errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP) {
					failed(target, errno);
					ok = false;
					break;
				}
			}
			if (!ranged) {
				got = read(in, buffer, sizeof(buffer));
				if (got < 0 && errno == EINTR) {
					continue;
				}
				if (got < 0) {
					failed(source, errno);
					ok = false;
				}
				for (ssize_t at = 0; at < got;) {
					ssize_t wrote = write(out, buffer + at, (size_t)(got - at));
					if (wrote < 0) {
						failed(target, errno);
						ok = false;
						break;
					}
					at += wrote;
				}
			}
			if (got <= 0) {
				break;
			}
			copied += got;
			report(path_base(source), false);
		}
	}
	if (ok && !stopped) {
		/* Mode and the modification time come across, as a copy keeps them.
		 * Not what has a program run as its owner, where that is another. */
		struct stat made;
		bool same = fstat(out, &made) == 0 && made.st_uid == opened.st_uid && made.st_gid == opened.st_gid;
		fchmod(out, opened.st_mode & (same ? 07777 : 01777));
		struct timespec times[2] = {opened.st_atim, opened.st_mtim};
		futimens(out, times);
	}
	close(in);
	if (close(out) != 0 && ok) {
		failed(target, errno);
		ok = false;
	}
	if (ok && !stopped) {
		if (file_rename(temporary, target, replacing) != 0) {
			failed(target, errno);
			ok = false;
		}
	}
	if (!ok || stopped) {
		unlink(temporary);
		ok = false;
	} else {
		take(source, &opened);
	}
	free(temporary);
	return ok;
}

/* What is at `target`, which is to be replaced by `src`, is cleared away
 * unless it can be written over or filled in: a folder by a folder is merged,
 * a file by a file is replaced when the new one is renamed over it. A folder
 * is never removed for what is not one. */
static bool replace_prepare(const char *source, const struct stat *src, const char *target, bool *merge) {
	struct stat existing, pointed;
	*merge = false;
	if (lstat(target, &existing) != 0) {
		return true;
	}
	if (S_ISDIR(existing.st_mode) && !S_ISDIR(src->st_mode)) {
		failed(source, EISDIR);
		return false;
	}
	/* What goes to make room must not be the source or hold it (a folder by
	 * what is in it, a link by itself), the source must not hold the target (a
	 * file in a folder by that folder), nor be a link that leads to it, which
	 * would be left leading to itself. */
	if ((!S_ISREG(existing.st_mode) && inside(source, &existing)) ||
			(S_ISDIR(src->st_mode) && inside(target, src)) ||
			(S_ISLNK(src->st_mode) && stat(source, &pointed) == 0 && pointed.st_dev == existing.st_dev &&
				pointed.st_ino == existing.st_ino)) {
		failed(source, EINVAL);
		return false;
	}
	if (S_ISDIR(src->st_mode) && S_ISDIR(existing.st_mode)) {
		*merge = true;
		return true;
	}
	if (S_ISREG(src->st_mode) && S_ISREG(existing.st_mode)) {
		return true;
	}
	if (unlink(target) != 0) {
		failed(target, errno);
		return false;
	}
	return true;
}

static bool copy_tree(const char *source, const char *target, bool merging, bool replacing);

/* Copies into a name that may be taken: asks, as for any other. */
static bool copy_into(const char *source, const char *target) {
	struct stat info;
	if (lstat(source, &info) != 0) {
		failed(source, errno);
		return false;
	}
	bool replacing = false, merge = false;
	char *to = strdup(target);
	if (to == NULL) {
		return false;
	}
	int what = resolve(source, &to, S_ISDIR(info.st_mode), &replacing);
	bool ok = what > 0; /* skipped: not a failure */
	if (what > 0) {
		skipped = true;
	} else if (what == 0) {
		ok = (!replacing || replace_prepare(source, &info, to, &merge)) && copy_tree(source, to, merge, replacing);
	} else if (what < 0) {
		stopped = 1;
	}
	free(to);
	return ok;
}

static bool copy_tree(const char *source, const char *target, bool merging, bool replacing) {
	struct stat info;
	if (lstat(source, &info) != 0) {
		failed(source, errno);
		return false;
	}
	if (S_ISLNK(info.st_mode)) {
		char link[PATH_MAX];
		ssize_t length = readlink(source, link, sizeof(link) - 1);
		if (length < 0) {
			failed(source, errno);
			return false;
		}
		link[length] = '\0';
		if (symlink(link, target) != 0) {
			failed(target, errno);
			return false;
		}
		take(source, &info);
		return true;
	}
	if (S_ISDIR(info.st_mode)) {
		/* Not into itself. */
		if (inside(target, &info)) {
			failed(source, EINVAL);
			return false;
		}
		if (!merging && mkdir(target, (info.st_mode & 07777) | 0700) != 0) {
			failed(target, errno);
			return false;
		}
		bool ok = true;
		DIR *dir = opendir(source);
		if (dir == NULL) {
			failed(source, errno);
			return false;
		}
		while (!stopped) {
			errno = 0; /* what copying the one before left is not the listing's */
			struct dirent *item = readdir(dir);
			if (item == NULL) {
				if (errno != 0) {
					failed(source, errno);
					ok = false; /* not all of it was seen: the source stays */
				}
				break;
			}
			if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0) {
				continue;
			}
			char *from = path_join(source, item->d_name), *to = path_join(target, item->d_name);
			if (from == NULL || to == NULL || !copy_into(from, to)) {
				ok = false;
			}
			free(from);
			free(to);
		}
		closedir(dir);
		if (!merging) {
			chmod(target, info.st_mode & 07777);
			struct timespec times[2] = {info.st_atim, info.st_mtim};
			utimensat(AT_FDCWD, target, times, 0);
		}
		take(source, &info);
		return ok;
	}
	if (S_ISREG(info.st_mode)) {
		return copy_file(source, target, replacing);
	}
	failed(source, ENOTSUP); /* a device or a socket is not copied */
	return false;
}

/* --- The steps ------------------------------------------------------------------ */

static void step_copy(const struct step *step) {
	char *target = strdup(step->b);
	bool replacing, merge = false;
	struct stat info;
	if (target == NULL || lstat(step->a, &info) != 0) {
		failed(step->a, errno);
		free(target);
		return;
	}
	int what = resolve(step->a, &target, S_ISDIR(info.st_mode), &replacing);
	if (what == 0) {
		report(path_base(step->a), true);
		if ((!replacing || replace_prepare(step->a, &info, target, &merge)) &&
				copy_tree(step->a, target, merge, replacing) && !stopped && !replacing) {
			did(STEP_COPY, step->a, target, NULL);
		}
	} else if (what < 0) {
		stopped = 1;
	}
	free(target);
}

/* Has what was copied to `target` written to its disk: only then may what it
 * was copied from go. */
static bool written_out(const char *target) {
	int fd = open(target, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		char *folder = path_parent(target);
		fd = folder != NULL ? open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
		free(folder);
	}
	bool ok = fd >= 0 && syncfs(fd) == 0;
	int error = errno;
	if (fd >= 0) {
		close(fd);
	}
	errno = error;
	return ok;
}

static void step_move(const struct step *step) {
	if (strcmp(step->a, step->b) == 0) {
		return;
	}
	char *target = strdup(step->b);
	bool replacing, merge = false;
	struct stat info;
	if (target == NULL || lstat(step->a, &info) != 0) {
		failed(step->a, errno);
		free(target);
		return;
	}
	if (file_same_entry(step->a, target)) {
		/* Only its capitals change, where they are not told apart. Renamed
		 * to itself it would stay as it is: by another name, then. */
		char *folder = path_parent(target), *between = NULL;
		if (folder == NULL || asprintf(&between, "%s/.tw-files-%d.part", folder, (int)getpid()) < 0) {
			between = NULL;
			failed(step->a, ENOMEM);
		} else if (file_rename(step->a, between, false) != 0) {
			failed(step->a, errno);
		} else if (file_rename(between, target, false) != 0) {
			failed(step->a, errno);
			file_rename(between, step->a, false);
		} else {
			did(STEP_MOVE, step->a, target, NULL);
		}
		free(folder);
		free(between);
		free(target);
		return;
	}
	int what = resolve(step->a, &target, S_ISDIR(info.st_mode), &replacing);
	if (what < 0) {
		stopped = 1;
	} else if (what == 0 && (!replacing || replace_prepare(step->a, &info, target, &merge))) {
		report(path_base(step->a), true);
		bool moved = false;
		if (!merge) {
			if (file_rename(step->a, target, replacing) == 0) {
				moved = true;
				if (!replacing) {
					did(STEP_MOVE, step->a, target, NULL);
				}
			} else if (errno != EXDEV) {
				failed(step->a, errno);
				moved = true; /* nothing more to try */
			}
		}
		taking = true;
		skipped = false;
		if (!moved && copy_tree(step->a, target, merge, replacing) && !stopped) {
			/* Across filesystems, or into a folder that is there: what was
			 * copied is deleted, and nothing else. */
			report("writing to the disk", true);
			if (!written_out(target)) {
				failed(target, errno); /* and the source stays */
			} else if (taken_remove() && !replacing) {
				did(STEP_MOVE, step->a, target, NULL);
			}
		}
		taking = false;
		taken_clear();
	}
	free(target);
}

static void step_trash(const struct step *step) {
	char *stored = NULL, *where = NULL;
	report(path_base(step->a), true);
	if (trash_put(step->a, &stored, &where, time(NULL))) {
		did(STEP_TRASH, step->a, stored, where);
	} else {
		failed(step->a, errno);
	}
	free(stored);
	free(where);
}

static void step_delete(const struct step *step) {
	report(path_base(step->a), true);
	if (!file_remove_tree(step->a) && !stopped) {
		failed(step->a, errno);
	}
}

static void step_link(const struct step *step) {
	char *folder = path_parent(step->b);
	char *target = strdup(step->b);
	struct stat info;
	if (target != NULL && lstat(target, &info) == 0) {
		char *fresh = folder != NULL ? name_unique(folder, path_base(step->b), false) : NULL;
		free(target);
		target = fresh != NULL ? path_join(folder, fresh) : NULL;
		free(fresh);
	}
	if (target != NULL && symlink(step->a, target) == 0) {
		did(STEP_LINK, step->a, target, NULL);
	} else {
		failed(step->b, errno);
	}
	free(target);
	free(folder);
}

static void step_create(const struct step *step) {
	if (step->kind == STEP_MKDIR) {
		if (mkdir(step->a, 0755) == 0) {
			did(STEP_MKDIR, step->a, NULL, NULL);
		} else {
			failed(step->a, errno);
		}
	} else {
		int fd = open(step->a, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (fd >= 0) {
			close(fd);
			did(STEP_CREATE, step->a, NULL, NULL);
		} else {
			failed(step->a, errno);
		}
	}
}

static void step_restore(const struct step *step) {
	struct trashed entry = {
		.original = step->a,
		.name = step->b,
		.trash = step->c,
		.deleted = (char *)"",
	};
	if (trash_restore(&entry)) {
		did(STEP_RESTORE, step->a, step->b, step->c);
	} else {
		failed(step->a, errno);
	}
}

static void step_run(const struct step *step) {
	switch (step->kind) {
	case STEP_COPY:
		step_copy(step);
		break;
	case STEP_MOVE:
		step_move(step);
		break;
	case STEP_TRASH:
		step_trash(step);
		break;
	case STEP_DELETE:
		step_delete(step);
		break;
	case STEP_LINK:
		step_link(step);
		break;
	case STEP_MKDIR:
	case STEP_CREATE:
		step_create(step);
		break;
	case STEP_RMDIR:
		if (rmdir(step->a) == 0) {
			did(STEP_RMDIR, step->a, NULL, NULL);
		} else {
			failed(step->a, errno);
		}
		break;
	case STEP_RESTORE:
		step_restore(step);
		break;
	case STEP_EMPTY:
		trash_empty();
		break;
	case STEP_PURGE: {
		struct trashed entry = {.name = step->b, .trash = step->c, .original = (char *)"", .deleted = (char *)""};
		report(step->b, true);
		if (!trash_delete(&entry) && !stopped) {
			failed(step->b, errno);
		}
		break;
	}
	}
}

/* The child: runs the steps and tells how it went. */
static void child_run(const struct step *steps, size_t count) {
	struct sigaction action = {.sa_handler = on_term};
	sigaction(SIGTERM, &action, NULL);
	file_remove_stop(&stopped); /* a folder being deleted is one step, however large */
	/* A window that has gone is a write that fails, which stops the work with
	 * time to take away what was half copied; the signal would not. */
	signal(SIGPIPE, SIG_IGN);
	/* For the tests: the work waits for this file, so that what happens while a
	 * job runs can be seen. */
	const char *gate = getenv("TW_FILES_JOB_GATE");
	pid_t window = getppid(); /* a test that failed leaves nobody to open it */
	while (gate != NULL && gate[0] != '\0' && !stopped && access(gate, F_OK) != 0 && getppid() == window) {
		usleep(10000);
	}
	for (size_t i = 0; i < count; i++) {
		if (steps[i].kind == STEP_COPY) {
			total += tree_size(steps[i].a);
		}
	}
	for (size_t i = 0; i < count && !stopped; i++) {
		step_run(&steps[i]);
	}
	report("", true);
	tell('F', stopped ? "1" : "0", NULL, NULL);
}

/* --- The window's side ------------------------------------------------------------ */

static struct job_events events;
static pid_t child_pid;
static int read_fd = -1, answer_fd = -1;
static char *pending;
static size_t pending_length;
static struct step *started;
static size_t started_count;
static void *running_owner;
static struct {
	struct step *steps;
	size_t count;
	void *owner;
} queue[8];
static size_t queued;

void job_events_set(const struct job_events *with) {
	events = *with;
}

int job_fd(void) {
	return read_fd;
}

bool job_busy(void) {
	return child_pid != 0 || queued > 0;
}

static bool launch(struct step *steps, size_t count) {
	int up[2], down[2];
	if (pipe2(up, O_CLOEXEC) != 0) {
		return false;
	}
	if (pipe2(down, O_CLOEXEC) != 0) {
		close(up[0]);
		close(up[1]);
		return false;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(up[0]);
		close(up[1]);
		close(down[0]);
		close(down[1]);
		return false;
	}
	if (pid == 0) {
		close(up[0]);
		close(down[1]);
		to_parent = up[1];
		from_parent = down[0];
		child_run(steps, count);
		_exit(0);
	}
	close(up[1]);
	close(down[0]);
	child_pid = pid;
	fcntl(up[0], F_SETFL, fcntl(up[0], F_GETFL) | O_NONBLOCK);
	read_fd = up[0];
	answer_fd = down[1];
	started = steps;
	started_count = count;
	if (events.watch != NULL) {
		events.watch(read_fd, true);
	}
	return true;
}

bool job_start(struct step *steps, size_t count, void *owner) {
	if (child_pid == 0 && queued == 0) {
		if (!launch(steps, count)) {
			steps_free(steps, count);
			return false;
		}
		running_owner = owner;
		return true;
	}
	if (queued == sizeof(queue) / sizeof(queue[0])) {
		steps_free(steps, count);
		errno = EBUSY;
		return false;
	}
	queue[queued].steps = steps;
	queue[queued].count = count;
	queue[queued++].owner = owner;
	return true;
}

static void drop(void *owner) {
	if (owner != NULL && events.dropped != NULL) {
		events.dropped(owner);
	}
}

/* Starts the first of those waiting that will start. */
static void next_start(void) {
	while (queued > 0 && child_pid == 0) {
		struct step *steps = queue[0].steps;
		size_t count = queue[0].count;
		void *owner = queue[0].owner;
		memmove(&queue[0], &queue[1], (queued - 1) * sizeof(queue[0]));
		queued--;
		if (launch(steps, count)) {
			running_owner = owner;
		} else {
			steps_free(steps, count);
			drop(owner);
		}
	}
}

/* Undo steps for what was done, in the order to run them. */
static struct step *inverse(const struct step *done, size_t count, size_t *out_count) {
	struct step *undo = calloc(count + 1, sizeof(*undo));
	size_t used = 0;
	for (size_t i = count; undo != NULL && i-- > 0;) {
		const struct step *step = &done[i];
		switch (step->kind) {
		case STEP_COPY:
		case STEP_LINK:
			undo[used++] = step_make(STEP_TRASH, step->b, NULL, NULL);
			break;
		case STEP_CREATE:
			undo[used++] = step_make(STEP_TRASH, step->a, NULL, NULL);
			break;
		case STEP_MOVE:
			undo[used++] = step_make(STEP_MOVE, step->b, step->a, NULL);
			break;
		case STEP_TRASH:
			undo[used++] = step_make(STEP_RESTORE, step->a, step->b, step->c);
			break;
		case STEP_MKDIR:
			undo[used++] = step_make(STEP_RMDIR, step->a, NULL, NULL);
			break;
		case STEP_RESTORE:
			undo[used++] = step_make(STEP_TRASH, step->a, NULL, NULL);
			break;
		case STEP_RMDIR:
			undo[used++] = step_make(STEP_MKDIR, step->a, NULL, NULL);
			break;
		case STEP_DELETE:
		case STEP_EMPTY:
		case STEP_PURGE:
			break; /* nothing brings these back */
		}
	}
	*out_count = used;
	return undo;
}

/* Counts the jobs that have ended, so that whoever reads one's pipe can tell that it is done with. */
static unsigned ended;

static void finish(void) {
	ended++;
	steps_free(started, started_count);
	started = NULL;
	started_count = 0;
	if (read_fd >= 0) {
		if (events.watch != NULL) {
			events.watch(read_fd, false);
		}
		close(read_fd);
	}
	if (answer_fd >= 0) {
		close(answer_fd);
	}
	read_fd = answer_fd = -1;
	if (child_pid != 0) {
		waitpid(child_pid, NULL, 0);
	}
	child_pid = 0;
	free(pending);
	pending = NULL;
	pending_length = 0;
}

static struct step *finished_steps;
static size_t finished_count;

/* The job running is over: the window is told, and what was waiting goes next. */
static void job_end(bool cancelled) {
	struct step *done = finished_steps;
	size_t done_n = finished_count;
	finished_steps = NULL;
	finished_count = 0;
	size_t undo_n = 0;
	struct step *undo = inverse(done, done_n, &undo_n);
	void *owner = running_owner;
	running_owner = NULL;
	/* The job's resources are released before the window hears of it, so
	 * that it may start another from there. */
	finish();
	if (events.finished != NULL) {
		events.finished(owner, cancelled, done, done_n, undo, undo_n);
	} else {
		steps_free(done, done_n);
		steps_free(undo, undo_n);
	}
	next_start();
}

/* One line from the child. */

static void line_handle(char *line) {
	char tag = line[0];
	char *fields[4] = {NULL, NULL, NULL, NULL};
	char *at = line + 1;
	for (int i = 0; i < 3; i++) {
		while (*at == ' ') {
			at++;
		}
		char *end = strchr(at, ' ');
		fields[i] = at;
		if (end != NULL) {
			*end = '\0';
			at = end + 1;
		} else {
			at += strlen(at);
		}
	}
	if (tag == 'P') {
		/* The numbers are one escaped field, "done total". */
		long long done = 0, all = 0;
		char *plain = trash_unescape(fields[0]);
		if (plain != NULL) {
			sscanf(plain, "%lld %lld", &done, &all);
		}
		free(plain);
		char *what = trash_unescape(fields[1]);
		if (events.progress != NULL && what != NULL) {
			events.progress(done, all, what);
		}
		free(what);
	} else if (tag == 'C') {
		char *source = trash_unescape(fields[0]), *target = trash_unescape(fields[1]);
		if (events.conflict != NULL && source != NULL && target != NULL) {
			events.conflict(source, target, fields[2][0] == '1');
		} else {
			job_answer(ANSWER_SKIP);
		}
		free(source);
		free(target);
	} else if (tag == 'S') {
		/* "<kind> <a>" is in the first field, escaped as one. */
		char *first = trash_unescape(fields[0]);
		int kind = first != NULL ? atoi(first) : 0;
		const char *a = first != NULL && strchr(first, ' ') != NULL ? strchr(first, ' ') + 1 : "";
		char *b = trash_unescape(fields[1]), *c = trash_unescape(fields[2]);
		struct step *grown = realloc(finished_steps, (finished_count + 1) * sizeof(*grown));
		if (grown != NULL) {
			finished_steps = grown;
			finished_steps[finished_count++] = step_make((enum step_kind)kind, a,
				b != NULL && b[0] != '\0' ? b : NULL, c != NULL && c[0] != '\0' ? c : NULL);
		}
		free(first);
		free(b);
		free(c);
	} else if (tag == 'E') {
		char *what = trash_unescape(fields[0]), *why = trash_unescape(fields[1]);
		if (events.error != NULL && what != NULL && why != NULL) {
			events.error(what, why);
		}
		free(what);
		free(why);
	} else if (tag == 'F') {
		job_end(fields[0][0] == '1');
	}
}

void job_ready(void) {
	char buffer[4096];
	ssize_t got;
	/* This job's pipe is read, not that of one its end sets going. */
	unsigned job = ended;
	while (read_fd >= 0 && (got = read(read_fd, buffer, sizeof(buffer))) != 0) {
		if (got < 0) {
			if (errno == EINTR) {
				continue;
			}
			break;
		}
		char *grown = realloc(pending, pending_length + (size_t)got + 1);
		if (grown == NULL) {
			return;
		}
		pending = grown;
		memcpy(pending + pending_length, buffer, (size_t)got);
		pending_length += (size_t)got;
		pending[pending_length] = '\0';
		char *newline;
		while ((newline = strchr(pending, '\n')) != NULL) {
			*newline = '\0';
			char *line = strdup(pending);
			size_t used = (size_t)(newline - pending) + 1;
			memmove(pending, pending + used, pending_length - used + 1);
			pending_length -= used;
			if (line != NULL) {
				line_handle(line);
				free(line);
			}
			if (ended != job) {
				return; /* that was the last line of the job */
			}
		}
	}
	if (read_fd >= 0 && got == 0) {
		job_end(true); /* the child went without saying it was done: it was killed */
	}
}

void job_answer(enum answer answer) {
	if (answer_fd >= 0) {
		char line[16];
		int length = snprintf(line, sizeof(line), "%d\n", (int)answer);
		if (write(answer_fd, line, (size_t)length) < 0) {
			/* the child is gone: job_ready() sees it */
		}
	}
}

void job_cancel(void) {
	if (child_pid != 0) {
		kill(child_pid, SIGTERM);
		/* A child waiting for an answer is told to stop too. */
		job_answer(ANSWER_CANCEL);
	}
}

void job_cancel_all(void) {
	while (queued > 0) {
		queued--;
		steps_free(queue[queued].steps, queue[queued].count);
		drop(queue[queued].owner);
	}
	job_cancel();
	drop(running_owner);
	running_owner = NULL;
}

void *job_owner(void) {
	return running_owner;
}

size_t job_waiting(void) {
	return queued;
}

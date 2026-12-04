/*
 * The parts of tw-files that need no window: how names and entries sort,
 * how sizes, dates and paths are written, and reading a folder.
 */
#define _GNU_SOURCE
#pragma GCC diagnostic ignored "-Wformat-truncation" /* paths of test folders */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/time.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fs.h"
#include "ops.h"
#include "trash.h"

static int failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

static void names(void) {
	CHECK(name_compare("a", "b") < 0);
	CHECK(name_compare("B", "a") > 0);   /* case does not decide */
	CHECK(name_compare("a", "A") == 0);
	CHECK(name_compare("2", "10") < 0);  /* numbers as numbers */
	CHECK(name_compare("file2.txt", "file10.txt") < 0);
	CHECK(name_compare("file10", "file9") > 0);
	CHECK(name_compare("a01", "a1") > 0); /* equal in value: the longer after */
	CHECK(name_compare("a1", "a01") < 0);
	CHECK(name_compare("abc", "abcd") < 0);
	CHECK(name_compare("", "a") < 0);
	CHECK(name_compare("x1y2", "x1y10") < 0);
}

static void texts(void) {
	char text[64];
	size_format(text, sizeof(text), 0);
	CHECK(strcmp(text, "0 bytes") == 0);
	size_format(text, sizeof(text), 1);
	CHECK(strcmp(text, "1 byte") == 0);
	size_format(text, sizeof(text), 1023);
	CHECK(strcmp(text, "1023 bytes") == 0);
	size_format(text, sizeof(text), 1536);
	CHECK(strcmp(text, "1.5 KiB") == 0);
	size_format(text, sizeof(text), 5 * 1024 * 1024);
	CHECK(strcmp(text, "5.0 MiB") == 0);
	size_format(text, sizeof(text), (off_t)200 * 1024 * 1024 * 1024);
	CHECK(strcmp(text, "200 GiB") == 0);

	CHECK(strcmp(path_base("/a/b"), "b") == 0);
	CHECK(strcmp(path_base("/"), "/") == 0);
	CHECK(strcmp(path_base("/a"), "a") == 0);
	char *parent = path_parent("/a/b");
	CHECK(strcmp(parent, "/a") == 0);
	free(parent);
	parent = path_parent("/a");
	CHECK(strcmp(parent, "/") == 0);
	free(parent);
	parent = path_parent("/");
	CHECK(strcmp(parent, "/") == 0);
	free(parent);
	char *joined = path_join("/a", "b");
	CHECK(strcmp(joined, "/a/b") == 0);
	free(joined);
	joined = path_join("/", "b");
	CHECK(strcmp(joined, "/b") == 0);
	free(joined);

	/* Dates, in the time zone of the test. */
	setenv("TZ", "UTC", 1);
	tzset();
	time_t now = 1700000000; /* 2023-11-14 22:13:20 UTC */
	time_format(text, sizeof(text), now - 60, now);
	CHECK(strcmp(text, "Today at 22:12") == 0);
	time_format(text, sizeof(text), now - 86400, now);
	CHECK(strcmp(text, "Yesterday at 22:13") == 0);
	time_format(text, sizeof(text), now - 20 * 86400, now);
	CHECK(strcmp(text, "25 Oct at 22:13") == 0);
	time_format(text, sizeof(text), now - 400 * 86400, now);
	CHECK(strcmp(text, "10 Oct 2022") == 0);
}

static void touch(const char *folder, const char *name, const char *content) {
	char path[512];
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		if (write(fd, content, strlen(content)) < 0) {
			failures++;
		}
		close(fd);
	}
}

static void folders(void) {
	char root[] = "/tmp/tw-files-test.XXXXXX";
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	char path[512];
	snprintf(path, sizeof(path), "%s/Zdir", root);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/adir", root);
	mkdir(path, 0755);
	touch(root, "b.txt", "12345");
	touch(root, "a10.txt", "");
	touch(root, "a2.txt", "");
	touch(root, ".dot", "x");
	snprintf(path, sizeof(path), "%s/adir/inside", root);
	touch(root, "adir/inside", "");
	snprintf(path, sizeof(path), "%s/b.txt", root);
	char link[512];
	snprintf(link, sizeof(link), "%s/link", root);
	symlink(path, link);
	snprintf(link, sizeof(link), "%s/broken", root);
	symlink("/nowhere/at/all", link);

	struct folder folder;
	CHECK(folder_read(&folder, root, false));
	CHECK(folder.count == 7); /* the dot file is counted apart */
	CHECK(folder.hidden == 1);
	folder_sort(&folder, SORT_NAME, false);
	/* Folders first, then by natural name. */
	CHECK(strcmp(folder.entries[0].name, "adir") == 0);
	CHECK(strcmp(folder.entries[1].name, "Zdir") == 0);
	CHECK(strcmp(folder.entries[2].name, "a2.txt") == 0);
	CHECK(strcmp(folder.entries[3].name, "a10.txt") == 0);
	/* A descending sort keeps folders first. */
	folder_sort(&folder, SORT_NAME, true);
	CHECK(strcmp(folder.entries[0].name, "Zdir") == 0);
	CHECK(strcmp(folder.entries[folder.count - 1].name, "a2.txt") == 0);
	/* By size: files, smallest first, equal sizes by name. */
	folder_sort(&folder, SORT_SIZE, false);
	long five = folder_find(&folder, "b.txt");
	CHECK(five >= 0 && folder.entries[five].size == 5);
	long link_at = folder_find(&folder, "link");
	CHECK(link_at >= 0 && folder.entries[link_at].link && folder.entries[link_at].size == 5);
	long broken = folder_find(&folder, "broken");
	CHECK(broken >= 0 && folder.entries[broken].link); /* shown, as the link it is */
	CHECK(folder_find(&folder, "nothing") == -1);
	folder_free(&folder);

	CHECK(folder_read(&folder, root, true));
	CHECK(folder.count == 8 && folder.hidden == 0);
	long dot = folder_find(&folder, ".dot");
	CHECK(dot >= 0 && folder.entries[dot].hidden);
	folder_free(&folder);

	snprintf(path, sizeof(path), "%s/adir", root);
	CHECK(folder_count(path, false) == 1);
	CHECK(folder_count("/nowhere/at/all", false) == -1);
	CHECK(!folder_read(&folder, "/nowhere/at/all", true));

	char command[600];
	snprintf(command, sizeof(command), "rm -rf '%s'", root);
	if (system(command) != 0) {
		failures++;
	}
}

static bool exists(const char *path) {
	struct stat info;
	return lstat(path, &info) == 0;
}

static char *slurp(const char *path) {
	static char text[2048];
	FILE *file = fopen(path, "r");
	size_t length = file != NULL ? fread(text, 1, sizeof(text) - 1, file) : 0;
	text[length] = '\0';
	if (file != NULL) {
		fclose(file);
	}
	return text;
}

static void trash(void) {
	char *escaped = trash_escape("/a b/c%d/é");
	CHECK(strcmp(escaped, "/a%20b/c%25d/%C3%A9") == 0);
	free(escaped);
	char *back = trash_unescape("/a%20b/c%25d/%C3%A9%zz%4");
	CHECK(strcmp(back, "/a b/c%d/é%zz%4") == 0);
	free(back);

	char root[] = "/tmp/tw-files-trash.XXXXXX";
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	char data[512], dir[512], file[1100], other[1100], path[1200];
	snprintf(data, sizeof(data), "%s/data", root);
	snprintf(dir, sizeof(dir), "%s/work", root);
	mkdir(data, 0700);
	mkdir(dir, 0755);
	trash_test_home(data);

	CHECK(!trash_has_entries());
	snprintf(file, sizeof(file), "%s/my notes.txt", dir);
	touch(dir, "my notes.txt", "one");
	char *stored = NULL;
	CHECK(trash_put(file, &stored, NULL, 1700000000));
	CHECK(stored != NULL && strcmp(stored, "my notes.txt") == 0);
	CHECK(!exists(file));
	snprintf(path, sizeof(path), "%s/Trash/files/my notes.txt", data);
	CHECK(exists(path));
	snprintf(path, sizeof(path), "%s/Trash/info/my notes.txt.trashinfo", data);
	char *info = slurp(path);
	CHECK(strncmp(info, "[Trash Info]\nPath=", 18) == 0);
	CHECK(strstr(info, "/work/my%20notes.txt\nDeletionDate=2023-11-1") != NULL);
	free(stored);

	/* The same name again gets another. */
	touch(dir, "my notes.txt", "two");
	CHECK(trash_put(file, &stored, NULL, 1700000001));
	CHECK(stored != NULL && strcmp(stored, "my notes.txt.2") == 0);
	free(stored);

	/* A folder with things in it, and a link, which is moved and not followed. */
	snprintf(path, sizeof(path), "%s/folder", dir);
	mkdir(path, 0755);
	touch(dir, "folder/inside", "x");
	snprintf(other, sizeof(other), "%s/folder/loop", dir);
	symlink(dir, other);
	CHECK(trash_put(path, &stored, NULL, 1700000002));
	CHECK(!exists(path));
	free(stored);
	snprintf(other, sizeof(other), "%s/link", dir);
	symlink("/nowhere/at/all", other);
	CHECK(trash_put(other, &stored, NULL, 1700000003));
	free(stored);
	CHECK(!trash_put(other, &stored, NULL, 1700000004) && stored == NULL); /* gone */

	struct trashed *list;
	size_t count = trash_list(&list);
	CHECK(count == 4);
	CHECK(trash_has_entries());
	long first = -1;
	for (size_t i = 0; i < count; i++) {
		if (strcmp(list[i].name, "my notes.txt") == 0) {
			first = (long)i;
			CHECK(strstr(list[i].original, "/work/my notes.txt") != NULL);
			CHECK(strncmp(list[i].deleted, "2023-11-1", 9) == 0);
		}
	}
	CHECK(first >= 0);

	/* Restoring puts it back, and does not replace what is there. */
	CHECK(trash_restore(&list[first]));
	CHECK(exists(file));
	CHECK(strcmp(slurp(file), "one") == 0);
	snprintf(path, sizeof(path), "%s/Trash/info/my notes.txt.trashinfo", data);
	CHECK(!exists(path));
	for (size_t i = 0; i < count; i++) {
		if (strcmp(list[i].name, "my notes.txt.2") == 0) {
			CHECK(!trash_restore(&list[i]) && errno == EEXIST);
			CHECK(strcmp(slurp(file), "one") == 0);
			CHECK(trash_delete(&list[i]));
		}
	}
	/* A folder whose place is gone is made again. */
	unlink(file);
	rmdir(dir);
	snprintf(path, sizeof(path), "%s/work", root);
	CHECK(!exists(path));
	for (size_t i = 0; i < count; i++) {
		if (strcmp(list[i].name, "folder") == 0) {
			CHECK(trash_restore(&list[i]));
			snprintf(path, sizeof(path), "%s/work/folder/inside", root);
			CHECK(exists(path));
		}
	}
	trash_list_free(list, count);

	/* What is left is emptied, the link too. */
	CHECK(trash_empty() == 1);
	CHECK(!trash_has_entries());
	snprintf(path, sizeof(path), "%s/Trash/files/link", data);
	CHECK(!exists(path));

	/* Another filesystem has a trash of its own, at its top. */
	struct stat here, there;
	if (stat(root, &here) == 0 && stat("/dev/shm", &there) == 0 && here.st_dev != there.st_dev &&
			access("/dev/shm", W_OK) == 0) {
		char shm[] = "/dev/shm/tw-files-trash.XXXXXX";
		if (mkdtemp(shm) != NULL) {
			char name[64], trash_dir[256];
			touch(shm, "far", "far");
			snprintf(path, sizeof(path), "%s/far", shm);
			CHECK(trash_put(path, &stored, NULL, 1700000005));
			CHECK(stored != NULL && strcmp(stored, "far") == 0);
			free(stored);
			snprintf(name, sizeof(name), ".Trash-%u", (unsigned)getuid());
			snprintf(trash_dir, sizeof(trash_dir), "/dev/shm/%s", name);
			snprintf(path, sizeof(path), "%s/files/far", trash_dir);
			CHECK(exists(path));
			snprintf(path, sizeof(path), "%s/info/far.trashinfo", trash_dir);
			/* Its path is from the top of that filesystem, not absolute. */
			CHECK(strstr(slurp(path), "Path=tw-files-trash.") != NULL);
			snprintf(path, sizeof(path), "%s/Trash/files/far", data);
			CHECK(!exists(path));
			snprintf(path, sizeof(path), "rm -rf '%s' '%s'", shm, trash_dir);
			if (system(path) != 0) {
				failures++;
			}
		}
	}
	trash_test_home(NULL);
	snprintf(path, sizeof(path), "rm -rf '%s'", root);
	if (system(path) != 0) {
		failures++;
	}
}

/* --- Jobs ---------------------------------------------------------------------- */

static bool job_over, job_cancelled;
static int conflicts, errors, progress_calls;
static bool conflict_was_folder;
static enum answer next_answer = ANSWER_SKIP;
static struct step *job_done, *job_undo;
static size_t job_done_count, job_undo_count;

static void on_progress(long long done, long long all, const char *what) {
	(void)done;
	(void)all;
	(void)what;
	progress_calls++;
}

static void on_conflict(const char *source, const char *target, bool folder) {
	(void)source;
	(void)target;
	conflicts++;
	conflict_was_folder = folder;
	job_answer(next_answer);
}

static void on_error(const char *what, const char *why) {
	(void)what;
	(void)why;
	errors++;
}

static void on_finished(bool cancelled, struct step *done, size_t done_count, struct step *undo,
		size_t undo_count) {
	job_over = true;
	job_cancelled = cancelled;
	steps_free(job_done, job_done_count);
	steps_free(job_undo, job_undo_count);
	job_done = done;
	job_done_count = done_count;
	job_undo = undo;
	job_undo_count = undo_count;
}

/* Runs steps to the end. */
static void run(struct step *steps, size_t count) {
	static const struct job_events events = {on_progress, on_conflict, on_error, on_finished};
	job_events_set(&events);
	job_over = false;
	conflicts = errors = 0;
	CHECK(job_start(steps, count));
	for (int tries = 0; !job_over && tries < 500; tries++) {
		struct pollfd wait = {job_fd(), POLLIN, 0};
		if (wait.fd >= 0) {
			poll(&wait, 1, 20);
		}
		job_ready();
	}
	CHECK(job_over);
	CHECK(!job_busy());
}

static struct step *one(enum step_kind kind, const char *a, const char *b) {
	struct step *step = calloc(1, sizeof(*step));
	*step = step_make(kind, a, b, NULL);
	return step;
}

static void jobs(void) {
	char *unique = NULL;
	char root[] = "/tmp/tw-files-jobs.XXXXXX";
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	char a[1100], b[1100], c[1100];
	snprintf(a, sizeof(a), "%s/src", root);
	snprintf(b, sizeof(b), "%s/dst", root);
	mkdir(a, 0755);
	mkdir(b, 0755);
	setenv("XDG_DATA_HOME", root, 1); /* the trash is the test's own */
	trash_test_home(NULL);
	char data[1100];
	snprintf(data, sizeof(data), "%s/data", root);
	mkdir(data, 0700);
	setenv("XDG_DATA_HOME", data, 1);

	/* Names that are not taken. */
	touch(a, "x.tar.gz", "1");
	unique = name_unique(a, "x.tar.gz", false);
	CHECK(unique != NULL && strcmp(unique, "x (copy 1).tar.gz") == 0);
	free(unique);
	touch(a, "x (copy 1).tar.gz", "1");
	unique = name_unique(a, "x.tar.gz", false);
	CHECK(unique != NULL && strcmp(unique, "x (copy 2).tar.gz") == 0);
	free(unique);
	unique = name_unique(a, "x.tar.gz", true);
	CHECK(unique != NULL && strcmp(unique, "link to x.tar.gz") == 0);
	free(unique);
	unique = name_unique(a, ".profile", false);
	CHECK(unique != NULL && strcmp(unique, ".profile (copy 1)") == 0);
	free(unique);

	/* A file copied keeps its time and mode, and is undone by trashing. */
	touch(a, "one.txt", "hello");
	snprintf(c, sizeof(c), "%s/one.txt", a);
	chmod(c, 0640);
	struct timespec times[2] = {{1600000000, 0}, {1600000000, 0}};
	utimensat(AT_FDCWD, c, times, 0);
	char target[1100];
	snprintf(target, sizeof(target), "%s/one.txt", b);
	run(one(STEP_COPY, c, target), 1);
	CHECK(errors == 0 && conflicts == 0 && !job_cancelled);
	struct stat info;
	CHECK(stat(target, &info) == 0 && info.st_size == 5 && (info.st_mode & 0777) == 0640 &&
		info.st_mtime == 1600000000);
	CHECK(strcmp(slurp(target), "hello") == 0);
	CHECK(job_done_count == 1 && job_done[0].kind == STEP_COPY);
	CHECK(job_undo_count == 1 && job_undo[0].kind == STEP_TRASH && strcmp(job_undo[0].a, target) == 0);
	CHECK(progress_calls > 0);

	/* The same again: asked about. Skip leaves it, Replace replaces it, Keep
	 * both makes another. */
	touch(a, "one.txt", "changed");
	next_answer = ANSWER_SKIP;
	run(one(STEP_COPY, c, target), 1);
	CHECK(conflicts == 1 && !conflict_was_folder && job_done_count == 0);
	CHECK(strcmp(slurp(target), "hello") == 0);
	next_answer = ANSWER_REPLACE;
	run(one(STEP_COPY, c, target), 1);
	CHECK(conflicts == 1 && strcmp(slurp(target), "changed") == 0);
	CHECK(job_done_count == 0); /* a replacement is not undone: it would lose what was there */
	next_answer = ANSWER_KEEP_BOTH;
	run(one(STEP_COPY, c, target), 1);
	snprintf(target, sizeof(target), "%s/one (copy 1).txt", b);
	CHECK(exists(target) && job_done_count == 1);
	next_answer = ANSWER_CANCEL;
	snprintf(target, sizeof(target), "%s/one.txt", b);
	run(one(STEP_COPY, c, target), 1);
	CHECK(job_cancelled);

	/* A folder with a link in it, copied whole, and merged onto another. */
	char tree[1100], tree_copy[1100];
	snprintf(tree, sizeof(tree), "%s/tree", a);
	mkdir(tree, 0755);
	touch(tree, "f1", "f1");
	touch(tree, "f2", "f2");
	snprintf(c, sizeof(c), "%s/sub", tree);
	mkdir(c, 0700);
	touch(tree, "sub/deep", "deep");
	snprintf(c, sizeof(c), "%s/link", tree);
	symlink("f1", c);
	snprintf(tree_copy, sizeof(tree_copy), "%s/tree", b);
	run(one(STEP_COPY, tree, tree_copy), 1);
	snprintf(c, sizeof(c), "%s/sub/deep", tree_copy);
	CHECK(strcmp(slurp(c), "deep") == 0);
	snprintf(c, sizeof(c), "%s/link", tree_copy);
	char link_text[64] = "";
	CHECK(readlink(c, link_text, sizeof(link_text) - 1) == 2 && strcmp(link_text, "f1") == 0);
	/* Onto itself: refused, not copied forever. */
	snprintf(c, sizeof(c), "%s/inside", tree);
	run(one(STEP_COPY, tree, c), 1);
	CHECK(errors > 0 && !exists(c));
	/* Merged: what is there stays, what has the same name is asked about. */
	touch(tree_copy, "extra", "extra");
	touch(tree, "f1", "new f1");
	next_answer = ANSWER_REPLACE_ALL;
	run(one(STEP_COPY, tree, tree_copy), 1);
	CHECK(conflicts == 1 && conflict_was_folder); /* the folder; "all" covers what is in it */
	snprintf(c, sizeof(c), "%s/extra", tree_copy);
	CHECK(exists(c));
	snprintf(c, sizeof(c), "%s/f1", tree_copy);
	CHECK(strcmp(slurp(c), "new f1") == 0);

	/* Moves: a rename, and undone by moving back. */
	snprintf(c, sizeof(c), "%s/mv.txt", a);
	touch(a, "mv.txt", "mv");
	snprintf(target, sizeof(target), "%s/mv.txt", b);
	run(one(STEP_MOVE, c, target), 1);
	CHECK(!exists(c) && exists(target) && job_undo_count == 1 && job_undo[0].kind == STEP_MOVE);
	struct step *undo = job_undo;
	size_t undo_count = job_undo_count;
	job_undo = NULL;
	job_undo_count = 0;
	run(undo, undo_count);
	CHECK(exists(c) && !exists(target));

	/* A move across filesystems copies and deletes. */
	if (stat(root, &info) == 0) {
		struct stat other;
		if (stat("/dev/shm", &other) == 0 && other.st_dev != info.st_dev && access("/dev/shm", W_OK) == 0) {
			char far[] = "/dev/shm/tw-files-jobs.XXXXXX";
			if (mkdtemp(far) != NULL) {
				snprintf(target, sizeof(target), "%s/mv.txt", far);
				run(one(STEP_MOVE, c, target), 1);
				CHECK(!exists(c) && strcmp(slurp(target), "mv") == 0 && errors == 0);
				snprintf(a, sizeof(a), "rm -rf '%s'", far);
				if (system(a) != 0) {
					failures++;
				}
				snprintf(a, sizeof(a), "%s/src", root);
			}
		}
	}

	/* Trash and back; a link is a thing like any other. */
	touch(a, "gone.txt", "gone");
	snprintf(c, sizeof(c), "%s/gone.txt", a);
	run(one(STEP_TRASH, c, NULL), 1);
	CHECK(!exists(c) && job_undo_count == 1 && job_undo[0].kind == STEP_RESTORE);
	undo = job_undo;
	undo_count = job_undo_count;
	job_undo = NULL;
	job_undo_count = 0;
	run(undo, undo_count);
	CHECK(exists(c) && strcmp(slurp(c), "gone") == 0);
	/* ...and undoing the undo trashes it again. */
	CHECK(job_undo_count == 1 && job_undo[0].kind == STEP_TRASH);

	/* New things, and the folder that is not empty is not taken away. */
	snprintf(c, sizeof(c), "%s/newdir", a);
	run(one(STEP_MKDIR, c, NULL), 1);
	CHECK(exists(c) && job_undo_count == 1 && job_undo[0].kind == STEP_RMDIR);
	touch(a, "newdir/keep", "keep");
	undo = job_undo;
	undo_count = job_undo_count;
	job_undo = NULL;
	job_undo_count = 0;
	run(undo, undo_count);
	CHECK(errors == 1 && exists(c));
	snprintf(c, sizeof(c), "%s/blank", a);
	run(one(STEP_CREATE, c, NULL), 1);
	CHECK(exists(c) && stat(c, &info) == 0 && info.st_size == 0);
	snprintf(target, sizeof(target), "%s/a link", a);
	run(one(STEP_LINK, c, target), 1);
	CHECK(readlink(target, link_text, sizeof(link_text) - 1) > 0);

	/* Deleting for good, and a job queued behind another. */
	run(one(STEP_DELETE, tree, NULL), 1);
	CHECK(!exists(tree));
	struct step *two = calloc(2, sizeof(*two));
	two[0] = step_make(STEP_DELETE, target, NULL, NULL);
	two[1] = step_make(STEP_DELETE, c, NULL, NULL);
	run(two, 2);
	CHECK(!exists(target) && !exists(c));

	steps_free(job_done, job_done_count);
	steps_free(job_undo, job_undo_count);
	job_done = job_undo = NULL;
	job_done_count = job_undo_count = 0;
	snprintf(a, sizeof(a), "rm -rf '%s'", root);
	if (system(a) != 0) {
		failures++;
	}
}

int main(void) {
	names();
	texts();
	folders();
	trash();
	jobs();
	if (failures == 0) {
		puts("ok");
	}
	return failures != 0;
}

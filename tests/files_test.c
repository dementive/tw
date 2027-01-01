/*
 * The parts of tw-files that need no window: how names and entries sort,
 * how sizes, dates and paths are written, and reading a folder.
 */
#define _GNU_SOURCE
#pragma GCC diagnostic ignored "-Wformat-truncation" /* paths of test folders */
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/time.h>
#include <time.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <linux/fs.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "file.h"
#include "path.h"
#include "say.h"
#include "fs.h"
#include "apps.h"
#include "bookmarks.h"
#include "fuzzy.h"
#include "icons.h"
#include "jump.h"
#include "image.h"
#include "mime.h"
#include "ops.h"
#include "proc.h"
#include "thumbs.h"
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
	static const char *cleaned[][2] = {{"/a//b/./c/", "/a/b/c"}, {"/a/b/../c", "/a/c"},
		{"/..", "/"}, {"/a/..", "/"}, {"/", "/"}, {"/a/b/../../..", "/"}, {"/.a/..b/...", "/.a/..b/..."}};
	for (size_t i = 0; i < sizeof(cleaned) / sizeof(cleaned[0]); i++) {
		char *clean = path_clean(cleaned[i][0]);
		CHECK(clean != NULL && strcmp(clean, cleaned[i][1]) == 0);
		free(clean);
	}
	char *here = getcwd(NULL, 0), *relative = path_clean("x/../y"), *expected = path_join(here, "y");
	CHECK(relative != NULL && strcmp(relative, expected) == 0);
	free(here);
	free(relative);
	free(expected);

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
	CHECK(symlink(path, link) == 0);
	snprintf(link, sizeof(link), "%s/broken", root);
	CHECK(symlink("/nowhere/at/all", link) == 0);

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

	/* Read again, an entry that was there is the same entry: its id, whether
	 * it was selected, and what was worked out of a file still as it was. */
	CHECK(folder_read(&folder, root, false));
	folder_sort(&folder, SORT_NAME, false);
	long same = folder_find(&folder, "a2.txt"), changed = folder_find(&folder, "b.txt");
	CHECK(same >= 0 && changed >= 0);
	long either[] = {same, changed};
	for (int i = 0; i < 2; i++) {
		struct entry *entry = &folder.entries[either[i]];
		entry->selected = entry->banded = true;
		entry->mime = "text/plain";
		entry->thumb = calloc(1, sizeof(*entry->thumb));
		entry->thumb->pixels = calloc(1, sizeof(*entry->thumb->pixels));
		entry->thumb->width = entry->thumb->height = 1;
		entry->thumb_state = 3;
		entry->thumb_px = 64;
	}
	uint32_t same_id = folder.entries[same].id, changed_id = folder.entries[changed].id;
	CHECK(same_id != 0 && changed_id != 0 && same_id != changed_id);
	touch(root, "b.txt", "longer than it was");
	touch(root, "0.txt", "");
	struct folder again;
	CHECK(folder_read(&again, root, false));
	folder_sort(&again, SORT_NAME, false);
	folder_merge(&again, &folder);
	folder_free(&folder);
	same = folder_find_id(&again, same_id);
	changed = folder_find_id(&again, changed_id);
	CHECK(same >= 0 && strcmp(again.entries[same].name, "a2.txt") == 0);
	CHECK(changed >= 0 && strcmp(again.entries[changed].name, "b.txt") == 0);
	CHECK(again.entries[same].selected && again.entries[same].banded);
	CHECK(again.entries[same].thumb != NULL && again.entries[same].thumb_state == 3 &&
		again.entries[same].thumb_px == 64 && again.entries[same].mime != NULL);
	CHECK(again.entries[changed].selected && again.entries[changed].thumb == NULL &&
		again.entries[changed].thumb_state == 0 && again.entries[changed].mime == NULL);
	long new_one = folder_find(&again, "0.txt");
	CHECK(new_one >= 0 && !again.entries[new_one].selected && again.entries[new_one].id != same_id &&
		again.entries[new_one].id != changed_id);
	CHECK(folder_find_id(&again, 0) == -1);
	folder_free(&again);

	snprintf(path, sizeof(path), "%s/adir", root);
	CHECK(folder_count(path, false) == 1);
	struct folder parent = {.path = root};
	struct entry dir = {.name = "missing", .children = -1};
	CHECK(entry_children(&parent, &dir, false) < 0);
	dir.name = "adir";
	CHECK(entry_children(&parent, &dir, false) < 0); /* failure cached until refresh */
	dir.children = -1;
	CHECK(entry_children(&parent, &dir, false) == 1);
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

/* A shell command run in `folder`. */
static bool system_in(const char *folder, const char *script) {
	char command[2048];
	snprintf(command, sizeof(command), "cd '%s' && { %s; }", folder, script);
	return system(command) == 0;
}

static void trash(void) {
	char *escaped = path_escape("/a b/c%d/é");
	CHECK(strcmp(escaped, "/a%20b/c%25d/%C3%A9") == 0);
	free(escaped);
	char *back = path_unescape("/a%20b/c%25d/%C3%A9%zz%4");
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
	CHECK(symlink(dir, other) == 0);
	CHECK(trash_put(path, &stored, NULL, 1700000002));
	CHECK(!exists(path));
	free(stored);
	snprintf(other, sizeof(other), "%s/link", dir);
	CHECK(symlink("/nowhere/at/all", other) == 0);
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
	/* In the trash, two of a name stay each itself from reading to reading. */
	struct folder before, after;
	CHECK(folder_read_trash(&before) && folder_read_trash(&after));
	uint32_t were[8] = {0};
	for (size_t i = 0; i < before.count && i < 8; i++) {
		were[i] = before.entries[i].id;
	}
	folder_sort(&after, SORT_NAME, true);
	folder_merge(&after, &before);
	for (size_t i = 0; i < before.count && i < 8; i++) {
		long at = folder_find_id(&after, were[i]);
		CHECK(at >= 0 && strcmp(after.entries[at].stored, before.entries[i].stored) == 0);
	}
	folder_free(&before);
	folder_free(&after);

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
	/* Folders in a tree that may not be written to, or even read, as a Go module
	 * cache has them, do not keep it from being deleted. */
	snprintf(path, sizeof(path), "%s/work", root);
	snprintf(other, sizeof(other), "%s/work/module/pkg/deep", root);
	CHECK(system_in(path, "mkdir -p module/pkg/deep module/shut/in && echo x >module/pkg/deep/file && "
		"echo y >module/shut/in/file && chmod 555 module/pkg/deep module/pkg && chmod 0 module/shut"));
	snprintf(other, sizeof(other), "%s/work/module", root);
	CHECK(trash_put(other, &stored, NULL, 1700000005));
	free(stored);
	CHECK(trash_empty() == 1);
	CHECK(!trash_has_entries());
	snprintf(path, sizeof(path), "%s/Trash/files/link", data);
	CHECK(!exists(path));
	/* What cannot be removed keeps its info file, to be listed by; an info
	 * file with nothing to go with it goes. (Root removes anything: nothing to
	 * try then.) */
	if (getuid() != 0) {
		touch(root, "stuck", "x");
		snprintf(path, sizeof(path), "%s/stuck", root);
		CHECK(trash_put(path, &stored, NULL, 1700000005));
		free(stored);
		touch(data, "Trash/info/orphan.trashinfo", "[Trash Info]\nPath=orphan\n");
		snprintf(path, sizeof(path), "%s/Trash/files", data);
		CHECK(chmod(path, 0500) == 0);
		CHECK(trash_empty() == 0);
		CHECK(trash_has_entries());
		snprintf(other, sizeof(other), "%s/Trash/info/stuck.trashinfo", data);
		CHECK(exists(other));
		snprintf(other, sizeof(other), "%s/Trash/info/orphan.trashinfo", data);
		CHECK(!exists(other));
		CHECK(chmod(path, 0700) == 0);
		CHECK(trash_empty() == 1);
		CHECK(!trash_has_entries());
	}

	/* Another filesystem has a trash of its own, at its top. The one on
	 * /dev/shm is the user's own there: only what is made here is removed. */
	struct stat here, there;
	if (stat(root, &here) == 0 && stat("/dev/shm", &there) == 0 && here.st_dev != there.st_dev &&
			access("/dev/shm", W_OK) == 0) {
		char shm[] = "/dev/shm/tw-files-trash.XXXXXX";
		if (mkdtemp(shm) != NULL) {
			char name[64], trash_dir[256], far[32], dangling[32], aside[32];
			/* Names nothing else in that trash has. */
			snprintf(far, sizeof(far), "far-%ld", (long)getpid());
			snprintf(dangling, sizeof(dangling), "dangling-%ld", (long)getpid());
			snprintf(aside, sizeof(aside), "aside-%ld", (long)getpid());
			touch(shm, far, "far");
			snprintf(path, sizeof(path), "%s/%s", shm, far);
			CHECK(trash_put(path, &stored, NULL, 1700000005));
			CHECK(stored != NULL && strcmp(stored, far) == 0);
			free(stored);
			snprintf(name, sizeof(name), ".Trash-%u", (unsigned)getuid());
			snprintf(trash_dir, sizeof(trash_dir), "/dev/shm/%s", name);
			snprintf(path, sizeof(path), "%s/files/%s", trash_dir, far);
			CHECK(exists(path));
			snprintf(path, sizeof(path), "%s/info/%s.trashinfo", trash_dir, far);
			/* Its path is from the top of that filesystem, not absolute. */
			CHECK(strstr(slurp(path), "Path=tw-files-trash.") != NULL);
			snprintf(path, sizeof(path), "%s/Trash/files/%s", data, far);
			CHECK(!exists(path));
			/* A link is trashed from where it is, whatever it points at. */
			snprintf(path, sizeof(path), "%s/%s", shm, dangling);
			CHECK(symlink("/nonexistent/target", path) == 0);
			CHECK(trash_put(path, &stored, NULL, 1700000006));
			CHECK(stored != NULL && strcmp(stored, dangling) == 0);
			free(stored);
			snprintf(path, sizeof(path), "%s/info/%s.trashinfo", trash_dir, dangling);
			CHECK(strstr(slurp(path), "Path=tw-files-trash.") != NULL);
			snprintf(path, sizeof(path), "%s/%s", shm, aside);
			CHECK(symlink(root, path) == 0); /* to a folder on the other device */
			CHECK(trash_put(path, &stored, NULL, 1700000007));
			CHECK(stored != NULL && strcmp(stored, aside) == 0);
			free(stored);
			snprintf(path, sizeof(path), "%s/info/%s.trashinfo", trash_dir, aside);
			CHECK(strstr(slurp(path), "Path=tw-files-trash.") != NULL);
			const char *made[] = {far, dangling, aside};
			for (size_t i = 0; i < sizeof(made) / sizeof(made[0]); i++) {
				snprintf(path, sizeof(path), "%s/files/%s", trash_dir, made[i]);
				unlink(path);
				snprintf(path, sizeof(path), "%s/info/%s.trashinfo", trash_dir, made[i]);
				unlink(path);
			}
			/* These go only if nothing else is in them. */
			const char *folders[] = {"/files", "/info", ""};
			for (size_t i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) {
				snprintf(path, sizeof(path), "%s%s", trash_dir, folders[i]);
				rmdir(path);
			}
			snprintf(path, sizeof(path), "rm -rf '%s'", shm);
			if (system(path) != 0) {
				failures++;
			}
		}
	}
	trash_test_home(NULL);

	/* A mounted filesystem's trash, where anyone who writes there can have made
	 * one first: with files/ or info/ a link, it is not one. The mount is a folder
	 * here, from a list of mounts of the test's own. */
	char mount[600], mounts[600], victim[600], trash_dir[700], line[1300];
	snprintf(mount, sizeof(mount), "%s/drive", root);
	snprintf(victim, sizeof(victim), "%s/victim", root);
	snprintf(mounts, sizeof(mounts), "%s/mountinfo", root);
	snprintf(trash_dir, sizeof(trash_dir), "%s/.Trash-%u", mount, (unsigned)getuid());
	mkdir(mount, 0755);
	mkdir(victim, 0755);
	mkdir(trash_dir, 0700);
	snprintf(line, sizeof(line), "1 1 0:1 / %s rw - tmpfs tmpfs rw\n", mount);
	touch(root, "mountinfo", line);
	/* Both are put back after: the machine's own mounts are never read. */
	char *old_mounts = getenv("TW_MOUNTINFO"), *old_data = getenv("XDG_DATA_HOME");
	old_mounts = old_mounts != NULL ? strdup(old_mounts) : NULL;
	old_data = old_data != NULL ? strdup(old_data) : NULL;
	setenv("TW_MOUNTINFO", mounts, 1);
	setenv("XDG_DATA_HOME", data, 1);
	const char *linked[] = {"files", "info"};
	for (int i = 0; i < 2; i++) {
		touch(victim, "thesis.txt.trashinfo", "[Trash Info]\nPath=thesis\n");
		snprintf(path, sizeof(path), "%s/%s", trash_dir, linked[i]);
		CHECK(symlink(victim, path) == 0);
		snprintf(other, sizeof(other), "%s/%s", trash_dir, linked[1 - i]);
		mkdir(other, 0700);
		struct trashed *theirs;
		CHECK(trash_list(&theirs) == 0);
		trash_list_free(theirs, 0);
		CHECK(!trash_has_entries());
		CHECK(trash_empty() == 0);
		snprintf(other, sizeof(other), "%s/thesis.txt.trashinfo", victim);
		CHECK(exists(other));
		CHECK(unlink(path) == 0);
		snprintf(other, sizeof(other), "%s/%s", trash_dir, linked[1 - i]);
		CHECK(rmdir(other) == 0);
	}
	/* Made right, it is emptied. */
	snprintf(path, sizeof(path), "%s/files", trash_dir);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/info", trash_dir);
	mkdir(path, 0700);
	touch(trash_dir, "files/mine", "x");
	touch(trash_dir, "info/mine.trashinfo", "[Trash Info]\nPath=mine\n");
	CHECK(trash_has_entries());
	CHECK(trash_empty() == 1);
	CHECK(!trash_has_entries());
	/* What a drive's trash holds may be made to do harm. Names that would be
	 * the trash itself, or all of it, are none; and an info file that is a pipe,
	 * which would be waited for, is not read. Emptying takes them all. */
	touch(trash_dir, "files/mine", "x");
	touch(trash_dir, "info/mine.trashinfo", "[Trash Info]\nPath=mine\n");
	touch(trash_dir, "info/..trashinfo", "[Trash Info]\nPath=holiday.jpg\n");
	touch(trash_dir, "info/...trashinfo", "[Trash Info]\nPath=holiday.jpg\n");
	char pipe_info[1200];
	snprintf(pipe_info, sizeof(pipe_info), "%s/info/pipe.trashinfo", trash_dir);
	CHECK(mkfifo(pipe_info, 0600) == 0);
	struct trashed *made_up;
	size_t made_up_count = trash_list(&made_up);
	CHECK(made_up_count == 1 && strcmp(made_up[0].name, "mine") == 0);
	trash_list_free(made_up, made_up_count);
	CHECK(trash_empty() == 1);
	CHECK(!trash_has_entries() && !exists(pipe_info));
	snprintf(pipe_info, sizeof(pipe_info), "%s/info/..trashinfo", trash_dir);
	CHECK(!exists(pipe_info));
	if (old_mounts != NULL) {
		setenv("TW_MOUNTINFO", old_mounts, 1);
	} else {
		unsetenv("TW_MOUNTINFO");
	}
	if (old_data != NULL) {
		setenv("XDG_DATA_HOME", old_data, 1);
	} else {
		unsetenv("XDG_DATA_HOME");
	}
	free(old_mounts);
	free(old_data);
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
static int folder_answer = -1; /* for a folder that is taken, if it differs */
static int jobs_over;
static struct step *job_done, *job_undo;
static size_t job_done_count, job_undo_count;

/* Another program making a name while a job is half way to it. These stand in
 * for calls a copy makes on the way, a file's after its bytes and a link's
 * before it is made, and the job's child, which is this program, makes the file
 * `appears` names there. */
static const char *appears;

static void appear(void) {
	FILE *file = appears != NULL ? fopen(appears, "w") : NULL;
	if (file != NULL) {
		fputs("theirs", file);
		fclose(file);
	}
	appears = NULL;
}

int futimens(int fd, const struct timespec times[2]) {
	appear();
	return (int)syscall(SYS_utimensat, fd, NULL, times, 0);
}

ssize_t readlink(const char *path, char *buffer, size_t size) {
	appear();
	return syscall(SYS_readlinkat, AT_FDCWD, path, buffer, size);
}

/* A drive that stops answering half way through a listing: the folder that is
 * `flaky` fails once, after the first name in it. */
static struct stat flaky;
static bool flaky_given;

struct dirent *readdir(DIR *dir) {
	static struct dirent *(*next)(DIR *);
	if (next == NULL) {
		*(void **)&next = dlsym(RTLD_NEXT, "readdir64");
	}
	struct stat info;
	bool this = flaky.st_ino != 0 && fstat(dirfd(dir), &info) == 0 && info.st_dev == flaky.st_dev &&
		info.st_ino == flaky.st_ino;
	if (this && flaky_given) {
		flaky.st_ino = 0;
		errno = EIO;
		return NULL;
	}
	struct dirent *item = next(dir);
	flaky_given = flaky_given || (this && item != NULL && item->d_name[0] != '.');
	return item;
}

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
	job_answer(folder && folder_answer >= 0 ? (enum answer)folder_answer : next_answer);
}

static void on_error(const char *what, const char *why) {
	(void)what;
	(void)why;
	errors++;
}

static void *finished_owner, *dropped_owner;
static int dropped_count;

static void on_dropped(void *owner) {
	dropped_owner = owner;
	dropped_count++;
}

static void on_finished(void *owner, bool cancelled, struct step *done, size_t done_count,
		struct step *undo, size_t undo_count) {
	finished_owner = owner;
	job_over = true;
	jobs_over++;
	job_cancelled = cancelled;
	steps_free(job_done, job_done_count);
	steps_free(job_undo, job_undo_count);
	job_done = done;
	job_done_count = done_count;
	job_undo = undo;
	job_undo_count = undo_count;
}

/* For waits on something that ends: whether it is still within `seconds` of
 * `since`, which starts as zero. A time, not a number of turns: each turn is
 * as short or as long as what comes, and on a loaded machine a disk takes its
 * time. */
static bool within(struct timespec *since, int seconds) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (since->tv_sec == 0 && since->tv_nsec == 0) {
		*since = now;
	}
	return now.tv_sec - since->tv_sec < seconds;
}

/* Reads from the jobs until `over` of them have ended. */
static void finish_jobs(int over) {
	for (struct timespec since = {0}; jobs_over < over && within(&since, 60);) {
		struct pollfd wait = {job_fd(), POLLIN, 0};
		if (wait.fd >= 0) {
			poll(&wait, 1, 20);
		}
		job_ready();
	}
}

/* Runs steps to the end. */
static void run(struct step *steps, size_t count) {
	static const struct job_events events = {.progress = on_progress, .conflict = on_conflict,
		.error = on_error, .finished = on_finished, .dropped = on_dropped};
	job_events_set(&events);
	job_over = false;
	conflicts = errors = 0;
	CHECK(job_start(steps, count, NULL));
	for (struct timespec since = {0}; !job_over && within(&since, 60);) {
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

	/* Removing a folder: one that may be listed but not entered, with a folder
	 * in it, goes at the first try; and a flag that is set ends it. */
	snprintf(c, sizeof(c), "%s/closed", a);
	mkdir(c, 0700);
	snprintf(c, sizeof(c), "%s/closed/in", a);
	mkdir(c, 0700);
	snprintf(c, sizeof(c), "%s/closed", a);
	chmod(c, 0600);
	static volatile sig_atomic_t stop = 1;
	file_remove_stop(&stop);
	errno = 0;
	CHECK(!file_remove_tree(c) && errno == ECANCELED && exists(c));
	stop = 0;
	CHECK(file_remove_tree(c) && !exists(c));
	file_remove_stop(NULL);

	/* A file that says it is empty and is not, as all of /proc does. */
	snprintf(c, sizeof(c), "%s/version", b);
	run(one(STEP_COPY, "/proc/version", c), 1);
	CHECK(errors == 0 && exists(c) && strncmp(slurp(c), "Linux", 5) == 0);

	/* A move that is a copy and a delete, onto a folder that is there. What was
	 * written to or came meanwhile is not in the copy, and is not deleted. */
	char moved[1100], into[1100];
	snprintf(moved, sizeof(moved), "%s/busy", a);
	snprintf(into, sizeof(into), "%s/busy", b);
	mkdir(moved, 0755);
	mkdir(into, 0755);
	touch(moved, "log", "early");
	snprintf(c, sizeof(c), "%s/log", moved);
	appears = c;
	next_answer = ANSWER_REPLACE;
	run(one(STEP_MOVE, moved, into), 1);
	appears = NULL;
	CHECK(errors == 1 && !job_cancelled && strcmp(slurp(c), "theirs") == 0);
	snprintf(c, sizeof(c), "%s/log", into);
	CHECK(strcmp(slurp(c), "early") == 0);
	snprintf(c, sizeof(c), "%s/busy/new", a);
	appears = c;
	run(one(STEP_MOVE, moved, into), 1);
	appears = NULL;
	char came[1200];
	snprintf(came, sizeof(came), "%s/new", into);
	CHECK(exists(c) || exists(came)); /* listed in time to be moved, or left */
	snprintf(c, sizeof(c), "%s/log", moved);
	CHECK(!exists(c));
	run(one(STEP_DELETE, into, NULL), 1);
	run(one(STEP_DELETE, moved, NULL), 1);
	CHECK(errors == 0);
	next_answer = ANSWER_SKIP;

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

	/* A name as long as a name may be: another is made of it that still fits,
	 * cut between characters, and the file is copied all the same. */
	char longest[256], accented[256];
	memset(longest, 'n', 250);
	strcpy(longest + 250, ".text");
	for (int i = 0; i < 125; i++) {
		memcpy(accented + 2 * i, "\303\251", 2);
	}
	accented[250] = '\0';
	touch(a, longest, "long");
	touch(a, accented, "long");
	unique = name_unique(a, longest, false);
	CHECK(unique != NULL && strlen(unique) == 255 && strcmp(unique + 241, " (copy 1).text") == 0);
	free(unique);
	unique = name_unique(a, accented, false);
	CHECK(unique != NULL && strlen(unique) <= 255 && strcmp(unique + strlen(unique) - 9, " (copy 1)") == 0 &&
		(strlen(unique) - 9) % 2 == 0);
	free(unique);
	unique = name_unique(a, longest, true);
	CHECK(unique != NULL && strlen(unique) == 255 && strncmp(unique, "link to nnn", 11) == 0);
	free(unique);
	snprintf(c, sizeof(c), "%s/%s", a, longest);
	char there[1400];
	snprintf(there, sizeof(there), "%s/%s", b, longest);
	run(one(STEP_COPY, c, there), 1);
	CHECK(errors == 0 && !job_cancelled && exists(there) && strcmp(slurp(there), "long") == 0);

	/* Escaped separators and literal percent escapes survive the job pipe. */
	touch(a, "one %20\nfile", "copy");
	snprintf(c, sizeof(c), "%s/one %%20\nfile", a);
	snprintf(there, sizeof(there), "%s/new %%20\nfile", b);
	run(one(STEP_COPY, c, there), 1);
	CHECK(job_done_count == 1 && job_done[0].a && job_done[0].b &&
		strcmp(job_done[0].a, c) == 0 && strcmp(job_done[0].b, there) == 0 && job_done[0].c == NULL);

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
	CHECK(symlink("f1", c) == 0);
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
	/* One with the longest of names too, also when the trash has one of that
	 * name: it is kept there under a shorter one and comes back as it was. */
	snprintf(c, sizeof(c), "%s/%s", a, longest);
	for (int round = 0; round < 2; round++) {
		touch(a, longest, round == 0 ? "first" : "second");
		run(one(STEP_TRASH, c, NULL), 1);
		CHECK(errors == 0 && !exists(c) && job_undo_count == 1 && job_undo[0].kind == STEP_RESTORE);
	}
	undo = job_undo;
	undo_count = job_undo_count;
	job_undo = NULL;
	job_undo_count = 0;
	run(undo, undo_count);
	CHECK(errors == 0 && exists(c) && strcmp(slurp(c), "second") == 0);
	unlink(c);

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
	CHECK(errors == 1 && exists(c) && job_undo_count == 0);
	/* Once it is empty it is taken away, and that can be redone. */
	snprintf(target, sizeof(target), "%s/newdir/keep", a);
	unlink(target);
	run(one(STEP_RMDIR, c, NULL), 1);
	CHECK(errors == 0 && !exists(c) && job_undo_count == 1 && job_undo[0].kind == STEP_MKDIR);
	undo = job_undo;
	undo_count = job_undo_count;
	job_undo = NULL;
	job_undo_count = 0;
	run(undo, undo_count);
	CHECK(errors == 0 && exists(c) && job_undo_count == 1 && job_undo[0].kind == STEP_RMDIR);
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

	/* A move onto a folder that is there, with a file in it skipped: what was
	 * skipped stays where it was, and only what moved is gone. */
	for (int all = 0; all < 2; all++) {
		char from[1100], onto[1100];
		snprintf(from, sizeof(from), "%s/skip%d", a, all);
		snprintf(onto, sizeof(onto), "%s/skip%d", b, all);
		mkdir(from, 0755);
		mkdir(onto, 0755);
		snprintf(c, sizeof(c), "%s/sub", from);
		mkdir(c, 0755);
		snprintf(c, sizeof(c), "%s/sub", onto);
		mkdir(c, 0755);
		touch(from, "moved", "moved");
		touch(from, "same", "from");
		touch(from, "sub/same", "from");
		touch(from, "sub/moved", "moved");
		touch(onto, "same", "onto");
		touch(onto, "sub/same", "onto");
		folder_answer = ANSWER_REPLACE;
		next_answer = all != 0 ? ANSWER_SKIP_ALL : ANSWER_SKIP;
		run(one(STEP_MOVE, from, onto), 1);
		folder_answer = -1;
		snprintf(c, sizeof(c), "%s/same", from);
		CHECK(exists(c) && strcmp(slurp(c), "from") == 0);
		snprintf(c, sizeof(c), "%s/sub/same", from);
		CHECK(exists(c) && strcmp(slurp(c), "from") == 0);
		snprintf(c, sizeof(c), "%s/same", onto);
		CHECK(strcmp(slurp(c), "onto") == 0);
		snprintf(c, sizeof(c), "%s/sub/same", onto);
		CHECK(strcmp(slurp(c), "onto") == 0);
		snprintf(c, sizeof(c), "%s/moved", onto);
		CHECK(strcmp(slurp(c), "moved") == 0);
		snprintf(c, sizeof(c), "%s/moved", from);
		CHECK(!exists(c));
		/* "Skip All" answered before the folder inside is reached skips that
		 * too, in whichever order they come: its file is in one place. */
		char left[1100];
		snprintf(left, sizeof(left), "%s/sub/moved", from);
		snprintf(c, sizeof(c), "%s/sub/moved", onto);
		CHECK(exists(left) != exists(c) && (all != 0 || exists(c)));
		CHECK(errors == 0 && !job_cancelled);
	}

	/* A folder is not replaced by something that is inside it, which would go
	 * with it: x/x moved or copied onto x. */
	char nest[1100], inner[1100];
	snprintf(nest, sizeof(nest), "%s/x", a);
	mkdir(nest, 0755);
	touch(nest, "x", "inner");
	touch(nest, "other", "other");
	snprintf(inner, sizeof(inner), "%s/x/x", a);
	for (int copy = 0; copy < 2; copy++) {
		next_answer = ANSWER_REPLACE;
		run(one(copy != 0 ? STEP_COPY : STEP_MOVE, inner, nest), 1);
		CHECK(errors == 1 && exists(inner) && strcmp(slurp(inner), "inner") == 0);
		snprintf(c, sizeof(c), "%s/other", nest);
		CHECK(exists(c));
	}
	/* Into itself by another name, through a link: refused too. */
	char alias[1100];
	snprintf(alias, sizeof(alias), "%s/alias", a);
	CHECK(symlink("x", alias) == 0);
	snprintf(c, sizeof(c), "%s/alias/deeper", a);
	run(one(STEP_COPY, nest, c), 1);
	CHECK(errors == 1 && !exists(c));

	/* A file is not replaced by a link that leads to it, which would be left
	 * leading to itself; by a relative link too. */
	char real[1100], lead[1100];
	snprintf(real, sizeof(real), "%s/real", b);
	snprintf(lead, sizeof(lead), "%s/real", a);
	touch(b, "real", "precious");
	CHECK(symlink("../dst/real", lead) == 0);
	for (int copy = 0; copy < 2; copy++) {
		next_answer = ANSWER_REPLACE;
		run(one(copy != 0 ? STEP_COPY : STEP_MOVE, lead, real), 1);
		CHECK(errors == 1 && lstat(real, &info) == 0 && S_ISREG(info.st_mode) &&
			strcmp(slurp(real), "precious") == 0 && lstat(lead, &info) == 0);
	}
	/* Nor is a link replaced by itself, which would go before it was copied. */
	snprintf(c, sizeof(c), "%s/alias-of-src", root);
	CHECK(symlink("src", c) == 0);
	snprintf(c, sizeof(c), "%s/alias-of-src/real", root);
	next_answer = ANSWER_REPLACE;
	run(one(STEP_COPY, lead, c), 1);
	CHECK(errors == 1 && lstat(lead, &info) == 0 && S_ISLNK(info.st_mode));

	/* A folder is never removed for a file or a link of its name, whatever
	 * the answer. */
	char file[1100], folder[1100], kept[1100];
	snprintf(folder, sizeof(folder), "%s/notes", b);
	mkdir(folder, 0755);
	touch(folder, "diary", "years");
	snprintf(kept, sizeof(kept), "%s/diary", folder);
	for (int i = 0; i < 8; i++) {
		snprintf(file, sizeof(file), "%s/notes", a);
		unlink(file);
		if ((i & 4) != 0) {
			CHECK(symlink("late", file) == 0);
		} else {
			touch(a, "notes", "short");
		}
		next_answer = (i & 2) != 0 ? ANSWER_REPLACE_ALL : ANSWER_REPLACE;
		run(one((i & 1) != 0 ? STEP_COPY : STEP_MOVE, file, folder), 1);
		CHECK(errors == 1 && !conflict_was_folder && lstat(file, &info) == 0 && exists(kept) &&
			strcmp(slurp(kept), "years") == 0);
	}
	/* Nor a file by the folder it is in, moved or copied into itself. */
	char outer[1100], sub[1100], same_name[1100];
	snprintf(outer, sizeof(outer), "%s/F", a);
	snprintf(sub, sizeof(sub), "%s/F/sub", a);
	snprintf(same_name, sizeof(same_name), "%s/F/sub/F", a);
	mkdir(outer, 0755);
	mkdir(sub, 0755);
	touch(sub, "F", "precious");
	for (int copy = 0; copy < 2; copy++) {
		next_answer = ANSWER_REPLACE;
		run(one(copy != 0 ? STEP_COPY : STEP_MOVE, outer, same_name), 1);
		CHECK(errors == 1 && exists(same_name) && strcmp(slurp(same_name), "precious") == 0);
	}

	/* A listing that fails is not a folder's end: a move that is a copy and a
	 * delete keeps the source, of which not all was seen. (Onto a folder that
	 * is there is such a move on any filesystem.) */
	char from[1100], onto[1100];
	snprintf(from, sizeof(from), "%s/flaky", a);
	snprintf(onto, sizeof(onto), "%s/flaky", b);
	mkdir(from, 0755);
	mkdir(onto, 0755);
	for (char name[] = "f1"; name[1] <= '6'; name[1]++) {
		touch(from, name, name);
	}
	CHECK(stat(from, &flaky) == 0);
	flaky_given = false;
	next_answer = ANSWER_REPLACE;
	run(one(STEP_MOVE, from, onto), 1);
	flaky.st_ino = 0;
	CHECK(errors == 1 && job_done_count == 0);
	for (char name[] = "f1"; name[1] <= '6'; name[1]++) {
		snprintf(c, sizeof(c), "%s/%s", from, name);
		CHECK(exists(c));
	}

	/* A name that is taken while a file or a link is being copied to it was not
	 * asked about: what is there stays. */
	touch(a, "late", "mine");
	snprintf(c, sizeof(c), "%s/late", a);
	snprintf(target, sizeof(target), "%s/late", b);
	appears = target;
	run(one(STEP_COPY, c, target), 1);
	appears = NULL;
	CHECK(errors == 1 && job_done_count == 0 && strcmp(slurp(target), "theirs") == 0);
	snprintf(c, sizeof(c), "%s/late-link", a);
	CHECK(symlink("late", c) == 0);
	snprintf(target, sizeof(target), "%s/late-link", b);
	appears = target;
	run(one(STEP_COPY, c, target), 1);
	appears = NULL;
	CHECK(errors == 1 && job_done_count == 0 && strcmp(slurp(target), "theirs") == 0);

	/* A job started while one runs waits its turn, and both are told. */
	char q1[1100], q2[1100];
	snprintf(q1, sizeof(q1), "%s/q1", a);
	snprintf(q2, sizeof(q2), "%s/q2", a);
	touch(a, "q1", "1");
	touch(a, "q2", "2");
	jobs_over = 0;
	CHECK(job_start(one(STEP_DELETE, q1, NULL), 1, NULL));
	CHECK(job_start(one(STEP_DELETE, q2, NULL), 1, NULL));
	for (struct timespec since = {0}; job_busy() && within(&since, 60);) {
		struct pollfd wait = {job_fd(), POLLIN, 0};
		if (wait.fd >= 0) {
			poll(&wait, 1, 20);
		}
		job_ready();
	}
	CHECK(!job_busy() && jobs_over == 2 && !exists(q1) && !exists(q2));
	/* Each is known by what it was started with; the one running can be ended
	 * alone, and those waiting go on. The gate holds the work back. */
	char gate[1100];
	snprintf(gate, sizeof(gate), "%s/gate", root);
	setenv("TW_FILES_JOB_GATE", gate, 1);
	touch(a, "q1", "1");
	touch(a, "q2", "2");
	int first, second;
	jobs_over = 0;
	CHECK(job_start(one(STEP_DELETE, q1, NULL), 1, &first));
	CHECK(job_start(one(STEP_DELETE, q2, NULL), 1, &second));
	CHECK(job_owner() == &first && job_waiting() == 1);
	job_cancel();
	finish_jobs(1);
	CHECK(jobs_over == 1 && finished_owner == &first && job_cancelled && exists(q1));
	CHECK(job_owner() == &second && job_waiting() == 0);
	touch(root, "gate", "");
	finish_jobs(2);
	CHECK(!job_busy() && jobs_over == 2 && finished_owner == &second && !job_cancelled && !exists(q2));
	/* All of them ended: each owner is handed back at once. */
	unlink(gate);
	touch(a, "q2", "2");
	CHECK(job_start(one(STEP_DELETE, q1, NULL), 1, &first));
	CHECK(job_start(one(STEP_DELETE, q2, NULL), 1, &second));
	dropped_owner = NULL;
	dropped_count = 0;
	job_cancel_all();
	CHECK(dropped_count == 2 && dropped_owner == &first && job_waiting() == 0);
	finish_jobs(3);
	CHECK(!job_busy() && finished_owner == NULL && exists(q1) && exists(q2));
	unsetenv("TW_FILES_JOB_GATE");

	steps_free(job_done, job_done_count);
	steps_free(job_undo, job_undo_count);
	job_done = job_undo = NULL;
	job_done_count = job_undo_count = 0;
	snprintf(a, sizeof(a), "rm -rf '%s'", root);
	if (system(a) != 0) {
		failures++;
	}
}

/* --- Pictures, types, thumbnails and icons ------------------------------------------- */

static struct image *solid(int width, int height, uint32_t colour) {
	struct image *image = image_new(width, height);
	for (int i = 0; image != NULL && i < width * height; i++) {
		image->pixels[i] = colour;
	}
	return image;
}

static void write_text(const char *folder, const char *name, const char *text) {
	touch(folder, name, text);
}

static void images(void) {
	char root[] = "/tmp/tw-files-images.XXXXXX";
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	char path[600];
	snprintf(path, sizeof(path), "%s/a.png", root);
	struct image *red = solid(40, 20, 0xffff0000);
	red->pixels[0] = 0x00000000; /* a clear corner */
	const char *keys[] = {"Thumb::MTime", "Thumb::URI"};
	const char *values[] = {"1700000000", "file:///x"};
	CHECK(image_save(path, red, keys, values, 2));
	struct image *back = image_load(path);
	CHECK(back != NULL && back->width == 40 && back->height == 20);
	CHECK(back != NULL && back->pixels[0] >> 24 == 0 && back->pixels[1] == 0xffff0000);
	char text[64];
	CHECK(image_text(path, "Thumb::MTime", text, sizeof(text)) && strcmp(text, "1700000000") == 0);
	CHECK(image_text(path, "Thumb::URI", text, sizeof(text)) && strcmp(text, "file:///x") == 0);
	CHECK(!image_text(path, "Thumb::Size", text, sizeof(text)));
	/* Fitted to a box on the longer side, keeping the shape. */
	struct image *fitted = image_fit(back, 10, 10);
	CHECK(fitted != NULL && fitted->width == 10 && fitted->height == 5);
	CHECK(fitted != NULL && fitted->pixels[7] == 0xffff0000);
	struct image *tall = image_fit(back, 80, 80);
	CHECK(tall != NULL && tall->width == 80 && tall->height == 40);
	image_free(tall);
	image_free(fitted);
	image_free(back);
	image_free(red);
	/* What is not a PNG is not loaded, nor a file that is not there. */
	touch(root, "not.png", "hello world, this is not a picture");
	snprintf(path, sizeof(path), "%s/not.png", root);
	CHECK(image_load(path) == NULL);
	CHECK(image_load("/nowhere/at/all.png") == NULL);
	/* One cut short is no picture, and leaves nothing behind (the leak check's). */
	snprintf(path, sizeof(path), "%s/cut.png", root);
	struct image *whole = solid(512, 512, 0xff00ff00);
	CHECK(image_save(path, whole, NULL, NULL, 0));
	image_free(whole);
	struct stat saved;
	CHECK(stat(path, &saved) == 0 && truncate(path, saved.st_size / 2) == 0);
	CHECK(image_load(path) == NULL);
	snprintf(path, sizeof(path), "rm -rf '%s'", root);
	if (system(path) != 0) {
		failures++;
	}
}

static void names_and_types(void) {
	char hex[33];
	thumb_md5("", hex);
	CHECK(strcmp(hex, "d41d8cd98f00b204e9800998ecf8427e") == 0);
	thumb_md5("abc", hex);
	CHECK(strcmp(hex, "900150983cd24fb0d6963f7d28e17f72") == 0);
	thumb_md5("The quick brown fox jumps over the lazy dog", hex);
	CHECK(strcmp(hex, "9e107d9d372bb6826bd81d3542a419d6") == 0);
	/* A message that needs a second block. */
	thumb_md5("12345678901234567890123456789012345678901234567890123456789012345678901234567890", hex);
	CHECK(strcmp(hex, "57edf4a22be3c955ac49da2e2107b67a") == 0);

	char *uri = thumb_uri("/home/dm/my files/é.png");
	CHECK(strcmp(uri, "file:///home/dm/my%20files/%C3%A9.png") == 0);
	free(uri);
	uri = thumb_uri("/a/b!$&'()*+,;=:@c~._-");
	CHECK(strcmp(uri, "file:///a/b!$&'()*+,;=:@c~._-") == 0); /* as GLib leaves them */
	free(uri);
	int pixels;
	CHECK(strcmp(thumb_class(100, &pixels), "normal") == 0 && pixels == 128);
	CHECK(strcmp(thumb_class(128, &pixels), "normal") == 0);
	CHECK(strcmp(thumb_class(129, &pixels), "large") == 0 && pixels == 256);
	CHECK(strcmp(thumb_class(500, &pixels), "x-large") == 0);
	CHECK(strcmp(thumb_class(5000, &pixels), "xx-large") == 0 && pixels == 1024);

	/* A MIME database of the test's own. */
	char root[] = "/tmp/tw-files-mime.XXXXXX";
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	char dir[600];
	snprintf(dir, sizeof(dir), "%s/text", root);
	mkdir(dir, 0755);
	write_text(root, "globs2",
		"# comment\n50:image/png:*.png\n50:application/x-compressed-tar:*.tar.gz\n"
		"50:application/gzip:*.gz\n50:text/x-makefile:Makefile\n"
		/* As the system's lists them: a glob that minds case, and again without the flag. */
		"50:text/x-c++src:*.C:cs\n50:text/x-c++src:*.C\n50:text/x-csrc:*.c:cs\n50:text/x-csrc:*.c\n"
		"10:text/plain:*.txt\n50:image/jpeg:*.jpg:cs\n"
		"10:text/x-readme:readme*\n50:text/markdown:*.md\n");
	write_text(root, "subclasses", "text/x-csrc text/plain\napplication/x-compressed-tar application/gzip\n");
	write_text(root, "icons", "application/x-compressed-tar:package-x-generic\n");
	write_text(root, "generic-icons", "image/png:image-x-generic\ntext/plain:text-x-generic\n");
	write_text(root, "text/plain.xml",
		"<?xml version=\"1.0\"?>\n<mime-type>\n  <comment>Plain text &amp; more</comment>\n"
		"  <comment xml:lang=\"de\">Klartext</comment>\n</mime-type>\n");
	/* A user's globs and empty subclasses still leave the system's in use. */
	char own[700], both[1400];
	snprintf(own, sizeof(own), "%s/own", root);
	mkdir(own, 0755);
	/* Cross two growth boundaries and leave the last line unterminated. */
	char large[18000];
	memset(large, 'a', sizeof(large));
	large[0] = '#';
	strcpy(large + sizeof(large) - 32, "\n50:text/x-local:*.local");
	write_text(own, "globs2", large);
	write_text(own, "subclasses", "");
	snprintf(both, sizeof(both), "%s:%s", own, root);
	mime_test_root(both);
	CHECK(strcmp(mime_of_name("test.local"), "text/x-local") == 0);
	CHECK(strcmp(mime_of_name("photo.png"), "image/png") == 0);
	CHECK(mime_is_a("text/x-csrc", "text/plain"));
	mime_close();
	mime_test_root(root);
	CHECK(strcmp(mime_of_name("photo.PNG"), "image/png") == 0); /* case does not matter */
	CHECK(strcmp(mime_of_name("backup.tar.gz"), "application/x-compressed-tar") == 0); /* the longer */
	CHECK(strcmp(mime_of_name("file.gz"), "application/gzip") == 0);
	CHECK(strcmp(mime_of_name("Makefile"), "text/x-makefile") == 0);
	CHECK(strcmp(mime_of_name("makefile"), "text/x-makefile") == 0);
	CHECK(strcmp(mime_of_name("photo.JPG"), "application/octet-stream") == 0); /* case sensitive */
	CHECK(strcmp(mime_of_name("photo.jpg"), "image/jpeg") == 0);
	CHECK(strcmp(mime_of_name("module.cppm"), "text/x-c++src") == 0); /* a C++ module interface: no glob yet */
	CHECK(strcmp(mime_of_name("module.CPPM"), "text/x-c++src") == 0);
	CHECK(strcmp(mime_of_name("x.c"), "text/x-csrc") == 0);
	CHECK(strcmp(mime_of_name("x.C"), "text/x-c++src") == 0);
	/* The heavier glob, however long the lighter one. */
	CHECK(strcmp(mime_of_name("README"), "text/x-readme") == 0);
	CHECK(strcmp(mime_of_name("README.md"), "text/markdown") == 0);
	CHECK(strcmp(mime_of_name("readme.png"), "image/png") == 0);
	CHECK(strcmp(mime_of_name("no-such-glob"), "application/octet-stream") == 0);
	CHECK(strcmp(mime_comment("text/plain"), "Plain text & more") == 0);
	CHECK(strcmp(mime_comment("image/png"), "image/png") == 0); /* unknown: the type itself */
	CHECK(mime_is_a("text/x-csrc", "text/plain") && mime_is_a("text/x-foo", "text/plain") &&
		!mime_is_a("image/png", "text/plain") && mime_is_a("image/png", "application/octet-stream"));
	const char *icons[16];
	size_t count = mime_icon_names("application/x-compressed-tar", icons, 16);
	CHECK(count >= 3 && strcmp(icons[0], "package-x-generic") == 0 &&
		strcmp(icons[1], "application-x-compressed-tar") == 0);
	count = mime_icon_names("text/x-csrc", icons, 16);
	CHECK(count >= 3 && strcmp(icons[0], "text-x-csrc") == 0 && strcmp(icons[1], "text-plain") == 0 &&
		strcmp(icons[count - 2], "text-x-generic") == 0);
	/* By mode, name and, failing both, content. */
	CHECK(strcmp(mime_of_file(NULL, "d", S_IFDIR | 0755), "inode/directory") == 0);
	char work[600];
	snprintf(work, sizeof(work), "%s/work", root);
	mkdir(work, 0755);
	touch(work, "script", "#!/bin/sh\necho hi\n");
	touch(work, "words", "just some words\n");
	touch(work, "empty", "");
	touch(work, "blob", "\1\2\3\0\4");
	snprintf(dir, sizeof(dir), "%s/script", work);
	CHECK(strcmp(mime_of_file(dir, "script", S_IFREG | 0755), "application/x-shellscript") == 0);
	snprintf(dir, sizeof(dir), "%s/words", work);
	CHECK(strcmp(mime_of_file(dir, "words", S_IFREG | 0644), "text/plain") == 0);
	snprintf(dir, sizeof(dir), "%s/empty", work);
	CHECK(strcmp(mime_of_file(dir, "empty", S_IFREG | 0644), "application/x-zerosize") == 0);
	snprintf(dir, sizeof(dir), "%s/blob", work);
	CHECK(strcmp(mime_of_file(dir, "blob", S_IFREG | 0644), "application/octet-stream") == 0);
	CHECK(strcmp(mime_of_file(dir, "x.png", S_IFREG | 0644), "image/png") == 0); /* the name first */
	mime_close();
	mime_test_root(NULL);
	snprintf(dir, sizeof(dir), "rm -rf '%s'", root);
	if (system(dir) != 0) {
		failures++;
	}
}

/* The descriptors to wait on while what is run beside the test finishes. */
static struct {
	int fd;
	void (*ready)(void);
} watched[8];

static void test_watch(int fd, void (*ready)(void)) {
	for (size_t i = 0; i < sizeof(watched) / sizeof(watched[0]); i++) {
		if (watched[i].ready != NULL && watched[i].fd == fd) {
			watched[i].ready = ready;
			return;
		}
	}
	for (size_t i = 0; ready != NULL && i < sizeof(watched) / sizeof(watched[0]); i++) {
		if (watched[i].ready == NULL) {
			watched[i].fd = fd;
			watched[i].ready = ready;
			return;
		}
	}
}

static int changes;
static void on_change(void) {
	changes++;
}

/* Waits until a change is told, or twenty seconds. */
static bool wait_for_change(int before) {
	for (struct timespec since = {0}; changes == before && within(&since, 20);) {
		struct pollfd waits[8];
		size_t count = 0;
		for (size_t i = 0; i < sizeof(watched) / sizeof(watched[0]); i++) {
			if (watched[i].ready != NULL) {
				waits[count++] = (struct pollfd){watched[i].fd, POLLIN, 0};
			}
		}
		poll(waits, count, 10);
		for (size_t i = 0; i < sizeof(watched) / sizeof(watched[0]); i++) {
			if (watched[i].ready != NULL) {
				watched[i].ready();
			}
		}
	}
	return changes != before;
}

static int line_count(const char *path) {
	FILE *file = fopen(path, "r");
	int lines = 0;
	for (int c; file != NULL && (c = fgetc(file)) != EOF;) {
		lines += c == '\n';
	}
	if (file != NULL) {
		fclose(file);
	}
	return lines;
}

static void thumbnails_and_icons(void) {
	char root[] = "/tmp/tw-files-thumbs.XXXXXX";
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	char cache[600], data[600], bin[600], files[600], path[1200], command[1400];
	snprintf(cache, sizeof(cache), "%s/cache", root);
	snprintf(data, sizeof(data), "%s/data", root);
	snprintf(bin, sizeof(bin), "%s/bin", root);
	snprintf(files, sizeof(files), "%s/files", root);
	mkdir(cache, 0755);
	mkdir(data, 0755);
	mkdir(bin, 0755);
	mkdir(files, 0755);
	snprintf(path, sizeof(path), "%s/thumbnailers", data);
	mkdir(path, 0755);
	/* The picture every stand-in makes, 20 wide and 10 high. */
	struct image *made = solid(20, 10, 0xff00ff00);
	snprintf(path, sizeof(path), "%s/made.png", root);
	CHECK(image_save(path, made, NULL, NULL, 0));
	image_free(made);
	/* A thumbnailer that copies it to its output and says it ran; one that
	 * fails; one whose program is not installed. */
	char script[1400];
	snprintf(script, sizeof(script), "#!/bin/sh\necho \"$1 $3\" >>'%s/ran'\ncp '%s/made.png' \"$2\"\n", root, root);
	touch(bin, "make-thumb", script);
	snprintf(path, sizeof(path), "%s/make-thumb", bin);
	chmod(path, 0755);
	snprintf(script, sizeof(script), "#!/bin/sh\necho \"$1\" >>'%s/ran-bad'\nexit 1\n", root);
	touch(bin, "bad-thumb", script);
	snprintf(path, sizeof(path), "%s/bad-thumb", bin);
	chmod(path, 0755);
	snprintf(path, sizeof(path), "%s/thumbnailers", data);
	snprintf(script, sizeof(script),
		"[Thumbnailer Entry]\nTryExec=%s/make-thumb\nExec=%s/make-thumb %%i %%o %%s\nMimeType=image/png;image/gif;\n",
		bin, bin);
	touch(path, "good.thumbnailer", script);
	snprintf(script, sizeof(script),
		"[Thumbnailer Entry]\nExec=%s/bad-thumb %%u %%o\nMimeType=application/x-bad;\n", bin);
	touch(path, "bad.thumbnailer", script);
	/* A code more than once in a word: the word is as long as all of them. */
	snprintf(script, sizeof(script),
		"[Thumbnailer Entry]\nExec=%s/make-thumb %%i%%i%%i%%i%%i%%i%%i%%i%%i%%i%%i%%i %%o %%s\nMimeType=application/x-twice;\n", bin);
	touch(path, "twice.thumbnailer", script);
	touch(path, "missing.thumbnailer",
		"[Thumbnailer Entry]\nTryExec=/nowhere/at/all\nExec=/nowhere/at/all %i %o\nMimeType=video/x-none;\n");
	snprintf(path, sizeof(path), "%s/a b.png", files);
	touch(files, "a b.png", "pretend pixels");
	struct stat info;
	stat(path, &info);

	thumbs_test_dirs(cache, data);
	test_watch(proc_fd(), proc_ready);
	thumbs_init(on_change);
	enum thumb_state state = THUMB_UNKNOWN;
	/* Nothing makes one for this type, nor can one for a type with no program. */
	CHECK(thumb_get(path, "text/plain", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_NONE);
	CHECK(thumb_get(path, "video/x-none", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_NONE);
	/* This does: it is started, and is ready after it ran. */
	int before = changes;
	CHECK(thumb_get(path, "image/png", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_PENDING);
	CHECK(thumbs_busy());
	/* Asked for again while it runs it is not run twice. */
	CHECK(thumb_get(path, "image/png", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_PENDING);
	CHECK(wait_for_change(before));
	CHECK(!thumbs_busy());
	snprintf(command, sizeof(command), "%s/ran", root);
	CHECK(line_count(command) == 1);
	struct image *thumb = thumb_get(path, "image/png", info.st_mtime, info.st_size, 100, &state);
	CHECK(thumb != NULL && thumb->width == 100 && thumb->height == 50); /* fitted to the box */
	image_free(thumb);
	/* It is where, and named as, the standard says; with what says it is current. */
	char hex[33], text[64];
	char *uri = thumb_uri(path);
	thumb_md5(uri, hex);
	snprintf(command, sizeof(command), "%s/thumbnails/normal/%s.png", cache, hex);
	CHECK(access(command, R_OK) == 0);
	CHECK(image_text(command, "Thumb::URI", text, sizeof(text)) && strcmp(text, uri) == 0);
	free(uri);
	snprintf(text, sizeof(text), "%lld", (long long)info.st_mtime);
	char got[64];
	CHECK(image_text(command, "Thumb::MTime", got, sizeof(got)) && strcmp(got, text) == 0);
	CHECK(image_text(command, "Thumb::Size", got, sizeof(got)) && atoll(got) == (long long)info.st_size);
	/* A file that changed has an old thumbnail that is no longer good: made again. */
	before = changes;
	CHECK(thumb_get(path, "image/png", info.st_mtime + 5, info.st_size, 100, &state) == NULL && state == THUMB_PENDING);
	CHECK(wait_for_change(before));
	snprintf(command, sizeof(command), "%s/ran", root);
	CHECK(line_count(command) == 2);
	/* A bigger box takes a bigger thumbnail, kept apart. */
	before = changes;
	CHECK(thumb_get(path, "image/png", info.st_mtime, info.st_size, 200, &state) == NULL && state == THUMB_PENDING);
	CHECK(wait_for_change(before));
	snprintf(command, sizeof(command), "%s/thumbnails/large", cache);
	CHECK(access(command, R_OK) == 0);
	/* The code repeated in one word is filled in whole (the sanitizers see an overflow). */
	before = changes;
	CHECK(thumb_get(path, "application/x-twice", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_PENDING);
	CHECK(wait_for_change(before));
	snprintf(command, sizeof(command), "%s/ran", root);
	CHECK(line_count(command) == 4);
	/* A failure is remembered, and the program not run again. */
	snprintf(path, sizeof(path), "%s/odd.bad", files);
	touch(files, "odd.bad", "x");
	stat(path, &info);
	before = changes;
	CHECK(thumb_get(path, "application/x-bad", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_PENDING);
	CHECK(wait_for_change(before));
	snprintf(command, sizeof(command), "%s/ran-bad", root);
	CHECK(line_count(command) == 1);
	CHECK(thumb_get(path, "application/x-bad", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_NONE);
	CHECK(line_count(command) == 1);
	uri = thumb_uri(path);
	thumb_md5(uri, hex);
	free(uri);
	snprintf(command, sizeof(command), "%s/thumbnails/fail/tw-files/%s.png", cache, hex);
	CHECK(access(command, R_OK) == 0);
	/* Nor is it run again and again where the mark cannot be saved (a folder
	 * stands where it would be written: a full disk, say). */
	snprintf(path, sizeof(path), "%s/unsaved.bad", files);
	touch(files, "unsaved.bad", "x");
	stat(path, &info);
	uri = thumb_uri(path);
	thumb_md5(uri, hex);
	free(uri);
	snprintf(command, sizeof(command), "%s/thumbnails/fail/tw-files/%s.png", cache, hex);
	mkdir(command, 0755);
	before = changes;
	CHECK(thumb_get(path, "application/x-bad", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_PENDING);
	CHECK(wait_for_change(before));
	CHECK(thumb_get(path, "application/x-bad", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_NONE);
	CHECK(!thumbs_busy());
	snprintf(command, sizeof(command), "%s/ran-bad", root);
	CHECK(line_count(command) == 2);
	/* The folder left, it may be tried once more. */
	thumbs_leave();
	before = changes;
	CHECK(thumb_get(path, "application/x-bad", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_PENDING);
	CHECK(wait_for_change(before));
	CHECK(line_count(command) == 3);
	thumbs_leave();
	/* No thumbnail is made of a file in the thumbnail cache. */
	snprintf(path, sizeof(path), "%s/thumbnails/large/%s.png", cache, "0123456789abcdef0123456789abcdef");
	snprintf(command, sizeof(command), "%s/made.png", root);
	struct image *cached = image_load(command);
	CHECK(cached != NULL && image_save(path, cached, NULL, NULL, 0));
	image_free(cached);
	stat(path, &info);
	CHECK(thumb_get(path, "image/png", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_NONE);
	CHECK(!thumbs_busy());
	/* One turned away because too many wait is asked for again later, not
	 * given up for good; and those of a folder left behind are let go, so that
	 * the next one's are made at once. */
	snprintf(path, sizeof(path), "%s/slow-thumb", bin);
	touch(bin, "slow-thumb", "#!/bin/sh\nexec /bin/sleep 20\n");
	chmod(path, 0755);
	thumbs_close();
	snprintf(script, sizeof(script), "[Thumbnailer Entry]\nExec=%s %%i %%o\nMimeType=application/x-slow;\n", path);
	snprintf(path, sizeof(path), "%s/thumbnailers", data);
	touch(path, "slow.thumbnailer", script);
	thumbs_init(on_change);
	int turned_away = 0;
	for (int i = 0; i < 270; i++) {
		char name[32];
		snprintf(name, sizeof(name), "%d.slow", i);
		touch(files, name, "x");
		snprintf(path, sizeof(path), "%s/%s", files, name);
		stat(path, &info);
		CHECK(thumb_get(path, "application/x-slow", info.st_mtime, info.st_size, 100, &state) == NULL);
		turned_away += state == THUMB_NONE;
	}
	CHECK(turned_away == 0 && proc_busy() == 3 + 256);
	thumbs_leave();
	CHECK(proc_busy() == 3 && thumbs_busy());
	CHECK(thumb_get(path, "application/x-slow", info.st_mtime, info.st_size, 100, &state) == NULL &&
		state == THUMB_PENDING && proc_busy() == 4);
	thumbs_cancel();
	/* Giving up on what has not been made leaves nothing behind. */
	snprintf(path, sizeof(path), "%s/b.png", files);
	touch(files, "b.png", "pretend");
	stat(path, &info);
	CHECK(thumb_get(path, "image/png", info.st_mtime, info.st_size, 100, &state) == NULL && state == THUMB_PENDING);
	thumbs_cancel();
	CHECK(!thumbs_busy());
	thumbs_close();
	test_watch(proc_fd(), NULL);
	proc_close();
	thumbs_test_dirs(NULL, NULL);

	/* Icons: a theme that inherits another, the nearest size, hicolor last. */
	char icons[800];
	snprintf(icons, sizeof(icons), "%s/icons", data);
	mkdir(icons, 0755);
	const char *themes[] = {"mine", "parent", "hicolor"};
	for (size_t i = 0; i < 3; i++) {
		snprintf(path, sizeof(path), "%s/%s", icons, themes[i]);
		mkdir(path, 0755);
	}
	snprintf(path, sizeof(path), "%s/mine", icons);
	touch(path, "index.theme",
		"[Icon Theme]\nName=Mine\nInherits=parent\nDirectories=places/16,places/32,scalable/places\n"
		"[places/16]\nSize=16\nType=Fixed\n[places/32]\nSize=32\nType=Fixed\n"
		"[scalable/places]\nSize=64\nMinSize=48\nMaxSize=256\nType=Scalable\n");
	snprintf(path, sizeof(path), "%s/parent", icons);
	touch(path, "index.theme", "[Icon Theme]\nName=Parent\nDirectories=apps/48\n[apps/48]\nSize=48\nType=Fixed\n");
	snprintf(path, sizeof(path), "%s/hicolor", icons);
	touch(path, "index.theme", "[Icon Theme]\nName=Hicolor\nDirectories=apps/48\n[apps/48]\nSize=48\nType=Fixed\n");
	const char *made_dirs[] = {"mine/places", "mine/places/16", "mine/places/32", "mine/scalable",
		"mine/scalable/places", "parent/apps", "parent/apps/48", "hicolor/apps", "hicolor/apps/48"};
	for (size_t i = 0; i < sizeof(made_dirs) / sizeof(made_dirs[0]); i++) {
		snprintf(path, sizeof(path), "%s/%s", icons, made_dirs[i]);
		mkdir(path, 0755);
	}
	struct image *icon_image = solid(8, 8, 0xff0000ff);
	const char *files_to_make[] = {"mine/places/16/folder.png", "mine/places/32/folder.png",
		"mine/scalable/places/folder.svg", "parent/apps/48/tool.png", "hicolor/apps/48/last.png",
		"mine/scalable/places/application-vnd.openxmlformats-officedocument.presentationml.presentation.svg"};
	for (size_t i = 0; i < sizeof(files_to_make) / sizeof(files_to_make[0]); i++) {
		snprintf(path, sizeof(path), "%s/%s", icons, files_to_make[i]);
		if (strstr(files_to_make[i], ".svg") != NULL) {
			touch(icons, files_to_make[i], "<svg/>");
		} else {
			CHECK(image_save(path, icon_image, NULL, NULL, 0));
		}
	}
	image_free(icon_image);
	icons_test_dirs(data, cache);
	icons_init("mine", "hicolor", on_change);
	CHECK(strcmp(icon_theme_name(), "mine") == 0);
	char *found = icon_find("folder", 16);
	CHECK(found != NULL && strstr(found, "mine/places/16/folder.png") != NULL);
	free(found);
	found = icon_find("folder", 30);
	CHECK(found != NULL && strstr(found, "mine/places/32/folder.png") != NULL);
	free(found);
	found = icon_find("folder", 96); /* the scalable one covers it */
	CHECK(found != NULL && strstr(found, "scalable/places/folder.svg") != NULL);
	free(found);
	found = icon_find("tool", 22); /* from the theme it inherits */
	CHECK(found != NULL && strstr(found, "parent/apps/48/tool.png") != NULL);
	free(found);
	found = icon_find("last", 22); /* from hicolor */
	CHECK(found != NULL && strstr(found, "hicolor/apps/48/last.png") != NULL);
	free(found);
	CHECK(icon_find("nothing-like-it", 22) == NULL);
	/* The first of several names the theme has is the picture, at the size. */
	const char *names[] = {"nothing-like-it", "tool"};
	const struct image *picture = icon_get(names, 2, 20);
	CHECK(picture != NULL && picture->width == 20 && picture->height == 20);
	CHECK(icon_get(names, 1, 20) == NULL);
	/* An SVG is drawn by rsvg-convert into the cache, once; a stand-in here. */
	snprintf(script, sizeof(script),
		"#!/bin/sh\nwhile [ $# -gt 0 ]; do [ \"$1\" = -o ] && out=$2; shift; done\necho x >>'%s/drawn'\ncp '%s/made.png' \"$out\"\n",
		root, root);
	touch(bin, "rsvg-convert", script);
	snprintf(path, sizeof(path), "%s/rsvg-convert", bin);
	chmod(path, 0755);
	char old_path[2048];
	snprintf(old_path, sizeof(old_path), "%s", getenv("PATH") != NULL ? getenv("PATH") : "/usr/bin:/bin");
	snprintf(path, sizeof(path), "%s:%s", bin, old_path);
	setenv("PATH", path, 1);
	test_watch(proc_fd(), proc_ready);
	const char *svg[] = {"folder"};
	before = changes;
	CHECK(icon_get(svg, 1, 96) == NULL && icons_busy());
	CHECK(icon_get(svg, 1, 96) == NULL && proc_busy() == 1); /* still waiting for that drawing */
	CHECK(wait_for_change(before));
	picture = icon_get(svg, 1, 96);
	CHECK(picture != NULL && picture->width == 20 && picture->height == 10); /* as drawn: rsvg-convert makes the size asked */
	snprintf(command, sizeof(command), "%s/drawn", root);
	CHECK(line_count(command) == 1);
	icons_close();
	/* Another start finds it drawn already. */
	icons_init("mine", "hicolor", on_change);
	picture = icon_get(svg, 1, 96);
	CHECK(picture != NULL && line_count(command) == 1);
	/* A long file name still tells the sizes apart, and each is drawn once, however many wait. */
	const char *long_name[] = {"application-vnd.openxmlformats-officedocument.presentationml.presentation"};
	before = changes;
	CHECK(icon_get(long_name, 1, 60) == NULL && icon_get(long_name, 1, 100) == NULL);
	for (int i = 0; i < 20 && icons_busy(); i++) {
		wait_for_change(before);
		before = changes;
	}
	CHECK(!icons_busy() && icon_get(long_name, 1, 60) != NULL && icon_get(long_name, 1, 100) != NULL);
	CHECK(line_count(command) == 3);
	/* One that cannot be drawn, nor marked so in the cache (a folder stands
	 * where the mark would be written), is not drawn again and again. */
	snprintf(script, sizeof(script), "#!/bin/sh\necho x >>'%s/failed'\nexit 1\n", root);
	touch(bin, "rsvg-convert", script);
	char *source = icon_find("folder", 80);
	CHECK(source != NULL);
	snprintf(path, sizeof(path), "%s@80", source != NULL ? source : "");
	free(source);
	thumb_md5(path, hex);
	snprintf(path, sizeof(path), "%s/tw-files/icons/%s.png", cache, hex);
	CHECK(mkdir(path, 0755) == 0);
	struct timespec old[2] = {{0, 0}, {0, 0}}; /* older than the SVG: not taken for its drawing */
	utimensat(AT_FDCWD, path, old, 0);
	before = changes;
	CHECK(icon_get(svg, 1, 80) == NULL && icons_busy());
	CHECK(wait_for_change(before));
	CHECK(icon_get(svg, 1, 80) == NULL && !icons_busy());
	snprintf(command, sizeof(command), "%s/failed", root);
	CHECK(line_count(command) == 1);
	icons_close();
	test_watch(proc_fd(), NULL);
	proc_close();
	setenv("PATH", old_path, 1);
	icons_test_dirs(NULL, NULL);
	snprintf(command, sizeof(command), "rm -rf '%s'", root);
	if (system(command) != 0) {
		failures++;
	}
}

static void write_entry(const char *dir, const char *name, const char *text) {
	char path[800];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE *out = fopen(path, "w");
	if (out == NULL) {
		failures++;
		return;
	}
	fputs(text, out);
	fclose(out);
}

static void mkpath(const char *root, const char *relative) {
	char path[900];
	snprintf(path, sizeof(path), "%s/%s", root, relative);
	char command[1000];
	snprintf(command, sizeof(command), "mkdir -p '%s'", path);
	if (system(command) != 0) {
		failures++;
	}
}

static void jumping(void) {
	char root[] = "/tmp/tw-files-jump.XXXXXX";
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	mkpath(root, "dev/tw/apps");
	mkpath(root, "dev/tw/.git/objects");
	mkpath(root, "dev/other-thing");
	mkpath(root, "Documents/taxes 2024");
	mkpath(root, "Downloads");
	mkpath(root, "Pictures/Wallpapers");
	mkpath(root, "dev/node_modules/pkg");
	struct jump jump = {0};
	jump_build(&jump, root, root);
	char *found[8];
	size_t n = jump_suggest(&jump, "tw", root, root, found, 8);
	CHECK(n >= 1 && strcmp(path_base(found[0]), "tw") == 0);   /* the folder named so, first */
	for (size_t i = 0; i < n; i++) {
		free(found[i]);
	}
	n = jump_suggest(&jump, "wall", root, root, found, 8);
	CHECK(n == 1 && strcmp(path_base(found[0]), "Wallpapers") == 0);
	free(found[0]);
	n = jump_suggest(&jump, "devtw", root, root, found, 8);   /* across parts of a path */
	CHECK(n >= 1 && strcmp(path_base(found[0]), "tw") == 0);
	for (size_t i = 0; i < n; i++) {
		free(found[i]);
	}
	n = jump_suggest(&jump, "tax 24", root, root, found, 8);  /* spaces mean nothing */
	CHECK(n == 1 && strcmp(path_base(found[0]), "taxes 2024") == 0);
	free(found[0]);
	n = jump_suggest(&jump, "objects", root, root, found, 8);  /* hidden folders are not indexed */
	CHECK(n == 0);
	n = jump_suggest(&jump, "pkg", root, root, found, 8);      /* nor node_modules */
	CHECK(n == 0);
	n = jump_suggest(&jump, "zzz", root, root, found, 8);
	CHECK(n == 0);
	/* A folder the person knows beats one that is only found. */
	jump_add(&jump, "/tmp/elsewhere/Downloads-old", 60);
	n = jump_suggest(&jump, "down", root, root, found, 8);
	CHECK(n == 2 && strcmp(path_base(found[0]), "Downloads-old") == 0 );
	for (size_t i = 0; i < n; i++) {
		free(found[i]);
	}
	jump_free(&jump);
	/* Searching: the files are in the index too, found by name or by path below the root. */
	{
		char file[900];
		snprintf(file, sizeof(file), "%s/dev/tw/apps/report-final.txt", root);
		FILE *out = fopen(file, "w");
		if (out != NULL) {
			fclose(out);
		}
		snprintf(file, sizeof(file), "%s/dev/.hidden-file", root);
		out = fopen(file, "w");
		if (out != NULL) {
			fclose(out);
		}
		struct jump files = {0};
		jump_build_files(&files, root);
		n = jump_find(&files, "rpt fin", root, found, 8);
		CHECK(n >= 1 && strcmp(path_base(found[0]), "report-final.txt") == 0);
		for (size_t i = 0; i < n; i++) {
			free(found[i]);
		}
		n = jump_find(&files, "hidden-file", root, found, 8);
		CHECK(n == 0);
		n = jump_find(&files, "devtwapps", root, found, 8);   /* by path */
		CHECK(n >= 1);
		for (size_t i = 0; i < n; i++) {
			free(found[i]);
		}
		jump_free(&files);
	}
	/* A path being typed, a part at a time: the real folders, fuzzily. */
	struct jump none = {0};
	char typed[900];
	snprintf(typed, sizeof(typed), "%s/dev/t", root);
	n = jump_suggest(&none, typed, root, root, found, 8);
	CHECK(n == 2 && strcmp(path_base(found[0]), "tw") == 0);  /* tw and other-thing: the one it starts with first */
	for (size_t i = 0; i < n; i++) {
		free(found[i]);
	}
	n = jump_suggest(&none, "~/dl", root, root, found, 8);
	CHECK(n == 0 || strcmp(path_base(found[0]), "Downloads") == 0);
	for (size_t i = 0; i < n; i++) {
		free(found[i]);
	}
	n = jump_suggest(&none, "~/dwn", root, root, found, 8);
	CHECK(n == 1 && strcmp(path_base(found[0]), "Downloads") == 0);
	free(found[0]);
	n = jump_suggest(&none, "dev/", root, root, found, 8);      /* relative to the folder shown; hidden not offered */
	CHECK(n == 3);
	for (size_t i = 0; i < n; i++) {
		free(found[i]);
	}
	n = jump_suggest(&none, "~/dev/tw/.g", root, root, found, 8);  /* a dot asks for hidden ones */
	CHECK(n == 1 && strcmp(path_base(found[0]), ".git") == 0);
	free(found[0]);
	bool marks[16];
	jump_marks("dwn", "Downloads", marks);
	CHECK(marks[0] && marks[2] && marks[3] && !marks[1] && !marks[8]);
	char command[800];
	snprintf(command, sizeof(command), "rm -rf '%s'", root);
	if (system(command) != 0) {
		failures++;
	}
}

static void openers(void) {
	int calls = 0;
	say("disabled %d", ++calls);
	CHECK(calls == 0);
	char root[] = "/tmp/tw-files-apps.XXXXXX", dir[700], config[700];
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	snprintf(dir, sizeof(dir), "%s/applications", root);
	mkdir(dir, 0755);
	write_entry(dir, "viewer.desktop", "[Desktop Entry]\nType=Application\nName=Zed Viewer\nName=Ignored\nExec=/bin/true --open %F\nMimeType=image/png;image/jpeg;\n");
	write_entry(dir, "editor.desktop", "[Desktop Entry]\nType=Application\nName=Alpha Editor\nExec=\"/bin/true\" \"--name=a b\" %u\nMimeType=text/plain;\nTerminal=true\n");
	write_entry(dir, "hidden.desktop", "[Desktop Entry]\nType=Application\nName=Hidden\nExec=/bin/true\nNoDisplay=true\nMimeType=image/png;\n");
	write_entry(dir, "missing.desktop", "[Desktop Entry]\nType=Application\nName=Missing\nExec=nothing-here\nTryExec=nothing-here-at-all\nMimeType=image/png;\n");
	write_entry(dir, "other.desktop", "[Desktop Entry]\nType=Application\nName=Other Desktop\nExec=/bin/true\nOnlyShowIn=NotThisOne;\nMimeType=image/png;\n");
	write_entry(dir, "plain.desktop", "[Desktop Entry]\nType=Application\nName=Pager\nExec=/bin/true %f\nMimeType=text/plain;\n[Desktop Action x]\nName=Not me\nExec=/bin/false\n");
	snprintf(config, sizeof(config), "%s/config", root);
	mkdir(config, 0755);
	write_entry(config, "mimeapps.list", "[Default Applications]\nimage/png=viewer.desktop;\ntext/plain=plain.desktop;\n");
	setenv("XDG_CONFIG_HOME", config, 1);
	unsetenv("XDG_CURRENT_DESKTOP");
	struct apps apps;
	char data[800];
	snprintf(data, sizeof(data), "%s", root);
	apps_load(&apps, data);
	CHECK(apps.count == 3);                       /* hidden, missing and the other desktop's are not there */
	CHECK(strcmp(apps.list[0].name, "Alpha Editor") == 0 && strcmp(apps.list[2].name, "Zed Viewer") == 0); /* by name */
	size_t found[8];
	size_t n = apps_for(&apps, "image/png", found, 8);
	CHECK(n == 1 && strcmp(apps.list[found[0]].id, "viewer.desktop") == 0);
	n = apps_for(&apps, "text/plain", found, 8);
	CHECK(n == 2 && strcmp(apps.list[found[0]].id, "plain.desktop") == 0 && strcmp(apps.list[found[1]].id, "editor.desktop") == 0); /* the default first */
	n = apps_for(&apps, "text/x-csrc", found, 8);     /* a kind of text */
	CHECK(n == 2);
	n = apps_for(&apps, "video/mp4", found, 8);
	CHECK(n == 0);
	/* The default of a kind goes for what is a kind of it. */
	n = apps_for(&apps, "text/x-csrc", found, 8);
	CHECK(n == 2 && strcmp(apps.list[found[0]].id, "plain.desktop") == 0);
	/* Where the user names none, the system's lists do, in their order; one
	 * that is not there is passed over. */
	char sys[800], shared[800], lists[900];
	snprintf(sys, sizeof(sys), "%s/sys", root);
	snprintf(shared, sizeof(shared), "%s/shared", root);
	snprintf(lists, sizeof(lists), "%s/applications", shared);
	mkdir(sys, 0755);
	mkdir(shared, 0755);
	mkdir(lists, 0755);
	setenv("XDG_CONFIG_DIRS", sys, 1);
	setenv("XDG_DATA_DIRS", shared, 1);
	setenv("XDG_DATA_HOME", sys, 1);
	write_entry(config, "mimeapps.list", "[Default Applications]\n");
	write_entry(lists, "mimeapps.list", "[Default Applications]\ntext/plain=gone.desktop;plain.desktop;\n");
	n = apps_for(&apps, "text/plain", found, 8);
	CHECK(n == 2 && strcmp(apps.list[found[0]].id, "plain.desktop") == 0);
	write_entry(sys, "mimeapps.list", "[Default Applications]\ntext/plain=editor.desktop;\n");
	n = apps_for(&apps, "text/plain", found, 8);
	CHECK(n == 2 && strcmp(apps.list[found[0]].id, "editor.desktop") == 0);
	/* A list for this desktop comes before the one for all of them. */
	setenv("XDG_CURRENT_DESKTOP", "Tw", 1);
	write_entry(sys, "tw-mimeapps.list", "[Default Applications]\ntext/plain=plain.desktop;\n");
	n = apps_for(&apps, "text/plain", found, 8);
	CHECK(n == 2 && strcmp(apps.list[found[0]].id, "plain.desktop") == 0);
	unsetenv("XDG_CURRENT_DESKTOP");
	unsetenv("XDG_CONFIG_DIRS");
	unsetenv("XDG_DATA_DIRS");
	unsetenv("XDG_DATA_HOME");
	write_entry(config, "mimeapps.list", "[Default Applications]\nimage/png=viewer.desktop;\ntext/plain=plain.desktop;\n");
	/* The command: quotes, %u as a URI, %F as every file. */
	const struct app *editor = &apps.list[0], *viewer = &apps.list[2];
	char *one[] = {"/home/x/a b.txt"}, *two[] = {"/a.png", "/b.png"};
	char **argv = app_argv(editor, one, 1);
	CHECK(argv != NULL && strcmp(argv[0], "/bin/true") == 0 && strcmp(argv[1], "--name=a b") == 0 &&
		strcmp(argv[2], "file:///home/x/a%20b.txt") == 0 && argv[3] == NULL);
	argv_free(argv);
	CHECK(editor->terminal && !app_takes_many(editor) && app_takes_many(viewer));
	argv = app_argv(viewer, two, 2);
	CHECK(argv != NULL && strcmp(argv[1], "--open") == 0 && strcmp(argv[2], "/a.png") == 0 && strcmp(argv[3], "/b.png") == 0 && argv[4] == NULL);
	argv_free(argv);
	apps_free(&apps);
	argv = desktop_argv("run \"\" \"a\\\"b\" %i %c %k %% %U", "Two Words", "/a b.desktop", two, 2);
	CHECK(argv && strcmp(argv[0], "run") == 0 && strcmp(argv[1], "") == 0 &&
		strcmp(argv[2], "a\"b") == 0 && strcmp(argv[3], "Two Words") == 0 &&
		strcmp(argv[4], "/a b.desktop") == 0 && strcmp(argv[5], "%") == 0 &&
		strcmp(argv[6], "file:///a.png") == 0 && strcmp(argv[7], "file:///b.png") == 0 && !argv[8]);
	argv_free(argv);
	char long_path[2049];
	memset(long_path, ' ', sizeof(long_path) - 1);
	long_path[0] = '/';
	long_path[sizeof(long_path) - 1] = '\0';
	argv = desktop_argv("run --uri=%u", "", "", (char *[]){long_path}, 1);
	CHECK(argv && strlen(argv[1]) == strlen("--uri=file:///") + 3 * (sizeof(long_path) - 2) && !argv[2]);
	argv_free(argv);
	/* A hidden user entry masks the system one. Nested IDs and escapes
	 * work the same way in Open With and the launcher. */
	char nested[800], roots[1500];
	snprintf(nested, sizeof(nested), "%s/applications/a/b", config);
	CHECK(file_make_path(nested, 0700));
	write_entry(nested, "x.desktop", "[Desktop Entry]\r\nType=Application\r\nName = A\\sTool\r\nExec=tool\r\n");
	snprintf(nested, sizeof(nested), "%s/applications", config);
	write_entry(nested, "viewer.desktop", "[Desktop Entry]\nHidden=true\n");
	char link[900];
	snprintf(link, sizeof(link), "%s/a/b/loop", nested);
	CHECK(symlink(nested, link) == 0);
	snprintf(roots, sizeof(roots), "%s:%s", config, root);
	apps_load(&apps, roots);
	CHECK(apps.count == 3 && strcmp(apps.list[0].id, "a-b-x.desktop") == 0 &&
		strcmp(apps.list[0].name, "A Tool") == 0 && apps_for(&apps, "image/png", found, 8) == 0);
	apps_free(&apps);
	CHECK(file_read(dir) == NULL); /* errors must not yield a partial file */
	/* More than one allocation of the list, with no final newline. */
	for (int i = 0; i < 35; i++) {
		char id[40];
		snprintf(id, sizeof(id), "extra-%d.desktop", i);
		write_entry(dir, id, "[Desktop Entry]\nType=Application\nName=Extra\nExec=/bin/true");
	}
	apps_load(&apps, data);
	CHECK(apps.count == 38);
	apps_free(&apps);
	/* Making a program the default: mimeapps.list written, the rest of it left as it was. */
	char list[800];
	snprintf(list, sizeof(list), "%s/set-default.list", root);
	CHECK(apps_set_default(list, "text/plain", "a.desktop"));          /* no file: made, with its group */
	const char *made = slurp(list);
	CHECK(strcmp(made, "[Default Applications]\ntext/plain=a.desktop;\n") == 0);
	write_entry(root, "set-default.list", "[Added Associations]\nimage/png=x.desktop;\n\n[Default Applications]\nimage/png=y.desktop;\ntext/plain=old.desktop;b.desktop;\ntext/html=h.desktop;\n\n[Removed Associations]\nimage/png=z.desktop;\n");
	CHECK(apps_set_default(list, "text/plain", "new.desktop"));         /* the line replaced, the others kept */
	made = slurp(list);
	CHECK(strcmp(made, "[Added Associations]\nimage/png=x.desktop;\n\n[Default Applications]\nimage/png=y.desktop;\ntext/plain=new.desktop;\ntext/html=h.desktop;\n\n[Removed Associations]\nimage/png=z.desktop;\n") == 0);
	CHECK(apps_set_default(list, "video/mp4", "v.desktop"));            /* a new line at the end of the group */
	made = slurp(list);
	CHECK(strstr(made, "text/html=h.desktop;\nvideo/mp4=v.desktop;\n\n[Removed") != NULL);
	write_entry(root, "set-default.list", "[Added Associations]\nimage/png=x.desktop;");
	CHECK(apps_set_default(list, "text/plain", "n.desktop"));          /* no group, no final break */
	made = slurp(list);
	CHECK(strcmp(made, "[Added Associations]\nimage/png=x.desktop;\n[Default Applications]\ntext/plain=n.desktop;\n") == 0);
	/* A list kept elsewhere and linked to, as a folder of settings has it: the
	 * file it names is written, as private as it was, and the link stays. */
	CHECK(system_in(root, "mkdir kept && echo '[Default Applications]' >kept/mimeapps.list && "
		"chmod 600 kept/mimeapps.list && ln -s kept/mimeapps.list linked.list"));
	snprintf(list, sizeof(list), "%s/linked.list", root);
	CHECK(apps_set_default(list, "text/plain", "a.desktop"));
	struct stat info;
	CHECK(lstat(list, &info) == 0 && S_ISLNK(info.st_mode));
	CHECK(stat(list, &info) == 0 && (info.st_mode & 0777) == 0600);
	snprintf(list, sizeof(list), "%s/kept/mimeapps.list", root);
	CHECK(strstr(slurp(list), "text/plain=a.desktop;") != NULL);
	/* One that is there and cannot be read is not written over with a list of
	 * one line. (Root reads anything: nothing to try then.) */
	write_entry(root, "closed.list", "[Default Applications]\nimage/png=y.desktop;\n");
	snprintf(list, sizeof(list), "%s/closed.list", root);
	CHECK(chmod(list, 0) == 0);
	if (access(list, R_OK) != 0) {
		CHECK(!apps_set_default(list, "text/plain", "a.desktop"));
		CHECK(chmod(list, 0600) == 0);
		CHECK(strcmp(slurp(list), "[Default Applications]\nimage/png=y.desktop;\n") == 0);
	}
	/* No folder for it yet, nor the one above. */
	snprintf(list, sizeof(list), "%s/fresh/config/mimeapps.list", root);
	CHECK(apps_set_default(list, "text/plain", "a.desktop"));
	CHECK(strstr(slurp(list), "text/plain=a.desktop;") != NULL);
	unsetenv("XDG_CONFIG_HOME");
	char command[800];
	snprintf(command, sizeof(command), "rm -rf '%s'", root);
	if (system(command) != 0) {
		failures++;
	}
}

static void pinned(void) {
	char root[] = "/tmp/tw-files-bookmarks.XXXXXX", file[700];
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	snprintf(file, sizeof(file), "%s/gtk-3.0/bookmarks", root);
	struct bookmark *list;
	CHECK(bookmarks_read(file, &list) == 0);          /* no file is no bookmarks */
	bookmarks_free(list, 0);
	/* The folder is made, the file written, a name with spaces escaped. */
	CHECK(bookmarks_add(file, "/home/dm/my files"));
	CHECK(bookmarks_add(file, "/home/dm/dev"));
	CHECK(bookmarks_add(file, "/home/dm/dev"));      /* not twice */
	size_t count = bookmarks_read(file, &list);
	CHECK(count == 2 && strcmp(list[0].path, "/home/dm/my files") == 0 && list[0].label == NULL && strcmp(list[1].path, "/home/dm/dev") == 0);
	bookmarks_free(list, count);
	char *text = slurp(file);
	CHECK(strstr(text, "file:///home/dm/my%20files\n") != NULL);
	/* A label, and back; a line of another kind and a comment survive the writing. */
	FILE *out = fopen(file, "a");
	fputs("smb://server/share Share\n", out);
	fclose(out);
	CHECK(bookmarks_rename(file, "/home/dm/dev", "Code"));
	count = bookmarks_read(file, &list);
	CHECK(count == 2 && strcmp(list[1].label, "Code") == 0);
	bookmarks_free(list, count);
	CHECK(strstr(slurp(file), "file:///home/dm/dev Code\n") != NULL);
	/* A "file:" line that names no folder here is passed over (the sanitizer
	 * sees that nothing of it is kept). */
	out = fopen(file, "a");
	fputs("file://elsewhere/folder Away\n", out);
	fclose(out);
	count = bookmarks_read(file, &list);
	CHECK(count == 2);
	bookmarks_free(list, count);
	CHECK(bookmarks_rename(file, "/home/dm/dev", ""));
	CHECK(strstr(slurp(file), "file:///home/dm/dev\n") != NULL);
	CHECK(bookmarks_remove(file, "/home/dm/my files"));
	CHECK(!bookmarks_remove(file, "/home/dm/my files")); /* not there: said so */
	count = bookmarks_read(file, &list);
	CHECK(count == 1 && strcmp(list[0].path, "/home/dm/dev") == 0);
	bookmarks_free(list, count);
	CHECK(strstr(slurp(file), "smb://server/share Share\n") != NULL);
	/* The same through a link, also one to a file not written yet. */
	CHECK(system_in(root, "mkdir -p kept && mv gtk-3.0/bookmarks kept/pins && ln -s ../kept/pins gtk-3.0/bookmarks"));
	CHECK(bookmarks_add(file, "/home/dm/linked"));
	struct stat info;
	CHECK(lstat(file, &info) == 0 && S_ISLNK(info.st_mode));
	char kept[800];
	snprintf(kept, sizeof(kept), "%s/kept/pins", root);
	CHECK(strstr(slurp(kept), "file:///home/dm/linked\n") != NULL);
	unlink(kept);
	CHECK(bookmarks_add(file, "/home/dm/again"));
	CHECK(lstat(file, &info) == 0 && S_ISLNK(info.st_mode));
	CHECK(strstr(slurp(kept), "file:///home/dm/again\n") != NULL);
	CHECK(system_in(root, "test \"$(ls -A kept gtk-3.0 | grep -c '\\.tw')\" = 0"));
	/* One that cannot be read is not written anew with what little was. */
	if (geteuid() != 0) {
		CHECK(chmod(kept, 0200) == 0);
		CHECK(!bookmarks_add(file, "/home/dm/more") && !bookmarks_remove(file, "/home/dm/again"));
		CHECK(chmod(kept, 0600) == 0);
		CHECK(strcmp(slurp(kept), "file:///home/dm/again\n") == 0);
	}
	char command[800];
	snprintf(command, sizeof(command), "rm -rf '%s'", root);
	if (system(command) != 0) {
		failures++;
	}
}

static void fuzzy(void) {
	CHECK(fuzzy_score("", "anything") == 0);
	CHECK(fuzzy_score("abc", "xaxbxc") > FUZZY_NO_MATCH);
	CHECK(fuzzy_score("abc", "acb") == FUZZY_NO_MATCH);        /* in order */
	CHECK(fuzzy_score("abc", "ab") == FUZZY_NO_MATCH);
	CHECK(fuzzy_score("DEV", "/home/dm/dev/tw") > FUZZY_NO_MATCH); /* case does not matter */
	CHECK(fuzzy_matches("tw", "/home/dm/dev/tw") && !fuzzy_matches("tx", "/home/dm/dev/tw"));
	/* A run beats scattered letters; a start of a word beats the middle of one. */
	CHECK(fuzzy_score("doc", "docs") > fuzzy_score("doc", "d_o_c_s"));
	CHECK(fuzzy_score("doc", "Documents") > fuzzy_score("doc", "undocumented"));
	CHECK(fuzzy_score("dl", "Downloads") > fuzzy_score("dl", "bundle"));
	/* The whole name beats a longer one that contains it. */
	CHECK(fuzzy_score("tw", "tw") > fuzzy_score("tw", "tw-files-extra"));
	CHECK(fuzzy_score("pics", "/home/dm/Pictures/pics") > fuzzy_score("pics", "/home/dm/pictures-from-cameras"));
	/* Very long text and pattern are cut, not run past. */
	char long_text[2000];
	memset(long_text, 'a', sizeof(long_text) - 1);
	long_text[sizeof(long_text) - 1] = '\0';
	CHECK(fuzzy_score("aaa", long_text) > FUZZY_NO_MATCH);
	long_text[400] = 'z';
	CHECK(fuzzy_matches("az", long_text) && fuzzy_score("az", long_text) == FUZZY_NO_MATCH);
	long_text[399] = 'z';
	CHECK(fuzzy_score("az", long_text) > FUZZY_NO_MATCH);
	long_text[399] = long_text[400] = 'a';
	CHECK(fuzzy_score("x", "x") == 26);
	CHECK(fuzzy_score("xyz", "xyz") == 58);
	struct jump jump = {0};
	jump_add(&jump, "/base/one/abc", 0);
	jump_add(&jump, "/base/two/abc", 0);
	jump_add(&jump, "/base/three/abc", 0);
	char *found[2];
	CHECK(jump_find(&jump, "abc", "/base", found, 0) == 0);
	size_t count = jump_find(&jump, "abc", "/base", found, 2);
	CHECK(count == 2 && !strcmp(found[0], jump.paths[0]) && !strcmp(found[1], jump.paths[1]));
	for (size_t i = 0; i < count; i++) {
		free(found[i]);
	}
	jump_free(&jump);
	CHECK(fuzzy_score("zzz", long_text) == FUZZY_NO_MATCH);
	char long_pattern[200];
	memset(long_pattern, 'a', sizeof(long_pattern) - 1);
	long_pattern[sizeof(long_pattern) - 1] = '\0';
	CHECK(fuzzy_score(long_pattern, long_text) == FUZZY_NO_MATCH);
}

/* Writes one line to a file of /proc. */
static bool put(const char *path, const char *text) {
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	bool ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);
	close(fd);
	return ok;
}

/* Changing only the capitals of a name, on a drive that does not tell them
 * apart, as a USB stick does not. It takes a mount of its own, and so a kernel
 * that lets a user have one: elsewhere nothing is checked. */
static void capitals(void) {
	pid_t child = fork();
	if (child == 0) {
		char user[64], group[64], root[] = "/tmp/tw-files-capitals.XXXXXX";
		snprintf(user, sizeof(user), "0 %u 1", (unsigned)getuid());
		snprintf(group, sizeof(group), "0 %u 1", (unsigned)getgid());
		if (mkdtemp(root) == NULL) {
			_exit(1);
		}
		int before = failures;
		if (unshare(CLONE_NEWUSER | CLONE_NEWNS) == 0 && put("/proc/self/setgroups", "deny") &&
				put("/proc/self/uid_map", user) && put("/proc/self/gid_map", group) &&
				mount("none", "/", NULL, MS_REC | MS_PRIVATE, NULL) == 0 &&
				mount("tmpfs", root, "tmpfs", 0, "casefold") == 0) {
			char folder[100], from[128], to[128];
			snprintf(folder, sizeof(folder), "%s/stick", root);
			mkdir(folder, 0755);
			int fd = open(folder, O_RDONLY | O_CLOEXEC), flags = FS_CASEFOLD_FL;
			if (ioctl(fd, FS_IOC_SETFLAGS, &flags) == 0) {
				touch(folder, "photo.jpg", "x");
				snprintf(from, sizeof(from), "%s/photo.jpg", folder);
				snprintf(to, sizeof(to), "%s/Photo.JPG", folder);
				CHECK(file_same_entry(from, to));
				run(one(STEP_MOVE, from, to), 1);
				CHECK(errors == 0 && conflicts == 0 && job_done_count == 1);
				DIR *dir = opendir(folder);
				int found = 0;
				for (struct dirent *item; (item = readdir(dir)) != NULL;) {
					found += strcmp(item->d_name, "Photo.JPG") == 0;
				}
				closedir(dir);
				CHECK(found == 1);
			}
			close(fd);
			umount2(root, MNT_DETACH);
		}
		_exit(failures != before);
	}
	int status;
	CHECK(child > 0 && waitpid(child, &status, 0) == child && status == 0);
	CHECK(system("rmdir /tmp/tw-files-capitals.??????") == 0);
}

/* What ran, in the order it ended: a letter for each. */
static char ran[16], printed[64];
static enum proc_end ended;

static void ran_one(enum proc_end end, const char *output, void *data) {
	ran[strlen(ran)] = *(const char *)data;
	ended = end;
	snprintf(printed, sizeof(printed), "%s", output);
}

static void run_one(const char *tag, const char *script, int limit_ms, size_t keep) {
	const char *argv[] = {"/bin/sh", "-c", script, NULL};
	CHECK(proc_run(argv, limit_ms, keep, ran_one, (void *)tag));
}

static long long test_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* While set, programs cannot be killed, as one that waits for a drive that
 * does not answer cannot. Stands in for the call proc.c makes. */
static bool unkillable;
int kill(pid_t pid, int number) {
	return unkillable ? 0 : (int)syscall(SYS_kill, pid, number);
}

static void programs(void) {
	CHECK(proc_found("/bin/sh") && proc_found("sh"));
	CHECK(!proc_found("") && !proc_found("/bin") && !proc_found("no-such-program-anywhere"));

	/* What it prints, the first of it, and how it ended. */
	run_one("a", "echo hello", 5000, 63);
	proc_wait(5000);
	CHECK(strcmp(ran, "a") == 0 && ended == PROC_OK && strcmp(printed, "hello\n") == 0);
	run_one("b", "echo hello; exit 3", 5000, 3);
	proc_wait(5000);
	CHECK(strcmp(ran, "ab") == 0 && ended == PROC_FAILED && strcmp(printed, "hel") == 0);
	/* More than a pipe holds is taken as it comes. */
	run_one("c", "head -c 1000000 /dev/zero | tr '\\0' x", 5000, 5);
	proc_wait(5000);
	CHECK(strcmp(ran, "abc") == 0 && ended == PROC_OK && strcmp(printed, "xxxxx") == 0);

	/* One that takes too long is ended with what it started, which would
	 * otherwise hold the pipe, and so is told apart. */
	memset(ran, 0, sizeof(ran));
	long long began = test_ms();
	run_one("d", "echo early; sleep 20; true", 200, 63);
	proc_wait(5000);
	CHECK(strcmp(ran, "d") == 0 && ended == PROC_OVERDUE && strcmp(printed, "early\n") == 0);
	CHECK(test_ms() - began < 2000);
	/* A program left behind is not waited for. */
	run_one("e", "sleep 20 & echo $!", 5000, 63);
	began = test_ms();
	proc_wait(5000);
	CHECK(strcmp(ran, "de") == 0 && ended == PROC_OK && test_ms() - began < 2000);
	pid_t behind = (pid_t)atoi(printed);
	CHECK(behind > 1 && kill(behind, SIGKILL) == 0);

	/* One at a time, in the order asked. */
	memset(ran, 0, sizeof(ran));
	proc_at_once(1);
	run_one("f", "sleep 0.2", 5000, 0);
	run_one("g", "true", 5000, 0);
	CHECK(proc_busy() == 2);
	proc_wait(5000);
	CHECK(strcmp(ran, "fg") == 0 && proc_busy() == 0);
	proc_at_once(3);

	/* One that cannot be started, here for want of a descriptor, is told as
	 * any other, later: not from inside proc_run(), whose caller is not ready
	 * for it. */
	memset(ran, 0, sizeof(ran));
	struct rlimit files;
	CHECK(getrlimit(RLIMIT_NOFILE, &files) == 0);
	int next = dup(STDERR_FILENO);
	close(next);
	struct rlimit full = {.rlim_cur = (rlim_t)next, .rlim_max = files.rlim_max};
	CHECK(setrlimit(RLIMIT_NOFILE, &full) == 0);
	run_one("i", "true", 5000, 8);
	CHECK(ran[0] == '\0' && proc_busy() == 1);
	CHECK(setrlimit(RLIMIT_NOFILE, &files) == 0);
	proc_wait(5000);
	CHECK(strcmp(ran, "i") == 0 && ended == PROC_FAILED && proc_busy() == 0);

	/* A fork that does not exec, as a file job is, holds what is watched too: an
	 * ended program is still told once, and the descriptor is then quiet. */
	memset(ran, 0, sizeof(ran));
	run_one("j", "sleep 0.2; echo done", 5000, 8);
	pid_t fork_pid = fork();
	if (fork_pid == 0) {
		sleep(20);
		_exit(0);
	}
	CHECK(fork_pid > 0);
	proc_wait(5000);
	CHECK(strcmp(ran, "j") == 0 && ended == PROC_OK);
	struct pollfd quiet = {proc_fd(), POLLIN, 0};
	CHECK(poll(&quiet, 1, 100) == 0);
	kill(fork_pid, SIGKILL);
	waitpid(fork_pid, NULL, 0);

	/* One that does not go when it is killed is told as overdue all the same,
	 * and not waited for; nor is it as the app ends. Gone at last, it is no
	 * zombie once another runs. */
	memset(ran, 0, sizeof(ran));
	unkillable = true;
	began = test_ms();
	run_one("k", "sleep 2", 100, 0);
	proc_wait(5000);
	CHECK(strcmp(ran, "k") == 0 && ended == PROC_OVERDUE && test_ms() - began < 1500);
	run_one("l", "sleep 2", 5000, 0);
	began = test_ms();
	proc_cancel();
	CHECK(ran[1] == '\0' && test_ms() - began < 1500);
	unkillable = false;
	siginfo_t left;
	CHECK(waitid(P_ALL, 0, &left, WEXITED | WNOWAIT) == 0);
	while (waitid(P_ALL, 0, &left, WEXITED | WNOWAIT) == 0 && test_ms() - began < 5000) {
		run_one("m", "true", 5000, 0);
		proc_wait(5000);
	}
	CHECK(waitid(P_ALL, 0, &left, WEXITED | WNOWAIT) < 0 && errno == ECHILD);

	/* What is cancelled is not told. */
	memset(ran, 0, sizeof(ran));
	run_one("h", "sleep 20", 5000, 0);
	proc_cancel();
	proc_wait(100);
	CHECK(ran[0] == '\0' && proc_busy() == 0);
	proc_close();
}

int main(void) {
	/* As the app has it: a job ended just as it started reads no answer. */
	signal(SIGPIPE, SIG_IGN);
	programs();
	names();
	texts();
	folders();
	trash();
	fuzzy();
	pinned();
	openers();
	jumping();
	jobs();
	capitals();
	images();
	names_and_types();
	thumbnails_and_icons();
	/* The legacy icon directory comes between user and system themes. */
	setenv("HOME", "/home/test", 1);
	setenv("XDG_DATA_HOME", "relative", 1);
	setenv("XDG_DATA_DIRS", ":/first:invalid:/second", 1);
	char *dirs[4];
	size_t count = path_data_dirs(dirs, 4, "icons");
	CHECK(count == 4 && strcmp(dirs[0], "/home/test/.local/share/icons") == 0 &&
		strcmp(dirs[1], "/home/test/.icons") == 0 && strcmp(dirs[2], "/first/icons") == 0 &&
		strcmp(dirs[3], "/second/icons") == 0);
	for (size_t i = 0; i < count; i++) {
		free(dirs[i]);
	}
	if (failures == 0) {
		puts("ok");
	}
	return failures != 0;
}

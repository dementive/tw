#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "../common/fuzzy.h"
#include "../common/path.h"
#include "jump.h"

/* --- The index --------------------------------------------------------------------------- */

static long long now_ms(void) {
	struct timespec time;
	clock_gettime(CLOCK_MONOTONIC, &time);
	return (long long)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

static bool push(struct jump *jump, char *path, int boost) {
	if (jump->count == jump->room) {
		size_t room = jump->room == 0 ? 256 : jump->room * 2;
		char **paths = realloc(jump->paths, room * sizeof(*paths));
		if (paths == NULL) {
			free(path);
			return false;
		}
		jump->paths = paths;
		unsigned char *boosts = realloc(jump->boost, room);
		if (boosts == NULL) {
			free(path);
			return false;
		}
		jump->boost = boosts;
		jump->room = room;
	}
	jump->paths[jump->count] = path;
	jump->boost[jump->count++] = (unsigned char)boost;
	return true;
}

void jump_add(struct jump *jump, const char *path, int boost) {
	for (size_t i = 0; i < jump->count; i++) {
		if (strcmp(jump->paths[i], path) == 0) {
			if (jump->boost[i] < boost) {
				jump->boost[i] = (unsigned char)boost;
			}
			return;
		}
	}
	char *copy = strdup(path);
	if (copy != NULL) {
		push(jump, copy, boost);
	}
}

/* Breadth first from `root`, so that the near folders are there when time or
 * room runs out. The index's own paths are the queue (the files in it are not
 * walked). With `files`, the files are in the index too. */
static void walk(struct jump *jump, const char *root, int depth, size_t limit, long long deadline, bool files) {
	size_t level_start = jump->count;
	jump_add(jump, root, 0);
	size_t level_end = jump->count;
	if (level_end == level_start) {
		return; /* the root is in already: it has been walked */
	}
	for (int level = 0; level < depth; level++) {
		for (size_t i = level_start; i < level_end; i++) {
			if (jump->count >= limit || now_ms() > deadline) {
				return;
			}
			if (jump->boost[i] == jump_file) {
				continue;
			}
			DIR *dir = opendir(jump->paths[i]);
			for (struct dirent *item; dir != NULL && (item = readdir(dir)) != NULL;) {
				/* No hidden entries (they are typed in full when wanted), no links to
				 * folders (loops), and not the folders that programs fill with thousands
				 * of others. */
				if (item->d_name[0] == '.' || strcmp(item->d_name, "node_modules") == 0) {
					continue;
				}
				bool directory = item->d_type == DT_DIR;
				if (!directory && !(files && (item->d_type == DT_REG || item->d_type == DT_LNK))) {
					continue;
				}
				char *path = path_join(jump->paths[i], item->d_name);
				if (path != NULL && jump->count < limit) {
					push(jump, path, directory ? 0 : jump_file);
				} else {
					free(path);
				}
			}
			if (dir != NULL) {
				closedir(dir);
			}
		}
		level_start = level_end;
		level_end = jump->count;
	}
}

void jump_build(struct jump *jump, const char *root, const char *here) {
	long long deadline = now_ms() + jump_ms;
	walk(jump, root, jump_depth, jump_limit, deadline, false);
	/* Where the person is, if that is not below the root: its own few levels. */
	size_t root_length = strlen(root);
	if (here != NULL && !(strncmp(here, root, root_length) == 0 && (here[root_length] == '/' || here[root_length] == '\0'))) {
		walk(jump, here, 3, jump_limit, deadline, false);
	}
}

void jump_build_files(struct jump *jump, const char *root) {
	walk(jump, root, jump_files_depth, jump_files_limit, now_ms() + jump_files_ms, true);
}

void jump_free(struct jump *jump) {
	for (size_t i = 0; i < jump->count; i++) {
		free(jump->paths[i]);
	}
	free(jump->paths);
	free(jump->boost);
	*jump = (struct jump){0};
}

/* --- Suggesting -------------------------------------------------------------------------- */

struct hit {
	char *path;
	int score;
};

/* Keeps the best `max` of what is offered, best first. */
static void offer(struct hit *hits, size_t *used, size_t max, char *path, int score) {
	size_t at = *used;
	if (at == max && hits[at - 1].score >= score) {
		free(path);
		return;
	}
	if (at == max) {
		free(hits[--at].path);
	} else {
		(*used)++;
	}
	while (at > 0 && hits[at - 1].score < score) {
		hits[at] = hits[at - 1];
		at--;
	}
	hits[at] = (struct hit){path, score};
}

/* The pattern without its spaces. */
static void squeeze(const char *pattern, char *out, size_t size) {
	size_t used = 0;
	for (; *pattern != '\0' && used + 1 < size; pattern++) {
		if (*pattern != ' ') {
			out[used++] = *pattern;
		}
	}
	out[used] = '\0';
}

/* The folders in `dir` whose names match `last`. */
static void in_folder(const char *dir, const char *shown_dir, const char *last, struct hit *hits, size_t *used, size_t max) {
	char pattern[128];
	squeeze(last, pattern, sizeof(pattern));
	DIR *open = opendir(dir);
	for (struct dirent *item; open != NULL && (item = readdir(open)) != NULL;) {
		if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0 ||
				(item->d_name[0] == '.' && last[0] != '.')) {
			continue;
		}
		char *path = path_join(dir, item->d_name);
		struct stat info;
		bool directory = path != NULL && (item->d_type == DT_DIR || ((item->d_type == DT_LNK || item->d_type == DT_UNKNOWN) &&
			stat(path, &info) == 0 && S_ISDIR(info.st_mode)));
		int score = directory ? fuzzy_score(pattern, item->d_name) : FUZZY_NO_MATCH;
		if (score > FUZZY_NO_MATCH) {
			/* What is typed from the start of the name counts for more. */
			if (strncasecmp(item->d_name, pattern, strlen(pattern)) == 0) {
				score += 30;
			}
			char *shown = path_join(shown_dir, item->d_name);
			free(path);
			offer(hits, used, max, shown, score);
		} else {
			free(path);
		}
	}
	if (open != NULL) {
		closedir(open);
	}
}

size_t jump_find(const struct jump *jump, const char *typed, const char *base, char **found, size_t max) {
	struct hit hits[16];
	size_t used = 0;
	if (max > 16) {
		max = 16;
	}
	char pattern[128];
	squeeze(typed, pattern, sizeof(pattern));
	size_t base_length = strlen(base);
	for (size_t i = 0; max > 0 && pattern[0] != '\0' && i < jump->count; i++) {
		const char *path = jump->paths[i];
		bool inside = strncmp(path, base, base_length) == 0 && (path[base_length] == '/' || path[base_length] == '\0');
		const char *relative = inside ? path + base_length + (path[base_length] == '/') : path;
		if (relative[0] == '\0' || !fuzzy_matches(pattern, relative)) {
			continue;
		}
		const char *name = path_base(path);
		int by_name = fuzzy_score(pattern, name), by_path = fuzzy_score(pattern, relative);
		int score = by_name > FUZZY_NO_MATCH ? by_name + 25 : by_path;
		if (score <= FUZZY_NO_MATCH) {
			continue;
		}
		if (strncasecmp(name, pattern, strlen(pattern)) == 0) {
			score += 20;
		}
		/* The near ones before the deep ones. */
		int depth = 0;
		for (const char *at = relative; *at != '\0'; at++) {
			depth += *at == '/';
		}
		score += (jump->boost[i] == jump_file ? 0 : jump->boost[i]) - depth * 3;
		char *copy = strdup(path);
		if (copy != NULL) {
			offer(hits, &used, max, copy, score);
		}
	}
	for (size_t i = 0; i < used; i++) {
		found[i] = hits[i].path;
	}
	return used;
}

size_t jump_suggest(const struct jump *jump, const char *typed, const char *home, const char *here,
		char **found, size_t max) {
	struct hit hits[16];
	size_t used = 0;
	if (max > 16) {
		max = 16;
	}
	if (max == 0) {
		return 0;
	}
	const char *slash = strrchr(typed, '/');
	if (slash != NULL || strcmp(typed, "~") == 0) {
		/* A path being typed: the part before the last slash is taken as it is (with ~
		 * and relative paths made whole), the part after it matched fuzzily. */
		char *dir = NULL;
		const char *last = slash != NULL ? slash + 1 : "";
		size_t head = slash != NULL ? (size_t)(slash - typed) + 1 : strlen(typed);
		char *head_text = strndup(typed, head);
		if (head_text != NULL) {
			if (head_text[0] == '~') {
				dir = path_join(home, head_text[1] == '/' ? head_text + 2 : "");
			} else if (head_text[0] == '/') {
				dir = strdup(head_text);
			} else {
				dir = path_join(here, head_text);
			}
		}
		free(head_text);
		if (dir != NULL) {
			char *shown = strdup(dir);
			if (shown != NULL) {
				in_folder(dir, shown, last, hits, &used, max);
			}
			free(shown);
		}
		free(dir);
	} else if (typed[0] != '\0') {
		return jump_find(jump, typed, home, found, max);
	}
	for (size_t i = 0; i < used; i++) {
		found[i] = hits[i].path;
	}
	return used;
}

void jump_marks(const char *pattern, const char *text, bool *marks) {
	size_t length = strlen(text);
	memset(marks, 0, length);
	char squeezed[128];
	squeeze(pattern, squeezed, sizeof(squeezed));
	size_t m = strlen(squeezed);
	if (m == 0) {
		return;
	}
	/* Forward to where the last character is matched, then back to the tightest start. */
	size_t at = 0, i = 0;
	for (; i < length && at < m; i++) {
		if (tolower((unsigned char)text[i]) == tolower((unsigned char)squeezed[at])) {
			at++;
		}
	}
	if (at < m) {
		return;
	}
	size_t end = i;
	for (size_t j = m; j > 0; j--) {
		while (end > 0 && tolower((unsigned char)text[end - 1]) != tolower((unsigned char)squeezed[j - 1])) {
			end--;
		}
		marks[--end] = true;
	}
}

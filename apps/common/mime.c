#define _GNU_SOURCE
#include <ctype.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "path.h"
#include "mime.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

static const char *test_root;

void mime_test_root(const char *root) {
	test_root = root;
}

/* --- Where the database is ----------------------------------------------------- */

/* The mime directories, the user's first. */
static size_t mime_dirs(char **dirs, size_t max) {
	size_t count = 0;
	if (test_root != NULL) {
		/* Directories separated by colons, as XDG_DATA_DIRS has them. */
		char *copy = strdup(test_root);
		for (char *at = copy, *next; copy != NULL && at != NULL && count < max; at = next) {
			next = strchr(at, ':');
			if (next != NULL) {
				*next++ = '\0';
			}
			dirs[count++] = strdup(at);
		}
		free(copy);
		return count;
	}
	const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
	if (data != NULL && data[0] == '/') {
		dirs[count++] = path_join(data, "mime");
	} else if (home != NULL && home[0] != '\0') {
		char *share = path_join(home, ".local/share");
		dirs[count++] = share != NULL ? path_join(share, "mime") : NULL;
		free(share);
	}
	const char *list = getenv("XDG_DATA_DIRS");
	char *copy = strdup(list != NULL && list[0] != '\0' ? list : "/usr/local/share:/usr/share");
	for (char *at = copy, *next; copy != NULL && at != NULL && count < max; at = next) {
		next = strchr(at, ':');
		if (next != NULL) {
			*next++ = '\0';
		}
		if (at[0] == '/') {
			dirs[count++] = path_join(at, "mime");
		}
	}
	free(copy);
	return count;
}

/* A file of the database, whole, from the first directory that has it. */
static char *database_file(const char *name, const char *dir_for_one) {
	char *dirs[8] = {0};
	size_t count = mime_dirs(dirs, LENGTH(dirs));
	char *text = NULL;
	for (size_t i = 0; i < count; i++) {
		if (dirs[i] != NULL && text == NULL) {
			char *path = path_join(dirs[i], name);
			FILE *file = path != NULL ? fopen(path, "r") : NULL;
			free(path);
			if (file != NULL) {
				size_t room = 1 << 16, used = 0;
				text = malloc(room);
				size_t got;
				while (text != NULL && (got = fread(text + used, 1, room - used - 1, file)) > 0) {
					used += got;
					if (used + 1 >= room) {
						room *= 2;
						char *grown = realloc(text, room);
						if (grown == NULL) {
							free(text);
							text = NULL;
							break;
						}
						text = grown;
					}
				}
				if (text != NULL) {
					text[used] = '\0';
				}
				fclose(file);
			}
		}
		free(dirs[i]);
	}
	(void)dir_for_one;
	return text;
}

/* The same file of every database, the user's first, run together: a user's
 * own (often empty) one adds to the system's and does not replace it. */
static char *database_all(const char *name) {
	char *dirs[8] = {0};
	size_t count = mime_dirs(dirs, LENGTH(dirs));
	char *all = strdup("");
	for (size_t i = 0; i < count; i++) {
		char *path = dirs[i] != NULL ? path_join(dirs[i], name) : NULL;
		FILE *file = path != NULL ? fopen(path, "r") : NULL;
		free(path);
		free(dirs[i]);
		while (file != NULL && all != NULL) {
			char chunk[8192];
			size_t got = fread(chunk, 1, sizeof(chunk), file);
			if (got == 0) {
				break;
			}
			size_t used = strlen(all);
			char *grown = realloc(all, used + got + 2);
			if (grown == NULL) {
				free(all);
				all = NULL;
				break;
			}
			all = grown;
			memcpy(all + used, chunk, got);
			all[used + got] = '\0';
		}
		if (file != NULL) {
			fclose(file);
			/* A file that does not end in a line break does not run into the next. */
			size_t used = all != NULL ? strlen(all) : 0;
			if (used > 0 && all[used - 1] != '\n') {
				char *grown = realloc(all, used + 2);
				if (grown != NULL) {
					all = grown;
					all[used] = '\n';
					all[used + 1] = '\0';
				}
			}
		}
	}
	return all;
}

/* --- Types, interned ------------------------------------------------------------- */

static char **types;
static size_t type_count, type_room;

static const char *intern(const char *text, size_t length) {
	for (size_t i = 0; i < type_count; i++) {
		if (strncmp(types[i], text, length) == 0 && types[i][length] == '\0') {
			return types[i];
		}
	}
	if (type_count == type_room) {
		size_t more = type_room == 0 ? 256 : type_room * 2;
		char **grown = realloc(types, more * sizeof(*grown));
		if (grown == NULL) {
			return NULL;
		}
		types = grown;
		type_room = more;
	}
	types[type_count] = strndup(text, length);
	return types[type_count] != NULL ? types[type_count++] : NULL;
}

/* --- Names to types ---------------------------------------------------------------- */

struct glob {
	const char *type;
	char *pattern;
	int weight;
	size_t length;
	bool exact;    /* the pattern has no wildcard */
	bool suffix;   /* "*" and then no wildcard */
	bool case_sensitive;
};

static struct glob *globs;
static size_t glob_count;
static bool globs_read;

static void globs_load(void) {
	globs_read = true;
	char *text = database_all("globs2");
	size_t room = 0;
	for (char *line = text, *next; line != NULL && *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next++ = '\0';
		}
		if (line[0] == '#') {
			continue;
		}
		/* weight:type:pattern[:flags] */
		char *type = strchr(line, ':');
		char *pattern = type != NULL ? strchr(type + 1, ':') : NULL;
		if (type == NULL || pattern == NULL) {
			continue;
		}
		*type++ = '\0';
		*pattern++ = '\0';
		char *flags = strchr(pattern, ':');
		if (flags != NULL) {
			*flags++ = '\0';
		}
		if (glob_count == room) {
			size_t more = room == 0 ? 2048 : room * 2;
			struct glob *grown = realloc(globs, more * sizeof(*grown));
			if (grown == NULL) {
				break;
			}
			globs = grown;
			room = more;
		}
		/* A glob that minds case is listed again without the flag, for readers
		 * that know none: taken too, *.C would match every .c file. */
		struct glob *before = glob_count > 0 ? &globs[glob_count - 1] : NULL;
		if (flags == NULL && before != NULL && before->case_sensitive &&
				before->type == intern(type, (size_t)(pattern - 1 - type)) &&
				strcmp(before->pattern, pattern) == 0) {
			continue;
		}
		bool wild = strpbrk(pattern, "*?[") != NULL;
		bool suffix = pattern[0] == '*' && strpbrk(pattern + 1, "*?[") == NULL;
		globs[glob_count] = (struct glob){
			.type = intern(type, (size_t)(pattern - 1 - type)),
			.pattern = strdup(pattern),
			.weight = atoi(line),
			.length = strlen(pattern),
			.exact = !wild,
			.suffix = suffix,
			.case_sensitive = flags != NULL && strstr(flags, "cs") != NULL,
		};
		if (globs[glob_count].type != NULL && globs[glob_count].pattern != NULL) {
			glob_count++;
		}
	}
	free(text);
}

static bool glob_matches(const struct glob *glob, const char *name, size_t length) {
	if (glob->exact) {
		return glob->case_sensitive ? strcmp(glob->pattern, name) == 0 : strcasecmp(glob->pattern, name) == 0;
	}
	if (glob->suffix) {
		size_t tail = glob->length - 1;
		if (tail > length) {
			return false;
		}
		return glob->case_sensitive ? strcmp(glob->pattern + 1, name + length - tail) == 0 :
			strcasecmp(glob->pattern + 1, name + length - tail) == 0;
	}
	return fnmatch(glob->pattern, name, glob->case_sensitive ? 0 : FNM_CASEFOLD) == 0;
}

const char *mime_of_name(const char *name) {
	if (!globs_read) {
		globs_load();
	}
	size_t length = strlen(name);
	const struct glob *best = NULL;
	for (size_t i = 0; i < glob_count; i++) {
		const struct glob *glob = &globs[i];
		/* The heavier glob, and of two as heavy the longer. */
		if (best != NULL && (glob->weight < best->weight ||
				(glob->weight == best->weight && glob->length <= best->length))) {
			continue;
		}
		if (glob_matches(glob, name, length)) {
			best = glob;
		}
	}
	if (best != NULL) {
		return best->type;
	}
	/* shared-mime-info has no *.cppm (a C++ module interface) yet. */
	if (length >= 5 && strcasecmp(name + length - 5, ".cppm") == 0) {
		const char *type = intern("text/x-c++src", strlen("text/x-c++src"));
		return type != NULL ? type : "text/x-c++src";
	}
	return "application/octet-stream";
}

/* --- By content ----------------------------------------------------------------------- */

static const char *by_content(const char *path, mode_t mode, off_t size) {
	if (size == 0) {
		return "application/x-zerosize";
	}
	unsigned char head[4096];
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	ssize_t got = fd >= 0 ? read(fd, head, sizeof(head)) : -1;
	if (fd >= 0) {
		close(fd);
	}
	if (got <= 0) {
		return "application/octet-stream";
	}
	if (got >= 4 && memcmp(head, "\x7f" "ELF", 4) == 0) {
		return (mode & 0111) != 0 ? "application/x-executable" : "application/x-sharedlib";
	}
	if (got >= 2 && head[0] == '#' && head[1] == '!') {
		return "application/x-shellscript";
	}
	if (got >= 8 && memcmp(head, "\x89PNG\r\n\x1a\n", 8) == 0) {
		return "image/png";
	}
	if (got >= 3 && head[0] == 0xff && head[1] == 0xd8 && head[2] == 0xff) {
		return "image/jpeg";
	}
	if (got >= 6 && (memcmp(head, "GIF87a", 6) == 0 || memcmp(head, "GIF89a", 6) == 0)) {
		return "image/gif";
	}
	if (got >= 12 && memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WEBP", 4) == 0) {
		return "image/webp";
	}
	if (got >= 5 && memcmp(head, "%PDF-", 5) == 0) {
		return "application/pdf";
	}
	if (got >= 4 && memcmp(head, "PK\x03\x04", 4) == 0) {
		return "application/zip";
	}
	/* Text: no NUL, and what is not plain is at least valid UTF-8. */
	for (ssize_t i = 0; i < got; i++) {
		if (head[i] == 0 || (head[i] < 0x20 && head[i] != '\n' && head[i] != '\r' && head[i] != '\t' &&
				head[i] != '\f' && head[i] != 0x1b)) {
			return "application/octet-stream";
		}
	}
	return "text/plain";
}

const char *mime_of_file(const char *path, const char *name, mode_t mode) {
	if (S_ISDIR(mode)) {
		return "inode/directory";
	}
	if (S_ISLNK(mode)) {
		return "inode/symlink";
	}
	if (S_ISFIFO(mode)) {
		return "inode/fifo";
	}
	if (S_ISSOCK(mode)) {
		return "inode/socket";
	}
	if (S_ISBLK(mode)) {
		return "inode/blockdevice";
	}
	if (S_ISCHR(mode)) {
		return "inode/chardevice";
	}
	const char *type = mime_of_name(name);
	if (strcmp(type, "application/octet-stream") != 0) {
		return type;
	}
	struct stat info;
	if (path != NULL && stat(path, &info) == 0) {
		return by_content(path, mode, info.st_size);
	}
	return type;
}

/* --- Relations and icons ---------------------------------------------------------------- */

struct pair {
	char *first, *second;
};

static struct pair *subclasses, *icon_files, *generic_files;
static size_t subclass_count, icon_file_count, generic_count;
static bool relations_read;

/* "a b" or "a:b" lines of a database file. */
static struct pair *pairs_load(const char *file, char separator, size_t *count) {
	char *text = database_all(file);
	struct pair *list = NULL;
	size_t room = 0;
	*count = 0;
	for (char *line = text, *next; line != NULL && *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next++ = '\0';
		}
		char *second = line[0] == '#' ? NULL : strchr(line, separator);
		if (second == NULL) {
			continue;
		}
		*second++ = '\0';
		if (*count == room) {
			size_t more = room == 0 ? 512 : room * 2;
			struct pair *grown = realloc(list, more * sizeof(*grown));
			if (grown == NULL) {
				break;
			}
			list = grown;
			room = more;
		}
		list[*count].first = strdup(line);
		list[*count].second = strdup(second);
		if (list[*count].first != NULL && list[*count].second != NULL) {
			(*count)++;
		}
	}
	free(text);
	return list;
}

static void pairs_free(struct pair *list, size_t count) {
	for (size_t i = 0; i < count; i++) {
		free(list[i].first);
		free(list[i].second);
	}
	free(list);
}

static void relations_load(void) {
	relations_read = true;
	subclasses = pairs_load("subclasses", ' ', &subclass_count);
	icon_files = pairs_load("icons", ':', &icon_file_count);
	generic_files = pairs_load("generic-icons", ':', &generic_count);
}

static const char *lookup(const struct pair *list, size_t count, const char *key) {
	for (size_t i = 0; i < count; i++) {
		if (strcmp(list[i].first, key) == 0) {
			return list[i].second;
		}
	}
	return NULL;
}

/* The parents of a type: the ones listed, then what every type is a kind of. */
static size_t parents_of(const char *type, const char **out, size_t max) {
	size_t count = 0;
	for (size_t i = 0; i < subclass_count && count < max; i++) {
		if (strcmp(subclasses[i].first, type) == 0) {
			out[count++] = subclasses[i].second;
		}
	}
	/* Every text type is plain text, every other something to open as bytes. */
	if (count < max && strncmp(type, "text/", 5) == 0 && strcmp(type, "text/plain") != 0) {
		out[count++] = "text/plain";
	}
	return count;
}

bool mime_is_a(const char *type, const char *other) {
	if (!relations_read) {
		relations_load();
	}
	if (strcmp(type, other) == 0) {
		return true;
	}
	const char *parents[8];
	size_t count = parents_of(type, parents, LENGTH(parents));
	for (size_t i = 0; i < count; i++) {
		if (mime_is_a(parents[i], other)) {
			return true;
		}
	}
	return strcmp(other, "application/octet-stream") == 0 && strncmp(type, "inode/", 6) != 0;
}

/* A name made from a type, kept: "image/png" is "image-png". */
static char **dashed;
static size_t dashed_count;

static const char *dash(const char *type) {
	for (size_t i = 0; i < dashed_count; i++) {
		size_t length = strlen(dashed[i]);
		bool same = strlen(type) == length;
		for (size_t c = 0; same && c < length; c++) {
			same = dashed[i][c] == (type[c] == '/' ? '-' : type[c]);
		}
		if (same) {
			return dashed[i];
		}
	}
	char **grown = realloc(dashed, (dashed_count + 1) * sizeof(*grown));
	if (grown == NULL) {
		return NULL;
	}
	dashed = grown;
	char *name = strdup(type);
	for (char *at = name; name != NULL && *at != '\0'; at++) {
		*at = *at == '/' ? '-' : *at;
	}
	dashed[dashed_count] = name;
	return name != NULL ? dashed[dashed_count++] : NULL;
}

size_t mime_icon_names(const char *type, const char **names, size_t max) {
	if (!relations_read) {
		relations_load();
	}
	size_t count = 0;
	/* The type, then what it is a kind of, breadth first, each by the name the
	 * database gives it and by its own name; the generic names at the end. */
	const char *queue[24];
	size_t head = 0, tail = 0;
	queue[tail++] = type;
	const char *generics[24];
	size_t generic_used = 0;
	while (head < tail && count + 2 < max) {
		const char *at = queue[head++];
		const char *given = lookup(icon_files, icon_file_count, at);
		const char *own = dash(at);
		if (given != NULL && count < max) {
			names[count++] = given;
		}
		if (own != NULL && count < max && (given == NULL || strcmp(given, own) != 0)) {
			names[count++] = own;
		}
		const char *generic = lookup(generic_files, generic_count, at);
		if (generic != NULL && generic_used < LENGTH(generics)) {
			generics[generic_used++] = generic;
		}
		const char *parents[8];
		size_t parent_count = parents_of(at, parents, LENGTH(parents));
		for (size_t i = 0; i < parent_count && tail < LENGTH(queue); i++) {
			queue[tail++] = parents[i];
		}
	}
	for (size_t i = 0; i < generic_used && count < max; i++) {
		bool seen = false;
		for (size_t j = 0; j < count; j++) {
			seen = seen || strcmp(names[j], generics[i]) == 0;
		}
		if (!seen) {
			names[count++] = generics[i];
		}
	}
	if (count < max) {
		names[count++] = strncmp(type, "inode/", 6) == 0 ? "unknown" : "application-x-generic";
	}
	return count;
}

/* --- What a type is called ----------------------------------------------------------------- */

static struct {
	char *type, *comment;
} comments[128];
static size_t comment_count;

const char *mime_comment(const char *type) {
	for (size_t i = 0; i < comment_count; i++) {
		if (strcmp(comments[i].type, type) == 0) {
			return comments[i].comment;
		}
	}
	char *file = NULL, *text = NULL;
	if (asprintf(&file, "%s.xml", type) >= 0) {
		text = database_file(file, NULL);
	}
	free(file);
	char *comment = NULL;
	/* The first <comment> without a language is the English one. */
	char *start = text != NULL ? strstr(text, "<comment>") : NULL;
	char *end = start != NULL ? strstr(start, "</comment>") : NULL;
	if (start != NULL && end != NULL) {
		start += 9;
		comment = strndup(start, (size_t)(end - start));
		/* The entities XML has. */
		for (char *at = comment; at != NULL && *at != '\0'; at++) {
			static const struct {
				const char *entity;
				char replacement;
			} entities[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
			for (size_t i = 0; i < LENGTH(entities); i++) {
				size_t length = strlen(entities[i].entity);
				if (strncmp(at, entities[i].entity, length) == 0) {
					*at = entities[i].replacement;
					memmove(at + 1, at + length, strlen(at + length) + 1);
					break;
				}
			}
		}
	}
	free(text);
	if (comment == NULL) {
		comment = strdup(type);
	}
	if (comment_count < LENGTH(comments) && comment != NULL) {
		comments[comment_count].type = strdup(type);
		comments[comment_count].comment = comment;
		return comments[comment_count++].comment;
	}
	/* The cache is full: the oldest is let go to make room. */
	free(comments[0].type);
	free(comments[0].comment);
	memmove(&comments[0], &comments[1], (LENGTH(comments) - 1) * sizeof(comments[0]));
	comments[LENGTH(comments) - 1].type = strdup(type);
	comments[LENGTH(comments) - 1].comment = comment;
	return comment;
}

void mime_close(void) {
	for (size_t i = 0; i < glob_count; i++) {
		free(globs[i].pattern);
	}
	free(globs);
	globs = NULL;
	glob_count = 0;
	globs_read = false;
	for (size_t i = 0; i < type_count; i++) {
		free(types[i]);
	}
	free(types);
	types = NULL;
	type_count = type_room = 0;
	pairs_free(subclasses, subclass_count);
	pairs_free(icon_files, icon_file_count);
	pairs_free(generic_files, generic_count);
	subclasses = icon_files = generic_files = NULL;
	subclass_count = icon_file_count = generic_count = 0;
	relations_read = false;
	for (size_t i = 0; i < dashed_count; i++) {
		free(dashed[i]);
	}
	free(dashed);
	dashed = NULL;
	dashed_count = 0;
	for (size_t i = 0; i < comment_count; i++) {
		free(comments[i].type);
		free(comments[i].comment);
	}
	comment_count = 0;
}

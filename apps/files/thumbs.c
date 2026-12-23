#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "file.h"
#include "fs.h"
#include "mime.h"
#include "proc.h"
#include "thumbs.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

enum {
	thumbnailer_limit_ms = 30000,
};

static const char *test_cache, *test_data;
static void (*changed_callback)(void);

void thumbs_test_dirs(const char *cache, const char *data) {
	test_cache = cache;
	test_data = data;
}

/* --- MD5 (RFC 1321), for the names -------------------------------------------- */

static uint32_t rotate(uint32_t value, int bits) {
	return value << bits | value >> (32 - bits);
}

void thumb_md5(const char *text, char hex[33]) {
	static const uint32_t k[64] = {
		0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
		0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
		0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
		0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
		0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
		0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
		0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
		0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
	};
	static const int shifts[64] = {
		7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
		5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
		4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
		6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
	};
	uint32_t state[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
	size_t length = strlen(text);
	size_t padded = ((length + 8) / 64 + 1) * 64;
	unsigned char *data = calloc(padded, 1);
	if (data == NULL) {
		hex[0] = '\0';
		return;
	}
	memcpy(data, text, length);
	data[length] = 0x80;
	uint64_t bits = (uint64_t)length * 8;
	for (int i = 0; i < 8; i++) {
		data[padded - 8 + (size_t)i] = (unsigned char)(bits >> (8 * i));
	}
	for (size_t block = 0; block < padded; block += 64) {
		uint32_t words[16];
		for (int i = 0; i < 16; i++) {
			const unsigned char *at = &data[block + (size_t)i * 4];
			words[i] = (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
		}
		uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
		for (int i = 0; i < 64; i++) {
			uint32_t f;
			int g;
			if (i < 16) {
				f = (b & c) | (~b & d);
				g = i;
			} else if (i < 32) {
				f = (d & b) | (~d & c);
				g = (5 * i + 1) % 16;
			} else if (i < 48) {
				f = b ^ c ^ d;
				g = (3 * i + 5) % 16;
			} else {
				f = c ^ (b | ~d);
				g = (7 * i) % 16;
			}
			uint32_t next = d;
			d = c;
			c = b;
			b = b + rotate(a + f + k[i] + words[g], shifts[i]);
			a = next;
		}
		state[0] += a;
		state[1] += b;
		state[2] += c;
		state[3] += d;
	}
	free(data);
	for (int i = 0; i < 16; i++) {
		snprintf(hex + i * 2, 3, "%02x", (unsigned)(state[i / 4] >> (8 * (i % 4)) & 0xff));
	}
}

/* --- Names ---------------------------------------------------------------------- */

/* A file's URI as GLib writes it, which is what everyone else's thumbnails
 * are named by: the characters allowed in a path stay as they are. */
char *thumb_uri(const char *path) {
	char *uri = malloc(strlen(path) * 3 + 8), *at = uri;
	if (uri == NULL) {
		return NULL;
	}
	at += sprintf(at, "file://");
	for (const unsigned char *c = (const unsigned char *)path; *c != '\0'; c++) {
		if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
				strchr("-._~!$&'()*+,;=:@/", *c) != NULL) {
			*at++ = (char)*c;
		} else {
			at += sprintf(at, "%%%02X", *c);
		}
	}
	*at = '\0';
	return uri;
}

const char *thumb_class(int box, int *pixels) {
	static const struct {
		const char *name;
		int pixels;
	} classes[] = {{"normal", 128}, {"large", 256}, {"x-large", 512}, {"xx-large", 1024}};
	for (size_t i = 0; i < LENGTH(classes); i++) {
		if (box <= classes[i].pixels || i == LENGTH(classes) - 1) {
			if (pixels != NULL) {
				*pixels = classes[i].pixels;
			}
			return classes[i].name;
		}
	}
	return "normal";
}

static char *cache_root(void) {
	if (test_cache != NULL) {
		return path_join(test_cache, "thumbnails");
	}
	const char *cache = getenv("XDG_CACHE_HOME");
	if (cache != NULL && cache[0] == '/') {
		return path_join(cache, "thumbnails");
	}
	const char *home = getenv("HOME");
	if (home == NULL || home[0] == '\0') {
		return NULL;
	}
	char *base = path_join(home, ".cache");
	char *root = base != NULL ? path_join(base, "thumbnails") : NULL;
	free(base);
	return root;
}

/* --- The thumbnailers --------------------------------------------------------------- */

struct thumbnailer {
	char *exec;
	char *try_exec;
	char **mimes;
	size_t mime_count;
};

static struct thumbnailer *thumbnailers;
static size_t thumbnailer_count;
static bool thumbnailers_read;

static void thumbnailer_read(const char *file) {
	FILE *in = fopen(file, "r");
	if (in == NULL) {
		return;
	}
	char *line = NULL;
	size_t room = 0;
	bool in_entry = false;
	struct thumbnailer entry = {0};
	while (getline(&line, &room, in) > 0) {
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '[') {
			in_entry = strcmp(line, "[Thumbnailer Entry]") == 0;
		} else if (in_entry && strncmp(line, "Exec=", 5) == 0 && entry.exec == NULL) {
			entry.exec = strdup(line + 5);
		} else if (in_entry && strncmp(line, "TryExec=", 8) == 0 && entry.try_exec == NULL) {
			entry.try_exec = strdup(line + 8);
		} else if (in_entry && strncmp(line, "MimeType=", 9) == 0 && entry.mimes == NULL) {
			for (char *at = line + 9, *next; at != NULL && *at != '\0'; at = next) {
				next = strchr(at, ';');
				if (next != NULL) {
					*next++ = '\0';
				}
				if (at[0] == '\0') {
					continue;
				}
				char **grown = realloc(entry.mimes, (entry.mime_count + 1) * sizeof(*grown));
				if (grown == NULL) {
					break;
				}
				entry.mimes = grown;
				entry.mimes[entry.mime_count] = strdup(at);
				if (entry.mimes[entry.mime_count] != NULL) {
					entry.mime_count++;
				}
			}
		}
	}
	free(line);
	fclose(in);
	struct thumbnailer *grown = entry.exec != NULL ? realloc(thumbnailers, (thumbnailer_count + 1) *
		sizeof(*grown)) : NULL;
	if (grown != NULL) {
		thumbnailers = grown;
		thumbnailers[thumbnailer_count++] = entry;
		return;
	}
	free(entry.exec);
	free(entry.try_exec);
	for (size_t i = 0; i < entry.mime_count; i++) {
		free(entry.mimes[i]);
	}
	free(entry.mimes);
}

static int compare_names(const void *a, const void *b) {
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static void thumbnailers_load(void) {
	thumbnailers_read = true;
	char *dirs[10] = {0};
	size_t count = 0;
	if (test_data != NULL) {
		dirs[count++] = path_join(test_data, "thumbnailers");
	} else {
		const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
		if (data != NULL && data[0] == '/') {
			dirs[count++] = path_join(data, "thumbnailers");
		} else if (home != NULL && home[0] != '\0') {
			char *share = path_join(home, ".local/share");
			dirs[count++] = share != NULL ? path_join(share, "thumbnailers") : NULL;
			free(share);
		}
		const char *list = getenv("XDG_DATA_DIRS");
		char *copy = strdup(list != NULL && list[0] != '\0' ? list : "/usr/local/share:/usr/share");
		for (char *at = copy, *next; copy != NULL && at != NULL && count < LENGTH(dirs); at = next) {
			next = strchr(at, ':');
			if (next != NULL) {
				*next++ = '\0';
			}
			if (at[0] == '/') {
				dirs[count++] = path_join(at, "thumbnailers");
			}
		}
		free(copy);
	}
	for (size_t i = 0; i < count; i++) {
		DIR *dir = dirs[i] != NULL ? opendir(dirs[i]) : NULL;
		char **names = NULL;
		size_t name_count = 0, room = 0;
		for (struct dirent *item; dir != NULL && (item = readdir(dir)) != NULL;) {
			size_t length = strlen(item->d_name);
			if (length <= 12 || strcmp(item->d_name + length - 12, ".thumbnailer") != 0) {
				continue;
			}
			if (name_count == room) {
				room = room == 0 ? 16 : room * 2;
				char **grown = realloc(names, room * sizeof(*grown));
				if (grown == NULL) {
					break;
				}
				names = grown;
			}
			names[name_count] = strdup(item->d_name);
			if (names[name_count] != NULL) {
				name_count++;
			}
		}
		if (dir != NULL) {
			closedir(dir);
		}
		/* In name order, so that the one that wins is the same each time. */
		if (name_count > 1) {
			qsort(names, name_count, sizeof(*names), compare_names);
		}
		for (size_t n = 0; n < name_count; n++) {
			char *path = path_join(dirs[i], names[n]);
			if (path != NULL) {
				thumbnailer_read(path);
			}
			free(path);
			free(names[n]);
		}
		free(names);
		free(dirs[i]);
	}
}

/* The thumbnailer for a type whose program is there, or NULL. */
static const struct thumbnailer *thumbnailer_for(const char *mime) {
	if (!thumbnailers_read) {
		thumbnailers_load();
	}
	for (size_t i = 0; i < thumbnailer_count; i++) {
		const struct thumbnailer *entry = &thumbnailers[i];
		for (size_t m = 0; m < entry->mime_count; m++) {
			if (strcmp(entry->mimes[m], mime) == 0) {
				if (entry->try_exec != NULL && !proc_found(entry->try_exec)) {
					break;
				}
				return entry;
			}
		}
	}
	return NULL;
}

/* An Exec line split into words, as the desktop entry specification says
 * (double quotes, a backslash inside them), with the codes filled in: %i the
 * file, %u its URI, %o the picture to make, %s its size. */
static char **exec_words(const char *exec, const char *input, const char *uri, const char *output,
		int size) {
	char **words = calloc(strlen(exec) / 2 + 2, sizeof(*words));
	size_t count = 0;
	const char *at = exec;
	while (words != NULL && *at != '\0') {
		while (*at == ' ') {
			at++;
		}
		if (*at == '\0') {
			break;
		}
		/* A code is two characters and may come as often as it likes in a word. */
		size_t longest = strlen(input) > strlen(uri) ? strlen(input) : strlen(uri);
		longest = longest > strlen(output) ? longest : strlen(output);
		char *word = calloc(1, strlen(exec) + (strlen(exec) / 2 + 1) * (longest + 12) + 64);
		if (word == NULL) {
			break;
		}
		size_t used = 0;
		bool quoted = false;
		for (; *at != '\0' && (quoted || *at != ' '); at++) {
			if (*at == '"') {
				quoted = !quoted;
			} else if (quoted && *at == '\\' && at[1] != '\0') {
				word[used++] = *++at;
			} else if (*at == '%' && at[1] != '\0') {
				at++;
				if (*at == 'i') {
					used += (size_t)sprintf(word + used, "%s", input);
				} else if (*at == 'u') {
					used += (size_t)sprintf(word + used, "%s", uri);
				} else if (*at == 'o') {
					used += (size_t)sprintf(word + used, "%s", output);
				} else if (*at == 's') {
					used += (size_t)sprintf(word + used, "%d", size);
				} else if (*at == '%') {
					word[used++] = '%';
				}
			} else {
				word[used++] = *at;
			}
		}
		word[used] = '\0';
		words[count++] = word;
	}
	return words;
}

/* --- Asking for one --------------------------------------------------------------------- */

struct request {
	char *name;       /* <md5>.png */
	char *class_dir;  /* the cache folder it is made in */
	char *temporary;
	char *final;
	char *fail;       /* the mark that it could not be made */
	char *uri;
	char *mime;
	time_t mtime;
	off_t size;
	struct request *next;
};

static struct request *pending;
/* The mark that one could not be made could not be saved either (a full disk,
 * a cache that is not writable), so it would be run again at every redraw:
 * none is started until the folder is left. */
static bool unmarked;

static void request_free(struct request *request) {
	free(request->name);
	free(request->class_dir);
	free(request->temporary);
	free(request->final);
	free(request->fail);
	free(request->uri);
	free(request->mime);
	free(request);
}

static bool valid(const char *file, time_t mtime, off_t size) {
	char text[64];
	if (!image_text(file, "Thumb::MTime", text, sizeof(text)) || atoll(text) != (long long)mtime) {
		return false;
	}
	/* The size is checked where it is told. */
	return !image_text(file, "Thumb::Size", text, sizeof(text)) || atoll(text) == (long long)size;
}

/* What the thumbnailer made, with what a thumbnail says of its file added. */
static void request_finish(enum proc_end end, const char *output, void *data) {
	struct request *request = data;
	bool ok = end == PROC_OK;
	char mtime[32], size[32];
	snprintf(mtime, sizeof(mtime), "%lld", (long long)request->mtime);
	snprintf(size, sizeof(size), "%lld", (long long)request->size);
	const char *keys[] = {"Thumb::URI", "Thumb::MTime", "Thumb::Size", "Thumb::Mimetype"};
	const char *values[] = {request->uri, mtime, size, request->mime};
	struct image *made = ok ? image_load(request->temporary) : NULL;
	if (made != NULL) {
		if (!image_save(request->final, made, keys, values, LENGTH(keys))) {
			ok = false;
		}
		image_free(made);
	} else {
		ok = false;
	}
	unlink(request->temporary);
	if (!ok) {
		/* A mark that it cannot be done, a picture of one clear pixel. */
		struct image *mark = image_new(1, 1);
		if (mark == NULL || !image_save(request->fail, mark, keys, values, 3)) {
			unmarked = true;
		}
		image_free(mark);
	}
	for (struct request **at = &pending; *at != NULL; at = &(*at)->next) {
		if (*at == request) {
			*at = request->next;
			break;
		}
	}
	request_free(request);
	if (changed_callback != NULL) {
		changed_callback();
	}
}

void thumbs_init(void (*changed)(void)) {
	changed_callback = changed;
}

static struct image *lookup(const char *path, const char *mime, time_t mtime, off_t size, int box,
		enum thumb_state *state, bool load) {
	*state = THUMB_NONE;
	char *root = cache_root();
	char *uri = thumb_uri(path);
	if (root == NULL || uri == NULL) {
		free(root);
		free(uri);
		return NULL;
	}
	/* No thumbnails of thumbnails: each would be a new file that needs one. */
	size_t root_length = strlen(root);
	if (strncmp(path, root, root_length) == 0 && path[root_length] == '/') {
		free(root);
		free(uri);
		return NULL;
	}
	int pixels;
	const char *class_name = thumb_class(box, &pixels);
	char hex[33], name[48];
	thumb_md5(uri, hex);
	snprintf(name, sizeof(name), "%s.png", hex);
	char *class_dir = path_join(root, class_name);
	char *final = class_dir != NULL ? path_join(class_dir, name) : NULL;
	struct image *result = NULL;
	if (final != NULL && access(final, R_OK) == 0 && valid(final, mtime, size)) {
		if (!load) {
			*state = THUMB_NONE; /* there is one: nothing to ask for */
			goto out;
		}
		struct image *whole = image_load(final);
		result = whole != NULL ? image_fit(whole, box, box) : NULL;
		image_free(whole);
		*state = result != NULL ? THUMB_UNKNOWN : THUMB_NONE;
		goto out;
	}
	/* Tried before and could not be done, and the file is as it was. */
	char *fail_root = path_join(root, "fail");
	char *fail_dir = fail_root != NULL ? path_join(fail_root, "tw-files") : NULL;
	char *fail = fail_dir != NULL ? path_join(fail_dir, name) : NULL;
	free(fail_root);
	if (fail != NULL && access(fail, R_OK) == 0 && valid(fail, mtime, size)) {
		free(fail_dir);
		free(fail);
		goto out;
	}
	const struct thumbnailer *thumbnailer = mime != NULL ? thumbnailer_for(mime) : NULL;
	if (thumbnailer == NULL) {
		free(fail_dir);
		free(fail);
		goto out; /* nothing makes a thumbnail of this */
	}
	/* Already being made: wait for it. */
	for (const struct request *at = pending; at != NULL; at = at->next) {
		if (strcmp(at->name, name) == 0 && strcmp(at->class_dir, class_dir) == 0) {
			*state = THUMB_PENDING;
			free(fail_dir);
			free(fail);
			goto out;
		}
	}
	if (unmarked || !file_make_path(class_dir, 0700) || fail_dir == NULL || !file_make_path(fail_dir, 0700)) {
		free(fail_dir);
		free(fail);
		goto out;
	}
	struct request *request = calloc(1, sizeof(*request));
	char *temporary = NULL;
	if (request == NULL || asprintf(&temporary, "%s/.tw-files-%d-%s", class_dir,
			(int)getpid(), name) < 0 /* another window may want it too */) {
		free(request);
		free(fail_dir);
		free(fail);
		goto out;
	}
	*request = (struct request){
		.name = strdup(name),
		.class_dir = strdup(class_dir),
		.temporary = temporary,
		.final = strdup(final),
		.fail = fail,
		.uri = uri,
		.mime = strdup(mime),
		.mtime = mtime,
		.size = size,
	};
	uri = NULL; /* the request has it */
	free(fail_dir);
	char **words = exec_words(thumbnailer->exec, path, request->uri, temporary, pixels);
	if (request->name == NULL || request->class_dir == NULL || request->final == NULL || words == NULL ||
			words[0] == NULL) {
		request_free(request);
		request = NULL;
	} else if (!proc_run((const char *const *)words, thumbnailer_limit_ms, 0, request_finish, request)) {
		/* Too many wait their turn: it is asked for again once some are
		 * done. */
		request_free(request);
		request = NULL;
		*state = THUMB_PENDING;
	}
	for (size_t i = 0; words != NULL && words[i] != NULL; i++) {
		free(words[i]);
	}
	free(words);
	if (request != NULL) {
		request->next = pending;
		pending = request;
		*state = THUMB_PENDING;
	}
out:
	free(root);
	free(uri);
	free(class_dir);
	free(final);
	return result;
}

struct image *thumb_get(const char *path, const char *mime, time_t mtime, off_t size, int box,
		enum thumb_state *state) {
	return lookup(path, mime, mtime, size, box, state, true);
}

void thumb_prefetch(const char *path, const char *mime, time_t mtime, off_t size, int box) {
	enum thumb_state state;
	lookup(path, mime, mtime, size, box, &state, false);
}

/* Takes a request off the list of those waited for. */
static void request_dropped(void *data) {
	struct request *request = data;
	for (struct request **at = &pending; *at != NULL; at = &(*at)->next) {
		if (*at == request) {
			*at = request->next;
			break;
		}
	}
	unlink(request->temporary);
	request_free(request);
}

void thumbs_leave(void) {
	unmarked = false;
	proc_forget(request_finish, request_dropped);
}

void thumbs_cancel(void) {
	proc_cancel();
	while (pending != NULL) {
		struct request *request = pending;
		pending = request->next;
		unlink(request->temporary);
		request_free(request);
	}
}

bool thumbs_busy(void) {
	return pending != NULL;
}

void thumbs_close(void) {
	thumbs_cancel();
	unmarked = false;
	for (size_t i = 0; i < thumbnailer_count; i++) {
		free(thumbnailers[i].exec);
		free(thumbnailers[i].try_exec);
		for (size_t m = 0; m < thumbnailers[i].mime_count; m++) {
			free(thumbnailers[i].mimes[m]);
		}
		free(thumbnailers[i].mimes);
	}
	free(thumbnailers);
	thumbnailers = NULL;
	thumbnailer_count = 0;
	thumbnailers_read = false;
}

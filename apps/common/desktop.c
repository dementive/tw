#define _GNU_SOURCE
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "desktop.h"
#include "file.h"
#include "path.h"
#include "proc.h"

/* Undoes a desktop entry's escapes in place: \s \n \t \r \\. */
static void unescape(char *value) {
	char *to = value;
	for (const char *from = value; *from != '\0'; from++) {
		if (*from != '\\' || from[1] == '\0') {
			*to++ = *from;
			continue;
		}
		from++;
		*to++ = *from == 's' ? ' ' : *from == 'n' ? '\n' : *from == 't' ? '\t' :
			*from == 'r' ? '\r' : *from;
	}
	*to = '\0';
}

/* Whether a list such as "GNOME;KDE;" names one of the desktops tw is
 * ("tw", from XDG_CURRENT_DESKTOP). */
static bool names_this_desktop(const char *list) {
	const char *desktops = getenv("XDG_CURRENT_DESKTOP");
	if (desktops == NULL) {
		return false;
	}
	for (const char *at = list; *at != '\0';) {
		size_t length = strcspn(at, ";");
		for (const char *ours = desktops; *ours != '\0';) {
			size_t our_length = strcspn(ours, ":");
			if (length > 0 && length == our_length && strncmp(at, ours, length) == 0) {
				return true;
			}
			ours += our_length + (ours[our_length] == ':');
		}
		at += length + (at[length] == ';');
	}
	return false;
}

struct scan {
	void (*add)(const struct desktop_entry *, void *);
	void *data;
};

static void entry_read(const struct scan *scan, const char *file, const char *id) {
	char *text = file_read(file);
	if (text == NULL) {
		return;
	}
	struct desktop_entry entry = {.id = id, .file = file};
	bool group = false, application = false, hidden = false;
	const char *try_exec = NULL;
	char *rest = text;
	for (char *line; (line = strsep(&rest, "\n")) != NULL;) {
		line[strcspn(line, "\r")] = '\0';
		if (*line == '[') {
			if (group) {
				break;
			}
			group = strcmp(line, "[Desktop Entry]") == 0;
			continue;
		}
		char *equals = strchr(line, '=');
		if (!group || *line == '#' || equals == NULL) {
			continue;
		}
		char *value = equals + 1;
		while (equals > line && equals[-1] == ' ') {
			equals--;
		}
		*equals = '\0';
		value += strspn(value, " ");
		unescape(value);
		const char **field = strcmp(line, "Name") == 0 ? &entry.name :
			strcmp(line, "GenericName") == 0 ? &entry.generic :
			strcmp(line, "Keywords") == 0 ? &entry.keywords :
			strcmp(line, "Exec") == 0 ? &entry.exec :
			strcmp(line, "Path") == 0 ? &entry.path :
			strcmp(line, "MimeType") == 0 ? &entry.mimes :
			strcmp(line, "TryExec") == 0 ? &try_exec : NULL;
		bool yes = strcmp(value, "true") == 0;
		if (field != NULL) {
			if (*field == NULL && *value != '\0') {
				*field = value;
			}
		} else if (strcmp(line, "Type") == 0) {
			application = strcmp(value, "Application") == 0;
		} else if (strcmp(line, "NoDisplay") == 0 || strcmp(line, "Hidden") == 0) {
			hidden |= yes;
		} else if (strcmp(line, "OnlyShowIn") == 0) {
			hidden |= !names_this_desktop(value);
		} else if (strcmp(line, "NotShowIn") == 0) {
			hidden |= names_this_desktop(value);
		} else if (strcmp(line, "Terminal") == 0) {
			entry.terminal = yes;
		} else if (strcmp(line, "PrefersNonDefaultGPU") == 0 || strcmp(line, "X-KDE-RunOnDiscreteGpu") == 0) {
			entry.gpu |= yes;
		}
	}
	entry.shown = application && !hidden && entry.name != NULL && entry.exec != NULL &&
		(try_exec == NULL || proc_found(try_exec));
	scan->add(&entry, scan->data);
	free(text);
}

/* A folder contributes its name and a dash to the desktop ID. Follow
 * links, but never descend into a directory already on this path. */
struct ancestor {
	dev_t device;
	ino_t inode;
	const struct ancestor *parent;
};

static void scan_dir(const struct scan *scan, const char *dir, char id[1024], size_t prefix,
		const struct ancestor *parent) {
	DIR *stream = opendir(dir);
	if (stream == NULL) {
		return;
	}
	struct stat here;
	if (fstat(dirfd(stream), &here) != 0) {
		closedir(stream);
		return;
	}
	for (const struct ancestor *up = parent; up != NULL; up = up->parent) {
		if (up->device == here.st_dev && up->inode == here.st_ino) {
			closedir(stream);
			return;
		}
	}
	struct ancestor current = {here.st_dev, here.st_ino, parent};
	for (struct dirent *item; (item = readdir(stream)) != NULL;) {
		size_t n = strlen(item->d_name);
		if (item->d_name[0] == '.' || prefix + n >= 1023) {
			continue;
		}
		bool folder = item->d_type == DT_DIR;
		if (item->d_type == DT_UNKNOWN || item->d_type == DT_LNK) {
			struct stat st;
			if (fstatat(dirfd(stream), item->d_name, &st, 0) != 0 || !(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode))) {
				continue;
			}
			folder = S_ISDIR(st.st_mode);
		} else if (!folder && item->d_type != DT_REG) {
			continue;
		}
		if (!folder && (n <= 8 || strcmp(item->d_name + n - 8, ".desktop") != 0)) {
			continue;
		}
		char *path = path_join(dir, item->d_name);
		if (path == NULL) {
			continue;
		}
		memcpy(id + prefix, item->d_name, n + 1);
		if (folder) {
			id[prefix + n] = '-';
			scan_dir(scan, path, id, prefix + n + 1, &current);
		} else {
			entry_read(scan, path, id);
		}
		free(path);
	}
	closedir(stream);
}

void desktop_scan(const char *dirs, void (*add)(const struct desktop_entry *, void *), void *data) {
	struct scan scan = {add, data};
	char id[1024];
	char *own = dirs == NULL ? path_home("XDG_DATA_HOME", ".local/share") : NULL;
	char *list = strdup(dirs != NULL ? dirs : path_data_system()), *rest = list;
	for (char *at = own != NULL ? own : strsep(&rest, ":"); at != NULL; at = strsep(&rest, ":")) {
		char *dir = *at == '/' ? path_join(at, "applications") : NULL;
		if (dir != NULL) {
			scan_dir(&scan, dir, id, 0, NULL);
			free(dir);
		}
	}
	free(own);
	free(list);
}

void argv_free(char **argv) {
	for (size_t i = 0; argv != NULL && argv[i] != NULL; i++) {
		free(argv[i]);
	}
	free(argv);
}

static bool push(char ***argv, size_t *count, char *value) {
	if (value == NULL) {
		return false;
	}
	/* One spare slot for the terminating NULL. */
	enum { batch = 16 };
	if (*count % batch == 0) {
		char **grown = reallocarray(*argv, *count + batch + 1, sizeof(*grown));
		if (grown == NULL) {
			free(value);
			return false;
		}
		*argv = grown;
	}
	(*argv)[(*count)++] = value;
	(*argv)[*count] = NULL;
	return true;
}

/* Quotes group words. Only a standalone %F or %U expands to several arguments. */
char **desktop_argv(const char *exec, const char *name, const char *file, char *const *paths, size_t count) {
	char **argv = NULL;
	size_t used = 0;
	const char *at = exec;
	while (*at != '\0') {
		at += strspn(at, " \t");
		if (*at == '\0') {
			break;
		}
		if (*at == '%' && (at[1] == 'F' || at[1] == 'U') && strchr(" \t", at[2]) != NULL) {
			for (size_t i = 0; i < count; i++) {
				if (!push(&argv, &used, at[1] == 'U' ? file_uri(paths[i]) : strdup(paths[i]))) {
					goto fail;
				}
			}
			at += 2;
			continue;
		}
		bool quoted = false, dropped = false;
		size_t length = 0, room = 0;
		char *word = NULL;
		while (*at && (quoted || (*at != ' ' && *at != '\t'))) {
			if (*at == '"') {
				quoted = !quoted;
				at++;
				continue;
			}
			const char *piece = at;
			char *uri = NULL;
			size_t n = 1;
			if (quoted && *at == '\\' && at[1] && strchr("\"`$\\", at[1])) {
				piece = at + 1;
				at += 2;
			} else if (*at == '%' && at[1]) {
				char code = at[1];
				at += 2;
				if (count && (code == 'u' || code == 'U')) {
					uri = file_uri(paths[0]);
					if (uri == NULL) {
						free(word);
						goto fail;
					}
					piece = uri;
				} else if (count && strchr("fFd", code)) {
					piece = paths[0];
				} else if (code == '%' || code == 'c' || code == 'k') {
					piece = code == '%' ? "%" : code == 'c' ? name : file;
				} else {
					dropped = true;
					continue;
				}
				n = piece != NULL ? strlen(piece) : 0;
				if (n == 0) {
					free(uri);
					dropped = true;
					continue;
				}
			} else {
				/* Copy a run of ordinary characters together. */
				n += strcspn(at + 1, quoted ? "\"\\%" : " \t\"%");
				at += n;
			}
			if (length + n + 1 > room) {
				room = 2 * (length + n + 1);
				char *grown = realloc(word, room);
				if (grown == NULL) {
					free(uri);
					free(word);
					goto fail;
				}
				word = grown;
			}
			memcpy(word + length, piece, n);
			length += n;
			free(uri);
		}
		if (word != NULL) {
			word[length] = '\0';
		} else if (dropped) {
			continue;
		} else {
			word = strdup("");
		}
		if (!push(&argv, &used, word)) {
			goto fail;
		}
	}
	return argv;
fail:
	argv_free(argv);
	return NULL;
}

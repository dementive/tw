#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/format.h"
#include "../common/mime.h"
#include "../common/path.h"
#include "../common/ui.h"
#include "config.h"
#include "core.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

/* The renderers, the first with the best score wins. More are added as they
 * are written: text is the one that takes whatever is left, as a hex dump. */
static const struct renderer *const renderers[] = {
#ifdef HAVE_MPV
	&renderer_video,
#endif
	&renderer_image,
	&renderer_model,
	&renderer_drawing,
	&renderer_text,
};

static bool verbose, embedded;
static char **files;
static size_t file_count, file_index;
/* Where each of them was in the list given, which the file manager knows them by. */
static size_t *file_places;
static const struct renderer *renderer;
static void *state;
static char error[256];
static int width = 800, height = 600, scale = 120;
static bool info_open;

/* --- The information panel ------------------------------------------------------------------ */

struct infobuf {
	char *lines[40];
	size_t count;
};

void info_add(struct infobuf *out, const char *label, const char *format, ...) {
	if (out->count == LENGTH(out->lines)) {
		return;
	}
	char value[512];
	va_list args;
	va_start(args, format);
	vsnprintf(value, sizeof(value), format, args);
	va_end(args);
	char *line = NULL;
	if (asprintf(&line, "%s\t%s", label, value) >= 0) {
		out->lines[out->count++] = line;
	}
}

static void info_draw(void) {
	struct infobuf out = {0};
	const char *path = core_current_path();
	struct stat info;
	if (path != NULL && stat(path, &info) == 0) {
		char size[32], modified[64], mode[16];
		size_format(size, sizeof(size), info.st_size);
		time_format(modified, sizeof(modified), info.st_mtime, time(NULL));
		snprintf(mode, sizeof(mode), "%04o", (unsigned)(info.st_mode & 07777));
		char *folder = path_parent(path);
		const struct passwd *user = getpwuid(info.st_uid);
		const struct group *group = getgrgid(info.st_gid);
		info_add(&out, "Name", "%s", path_base(path));
		info_add(&out, "Location", "%s", folder != NULL ? folder : "");
		info_add(&out, "Type", "%s", mime_comment(mime_of_file(path, path_base(path), info.st_mode)));
		info_add(&out, "Size", "%s (%lld bytes)", size, (long long)info.st_size);
		info_add(&out, "Modified", "%s", modified);
		info_add(&out, "Permissions", "%s  %s:%s", mode, user != NULL ? user->pw_name : "?",
			group != NULL ? group->gr_name : "?");
		free(folder);
	}
	if (renderer != NULL && state != NULL && renderer->info != NULL) {
		renderer->info(state, &out);
	}
	ui_font(font_size);
	int line = ui_line_height(), label_width = 0, value_width = 0;
	for (size_t i = 0; i < out.count; i++) {
		char *tab = strchr(out.lines[i], '\t');
		*tab = '\0';
		label_width = MAX(label_width, ui_text_width(out.lines[i], strlen(out.lines[i])));
		value_width = MAX(value_width, ui_text_width(tab + 1, strlen(tab + 1)));
	}
	int panel_width = label_width + value_width + 3 * padding;
	if (panel_width > width - 2 * padding) {
		panel_width = width - 2 * padding;
	}
	int panel_height = (int)out.count * (line + 4) + 2 * padding;
	int x = (width - panel_width) / 2, y = MAX(padding, (height - panel_height) / 3);
	ui_blend(0, 0, width, height, 0x000000, 110);
	ui_round(x - 1, y - 1, panel_width + 2, panel_height + 2, 9, colour_line, 255);
	ui_round(x, y, panel_width, panel_height, 8, colour_panel, 255);
	for (size_t i = 0; i < out.count; i++) {
		const char *label = out.lines[i], *value = label + strlen(label) + 1;
		int row = y + padding + (int)i * (line + 4);
		ui_text(x + padding, row, label, label_width, colour_dim);
		ui_text(x + padding + label_width + padding, row, value, panel_width - label_width - 3 * padding,
			colour_text);
		free(out.lines[i]);
	}
}

/* --- Opening a file ----------------------------------------------------------------------------- */

const char *core_current_path(void) {
	return file_index < file_count ? files[file_index] : NULL;
}

static bool unsaved;

static void title_update(void) {
	const char *path = core_current_path();
	char title[600];
	if (path == NULL) {
		core_title("Viewer");
		return;
	}
	if (file_count > 1) {
		snprintf(title, sizeof(title), "%s%s (%zu of %zu)", unsaved ? "\xe2\x80\xa2 " : "", path_base(path), file_index + 1, file_count);
	} else {
		snprintf(title, sizeof(title), "%s%s", unsaved ? "\xe2\x80\xa2 " : "", path_base(path));
	}
	core_title(title);
}

void core_modified(bool on) {
	if (on != unsaved) {
		unsaved = on;
		title_update();
		core_unsaved(on);
	}
}

static void close_current(void) {
	if (renderer != NULL && state != NULL) {
		renderer->close(state);
	}
	renderer = NULL;
	state = NULL;
	core_modified(false);
	core_timer(0);
	error[0] = '\0';
	info_open = false;
}

static void open_current(void) {
	close_current();
	const char *path = core_current_path();
	if (path == NULL) {
		return;
	}
	unsigned char head[8192];
	size_t head_length = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd >= 0) {
		ssize_t got = read(fd, head, sizeof(head));
		head_length = got > 0 ? (size_t)got : 0;
		close(fd);
	}
	struct stat info;
	const char *mime = stat(path, &info) == 0 ? mime_of_file(path, path_base(path), info.st_mode) :
		"application/octet-stream";
	const struct renderer *best = NULL;
	int best_score = 0;
	for (size_t i = 0; i < LENGTH(renderers); i++) {
		int score = renderers[i]->score(path, mime, head, head_length);
		if (score > best_score) {
			best_score = score;
			best = renderers[i];
		}
	}
	if (best == NULL) {
		snprintf(error, sizeof(error), "Nothing here shows %s", mime);
	} else if (best->load == NULL || (best = best->load(error, sizeof(error))) != NULL) {
		state = best->open(path, error, sizeof(error));
		if (state != NULL) {
			renderer = best;
			error[0] = '\0';
		}
	}
	if (verbose) {
		fprintf(stderr, "show %s %s\n", path, renderer != NULL ? renderer->name : "error");
		if (renderer == NULL) {
			fprintf(stderr, "because %s\n", error);
		}
	}
	title_update();
	core_redraw();
}

void core_init(bool say, bool embed) {
	verbose = say;
	embedded = embed;
}

void core_exit(void) {
	close_current();
	renderer_image_shutdown();
	for (size_t i = 0; i < file_count; i++) {
		free(files[i]);
	}
	free(files);
	files = NULL;
	file_count = 0;
	free(file_places);
	file_places = NULL;
	mime_close();
	font_close();
}

void core_files(char **paths, size_t count, size_t index) {
	for (size_t i = 0; i < file_count; i++) {
		free(files[i]);
	}
	free(files);
	files = paths;
	file_count = count;
	file_index = index < count ? index : 0;
	free(file_places);
	file_places = calloc(count + 1, sizeof(*file_places));
	for (size_t i = 0; file_places != NULL && i < count; i++) {
		file_places[i] = i;
	}
	open_current();
}

void core_size(int new_width, int new_height, int new_scale) {
	/* Drawing says the size each time: a size that is the same is no news, or
	 * every picture would ask for the next. */
	if (new_width == width && new_height == height && new_scale == scale) {
		return;
	}
	width = new_width;
	height = new_height;
	scale = new_scale;
	core_redraw();
}

/* --- Drawing -------------------------------------------------------------------------------------- */

void core_draw(struct picture *picture) {
	ui_begin(picture, scale);
	picture_fill(picture, 0, 0, picture->width, picture->height, colour_background);
	if (renderer != NULL && state != NULL) {
		renderer->draw(state, width, height);
	} else {
		ui_font(font_size + 2);
		const char *path = core_current_path();
		const char *name = path != NULL ? path_base(path) : "";
		ui_text(padding * 2, padding * 2, name, width - 4 * padding, colour_text);
		ui_font(font_size);
		ui_text(padding * 2, padding * 2 + ui_line_height() * 2, error[0] != '\0' ? error : "Nothing to show",
			width - 4 * padding, colour_dim);
	}
	if (info_open) {
		info_draw();
	}
}

/* --- Input ------------------------------------------------------------------------------------------ */

/* The file manager is told which file is shown now. */
static void select_current(void) {
	if (file_places != NULL) {
		core_selected(file_places[file_index]);
	}
}

static void step(int by) {
	if (file_count < 2) {
		return;
	}
	file_index = (file_index + (by < 0 ? file_count - 1 : 1)) % file_count;
	open_current();
	select_current();
}

void core_key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (info_open) {
		info_open = false;
		core_redraw();
		return;
	}
	if (renderer != NULL && state != NULL && renderer->key != NULL &&
			renderer->key(state, sym, text, mods)) {
		return;
	}
	if ((mods & WIN_CTRL) != 0 && (sym == XKB_KEY_q || sym == XKB_KEY_w)) {
		core_quit();
		return;
	}
	if (mods != 0) {
		return;
	}
	switch (sym) {
	case XKB_KEY_Escape:
	case XKB_KEY_space:
	case XKB_KEY_q:
		core_quit();
		break;
	case XKB_KEY_Left:
		step(-1);
		break;
	case XKB_KEY_Right:
		step(1);
		break;
	case XKB_KEY_i:
		info_open = true;
		core_redraw();
		break;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		if (embedded && core_current_path() != NULL) {
			core_open_window(core_current_path());
		}
		break;
	default:
		break;
	}
}

void core_button(int x, int y, unsigned button, bool pressed, unsigned mods) {
	if (info_open && pressed) {
		info_open = false;
		core_redraw();
		return;
	}
	if (renderer != NULL && state != NULL && renderer->button != NULL) {
		renderer->button(state, x, y, button, pressed, mods);
	}
}

void core_motion(int x, int y, unsigned mods) {
	/* For the tests: a click means nothing until the window is where they point. */
	core_say("pointer %d %d", x, y);
	if (renderer != NULL && state != NULL && renderer->motion != NULL) {
		renderer->motion(state, x, y, mods);
	}
}

void core_scroll(int x, int y, int delta, bool wheel, unsigned mods) {
	if (renderer != NULL && state != NULL && renderer->scroll != NULL) {
		renderer->scroll(state, x, y, delta, wheel, mods);
	}
}

void core_timer_fired(void) {
	if (renderer != NULL && state != NULL && renderer->timer != NULL) {
		renderer->timer(state);
	}
}

const char *core_path_at(long delta) {
	if (file_count == 0 || (delta != 0 && file_count < 2)) {
		return NULL;
	}
	long n = (long)file_count;
	return files[((long)file_index + delta % n + n) % n];
}

void core_remove_current(void) {
	if (file_index >= file_count) {
		return;
	}
	free(files[file_index]);
	memmove(&files[file_index], &files[file_index + 1], (file_count - file_index - 1) * sizeof(*files));
	if (file_places != NULL) {
		memmove(&file_places[file_index], &file_places[file_index + 1],
			(file_count - file_index - 1) * sizeof(*file_places));
	}
	file_count--;
	if (file_count == 0) {
		core_quit();
		return;
	}
	if (file_index >= file_count) {
		file_index = 0;
	}
	open_current();
	select_current();
}

void core_draw_status(const char *text) {
	ui_font(font_size);
	ui_fill(0, height - status_height, width, status_height, colour_panel);
	ui_text(padding, height - status_height + (status_height - ui_line_height()) / 2, text, width - 2 * padding,
		colour_dim);
}

void core_say(const char *format, ...) {
	if (verbose) {
		/* One write, so that what the file manager says to the same log is not run into it. */
		char line[1024];
		va_list args;
		va_start(args, format);
		int length = vsnprintf(line, sizeof(line) - 1, format, args);
		va_end(args);
		if (length > 0) {
			line[length < (int)sizeof(line) - 1 ? length : (int)sizeof(line) - 2] = '\n';
			if (write(2, line, (size_t)(length < (int)sizeof(line) - 1 ? length : (int)sizeof(line) - 2) + 1) < 0) {
				/* nowhere to say it */
			}
		}
	}
}

int core_width(void) {
	return width;
}

int core_height(void) {
	return height;
}

bool core_embedded(void) {
	return embedded;
}

bool core_verbose(void) {
	return verbose;
}

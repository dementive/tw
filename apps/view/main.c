/*
 * tw-view: shows a file, and the others in its folder, whatever they are. Run
 * as `tw-view file` it has a window of its own; run by tw-files for its
 * Quick Look (`--embed=FD`) it has none, and draws into two pictures in
 * shared memory that the file manager copies over its own window (proto.h).
 * Either way the viewer is core.c; this file is the two ways of being
 * shown.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "length.h"
#include "watch.h"
#include "../common/path.h"
#include "monotonic.h"

#include "../common/format.h"
#include "config.h"
#include "core.h"
#include "proc.h"
#include "proto.h"
#include "thumb.h"
#include "say.h"

static bool embedded;
static int socket_fd = -1;
static bool running;
static bool suspended; /* nobody can see the window: of its own, or the file manager's */

bool core_suspended(void) {
	return suspended;
}

static void suspended_set(bool on) {
	suspended = on;
}

/* --- The folder as a list ------------------------------------------------------------------------ */

static int compare_paths(const void *a, const void *b) {
	return name_compare(path_base(*(char *const *)a), path_base(*(char *const *)b));
}

/* The files of the folder a file is in, in the order the file manager lists
 * them, and where the file is among them. */
static char **siblings(const char *path, size_t *count, size_t *index) {
	char *folder = path_parent(path);
	DIR *dir = folder != NULL ? opendir(folder) : NULL;
	char **list = NULL;
	size_t used = 0, room = 0;
	bool hidden_ok = path_base(path)[0] == '.';
	for (struct dirent *item; dir != NULL && (item = readdir(dir)) != NULL;) {
		if (item->d_name[0] == '.' && (!hidden_ok || strcmp(item->d_name, ".") == 0 ||
				strcmp(item->d_name, "..") == 0)) {
			continue;
		}
		char *full = path_join(folder, item->d_name);
		struct stat info;
		if (full == NULL || stat(full, &info) != 0 || !S_ISREG(info.st_mode)) {
			free(full);
			continue;
		}
		if (used == room) {
			room = room == 0 ? 64 : room * 2;
			char **grown = realloc(list, room * sizeof(*grown));
			if (grown == NULL) {
				free(full);
				break;
			}
			list = grown;
		}
		list[used++] = full;
	}
	if (dir != NULL) {
		closedir(dir);
	}
	free(folder);
	if (used > 1) {
		qsort(list, used, sizeof(*list), compare_paths);
	}
	*index = (size_t)-1; /* not among them */
	for (size_t i = 0; i < used; i++) {
		if (strcmp(list[i], path) == 0) {
			*index = i;
		}
	}
	*count = used;
	return list;
}

/* Starts a program that outlives this one, and is not waited for. */
static bool spawn(char *const argv[]) {
	if (proc_spawn((const char *const *)argv, NULL)) {
		return true;
	}
	fprintf(stderr, "tw-view: cannot start %s: %s\n", argv[0], strerror(errno));
	return false;
}

void core_spawn(char *const argv[]) {
	spawn(argv);
}

void core_open_window(const char *path) {
	if (spawn((char *[]){"tw-view", (char *)path, NULL})) {
		core_quit();
	}
}

/* --- Own window ------------------------------------------------------------------------------------- */

static void win_draw_cb(struct picture *picture, int width, int height) {
	core_size(width, height, win_scale());
	core_draw(picture);
}

static unsigned held; /* buttons down, from BTN_LEFT up */

static void win_button_cb(int x, int y, uint32_t button, bool pressed, unsigned mods) {
	unsigned bit = button - BTN_LEFT < 32 ? 1u << (button - BTN_LEFT) : 0;
	held = pressed ? held | bit : held & ~bit;
	core_button(x, y, button, pressed, mods);
}

/* A button still down when the pointer is taken away is not heard of again,
 * and what it was dragging would follow the pointer when that is back. */
static void win_left_cb(void) {
	for (unsigned i = 0; i < 32; i++) {
		if ((held & 1u << i) != 0) {
			core_button(-1, -1, BTN_LEFT + i, false, 0);
		}
	}
	held = 0;
}

static const struct win_app window_app = {
	.app_id = "tw-view",
	.title = "Viewer",
	.font = font,
	.width = first_width,
	.height = first_height,
	.draw = win_draw_cb,
	.key = core_key,
	.button = win_button_cb,
	.motion = core_motion,
	.left = win_left_cb,
	.scroll = core_scroll,
	.timer = core_timer_fired,
	.closed = core_close,
	.suspended = suspended_set,
};

/* --- Embedded ----------------------------------------------------------------------------------------- */

static struct {
	struct picture picture;
	bool busy;      /* the file manager has not said it is done with it */
} buffers[vp_buffers];
static int timer_fd = -1;
static bool dirty;
static int new_width, new_height, new_scale;
static int generation;
static struct vp_out outgoing;
static bool sent; /* a picture of this size is with the file manager */
static struct watch watched[8];

static bool send_value(enum vp_type type, int value) {
	struct vp_msg message = vp_make(type, value, type == VP_FRAME ? generation : 0, 0, 0, 0);
	if (!vp_submit(&outgoing, socket_fd, message, NULL, 0)) {
		running = false;
		return false;
	}
	return true;
}

static void buffers_free(void) {
	for (size_t i = 0; i < LENGTH(buffers); i++) {
		if (buffers[i].picture.pixels != NULL) {
			picture_drop(&buffers[i].picture);
		}
		buffers[i].busy = false;
	}
}

/* New pictures for a new size, handed to the file manager. */
static void buffers_make(int width, int height, int scale) {
	buffers_free();
	sent = false;
	int pixels_w = scaled_px(width, scale), pixels_h = scaled_px(height, scale);
	if (pixels_w <= 0 || pixels_h <= 0 || pixels_w > vp_pixels_max || pixels_h > vp_pixels_max) {
		return;
	}
	int fds[vp_buffers];
	for (size_t i = 0; i < LENGTH(buffers); i++) {
		if (!picture_open(&buffers[i].picture, pixels_w, pixels_h)) {
			buffers_free();
			return;
		}
		fds[i] = buffers[i].picture.fd;
	}
	/* A release already on its way from the old pair must not free a new picture. */
	generation = generation == INT32_MAX ? 1 : generation + 1;
	struct vp_msg message = {.type = VP_BUFFERS, .buffers = {pixels_w, pixels_h, generation}};
	if (!vp_submit(&outgoing, socket_fd, message, fds, vp_buffers)) {
		buffers_free();
		running = false;
	}
}

static void (*clipboard_done)(const char *text, size_t length);

static void embedded_message(const struct vp_msg *message, int *fds, int fd_count) {
	switch ((enum vp_type)message->type) {
	case VP_CLIP_DATA: {
		void (*done)(const char *, size_t) = clipboard_done;
		clipboard_done = NULL;
		char *text = fd_count == 1 ? vp_read_clip(fds[0], message) : NULL;
		if (done != NULL) {
			done(text, text != NULL ? (size_t)message->a : 0);
		}
		free(text);
		break;
	}
	case VP_FILES:
		if (fd_count == 1 && message->files.index >= 0 && message->files.index < message->files.count) {
			char **list = vp_read_files(fds[0], message->files.count);
			if (list != NULL) {
				core_files(list, (size_t)message->files.count, (size_t)message->files.index);
			}
		}
		break;
	case VP_SIZE:
		core_size(message->size.width, message->size.height, message->size.scale);
		/* Several sizes may arrive together. Only allocate the pair we draw. */
		new_width = message->size.width;
		new_height = message->size.height;
		new_scale = message->size.scale;
		dirty = true;
		break;
	case VP_KEY:
		core_key((xkb_keysym_t)message->key.sym, message->text, (unsigned)message->key.mods);
		break;
	case VP_BUTTON:
		core_button(message->pointer.x, message->pointer.y, (unsigned)message->pointer.value,
			message->pointer.state != 0, (unsigned)message->pointer.mods);
		break;
	case VP_MOTION:
		core_motion(message->pointer.x, message->pointer.y, (unsigned)message->pointer.mods);
		break;
	case VP_SCROLL:
		core_scroll(message->pointer.x, message->pointer.y, message->pointer.value,
			message->pointer.state != 0, (unsigned)message->pointer.mods);
		break;
	case VP_RELEASE:
		if ((message->b == 0 || message->b == generation) && message->a >= 0 && (size_t)message->a < LENGTH(buffers)) {
			buffers[message->a].busy = false;
		}
		break;
	case VP_CLOSE:
		running = false;
		break;
	case VP_ASK_CLOSE:
		core_close();
		break;
	case VP_SUSPENDED:
		suspended = message->a != 0;
		say("viewer suspended %s", suspended ? "on" : "off");
		break;
	default:
		break;
	}
	vp_close_fds(fds, fd_count);
}

/* Draws into a picture the file manager is not using, if something changed. */
static void embedded_paint(void) {
	/* As win.c has it: nothing for nobody, but for a first picture to show. */
	if (!dirty || outgoing.first != NULL || (suspended && sent && new_scale == 0)) {
		return;
	}
	if (new_scale != 0) {
		buffers_make(new_width, new_height, new_scale);
		new_scale = 0;
		if (outgoing.first != NULL || !running) {
			return;
		}
	}
	for (size_t i = 0; i < LENGTH(buffers); i++) {
		if (buffers[i].picture.pixels != NULL && !buffers[i].busy) {
			dirty = false;
			core_draw(&buffers[i].picture);
			if (send_value(VP_FRAME, (int)i)) {
				buffers[i].busy = true;
				sent = true;
				say("viewer frame");
			}
			return;
		}
	}
}

static void embedded_run(void) {
	running = true;
	timer_fd = timer_open();
	while (running || outgoing.first != NULL) {
		if (running) {
			embedded_paint();
		}
		if (!running && outgoing.first == NULL) {
			break;
		}
		struct pollfd fds[2 + LENGTH(watched)];
		fds[0] = (struct pollfd){socket_fd, running ? POLLIN : 0, 0};
		if (outgoing.first != NULL) {
			fds[0].events |= POLLOUT;
		}
		fds[1] = (struct pollfd){timer_fd, POLLIN, 0};
		watch_poll(WATCHES(watched), fds + 2);
		/* No timeout: when nothing is happening, nothing runs. */
		if (poll(fds, running ? LENGTH(fds) : 1, -1) < 0) {
			if (errno == EINTR) {
				continue;
			}
			break;
		}
		if ((fds[0].revents & POLLOUT) != 0 && !vp_flush(&outgoing, socket_fd)) {
			break;
		}
		if (!running) {
			if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
				break;
			}
			continue;
		}
		if ((fds[0].revents & ~POLLOUT) != 0) {
			struct vp_msg message;
			int got = -1, taken[vp_fds_max], fd_count;
			while (running && (got = vp_recv(socket_fd, &message, taken, &fd_count)) == 1) {
				embedded_message(&message, taken, fd_count);
			}
			if (got == 0) {
				break; /* the file manager is gone */
			}
		}
		uint64_t fired;
		if ((fds[1].revents & POLLIN) != 0 && read(timer_fd, &fired, sizeof(fired)) == sizeof(fired)) {
			core_timer_fired();
		}
		watch_ready_all(WATCHES(watched), fds + 2, &running);
	}
	if (timer_fd >= 0) {
		close(timer_fd);
	}
	buffers_free();
}

/* --- What the core asks of either ------------------------------------------------------------------------ */

void core_redraw(void) {
	if (embedded) {
		dirty = true;
	} else {
		win_redraw();
	}
}

void core_title(const char *title) {
	if (embedded) {
		struct vp_msg message = vp_make(VP_TITLE, 0, 0, 0, 0, 0);
		vp_text(&message, title);
		vp_submit(&outgoing, socket_fd, message, NULL, 0);
	} else {
		win_title(title);
	}
}

void core_cursor(enum seat_cursor shape) {
	if (embedded) {
		send_value(VP_CURSOR, (int)shape);
	} else {
		win_cursor(shape);
	}
}

void core_timer(int ms) {
	if (embedded) {
		timer_after(timer_fd, ms);
	} else {
		win_timer(ms);
	}
}

void core_watch(int fd, void (*ready)(void)) {
	if (!embedded) {
		win_watch(fd, ready);
		return;
	}
	watch_set(WATCHES(watched), fd, ready);
}

void core_inhibit(bool on) {
	if (embedded) {
		send_value(VP_INHIBIT, on ? 1 : 0);
	} else {
		win_video(on);
	}
}

void core_fullscreen_toggle(void) {
	if (!embedded) {
		win_fullscreen(!win_is_fullscreen());
	}
}

void core_quit(void) {
	if (embedded) {
		send_value(VP_QUIT, 0);
		running = false;
	} else {
		win_quit();
	}
}

/* --- The clipboard and the file not being saved ----------------------------------------------------------- */

void core_clipboard_set(const char *text, size_t length) {
	if (!embedded) {
		win_text_set(text);
		return;
	}
	vp_send_clip(&outgoing, socket_fd, VP_CLIP_SET, text, length);
}

void core_clipboard_get(void (*done)(const char *text, size_t length)) {
	if (!embedded) {
		size_t length = 0;
		char *text = win_text_get(&length);
		done(text, text != NULL ? length : 0);
		free(text);
		return;
	}
	clipboard_done = done;
	send_value(VP_CLIP_GET, 0);
}

void core_unsaved(bool on) {
	if (embedded) {
		send_value(VP_MODIFIED, on ? 1 : 0);
	}
}

void core_selected(size_t index) {
	if (embedded) {
		send_value(VP_SELECT, (int)index);
	}
}

/* --- Told to end --------------------------------------------------------------------------------------------- */

/* TERM, HUP and INT (the machine powers off, the terminal is closed) end the viewer the way closing it
 * does, so that what was typed and not saved is kept (textedit.c). The handler writes to a pipe that
 * the loop watches; a second signal of the same kind kills a viewer that is stuck. */
static int signal_pipe[2];

static void signalled(int number) {
	(void)number;
	int saved = errno;
	if (write(signal_pipe[1], "", 1) != 1) {
		/* full of the same news */
	}
	errno = saved;
}

/* Only the loop is left: core_quit() would have the file manager close Quick Look. */
static void signal_arrived(void) {
	if (embedded) {
		running = false;
	} else {
		win_quit();
	}
}

static void signals_watch(void) {
	if (pipe2(signal_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
		return;
	}
	const struct sigaction action = {.sa_handler = signalled, .sa_flags = SA_RESTART | SA_RESETHAND};
	sigaction(SIGTERM, &action, NULL);
	sigaction(SIGHUP, &action, NULL);
	sigaction(SIGINT, &action, NULL);
	core_watch(signal_pipe[0], signal_arrived);
}

/* --- Starting ------------------------------------------------------------------------------------------------ */

/* `--thumbnail -s SIZE file out.png`, as a .thumbnailer runs it. */
static int thumbnail_main(int argc, char **argv) {
	int size = 256;
	const char *paths[2] = {NULL, NULL};
	int given = 0;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--thumbnail") == 0) {
			continue;
		}
		if (strcmp(argv[i], "-s") == 0 && i + 1 < argc) {
			size = atoi(argv[++i]);
		} else if (given < 2) {
			paths[given++] = argv[i];
		}
	}
	if (given != 2) {
		fprintf(stderr, "usage: tw-view --thumbnail -s SIZE file out.png\n");
		return 2;
	}
	return thumbnail_make(paths[0], size, paths[1]) ? 0 : 1;
}

int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--thumbnail") == 0) {
			return thumbnail_main(argc, argv);
		}
	}
	char **paths = NULL;
	size_t count = 0;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-d") == 0) {
			verbose = true;
		} else if (strncmp(argv[i], VP_EMBED, sizeof(VP_EMBED) - 1) == 0) {
			embedded = true;
			socket_fd = atoi(argv[i] + sizeof(VP_EMBED) - 1);
		} else if (argv[i][0] == '-' && argv[i][1] != '\0') {
			fprintf(stderr, "usage: tw-view [-d] file...\n");
			return 2;
		} else {
			if (!paths) {
				paths = reallocarray(NULL, (size_t)argc - 1, sizeof(*paths));
				if (!paths) {
					return 1;
				}
			}
			char *real = realpath(argv[i], NULL);
			paths[count++] = real != NULL ? real : strdup(argv[i]);
		}
	}
	if (!embedded && count == 0) {
		fprintf(stderr, "usage: tw-view [-d] file...\n");
		return 2;
	}
	signal(SIGPIPE, SIG_IGN);
	core_init(embedded);
	signals_watch();
	font_open(font);
	if (embedded) {
		embedded_run();
	} else {
		size_t index = 0;
		if (count == 1) {
			char *only = paths[0];
			size_t other_count;
			char **others = siblings(only, &other_count, &index);
			if (other_count > 0 && index != (size_t)-1) {
				for (size_t i = 0; i < count; i++) {
					free(paths[i]);
				}
				free(paths);
				paths = others;
				count = other_count;
			} else {
				for (size_t i = 0; i < other_count; i++) {
					free(others[i]);
				}
				free(others);
				index = 0;
			}
		}
		if (!win_connect(&window_app)) {
			return 1;
		}
		win_open(); /* before the file is opened, which titles the window */
		core_files(paths, count, index);
		win_run();
		core_exit(); /* the renderer may still have something of the window's to let go of */
		win_disconnect();
		return 0;
	}
	core_exit();
	vp_clear(&outgoing);
	return 0;
}

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/ui.h"
#include "../common/win.h"
#include "../view/proto.h"
#include "files.h"
#include "quick.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

static pid_t child;
static int socket_fd = -1;
static struct {
	uint32_t *pixels;
	size_t size;
} buffers[2];
static int buffer_width, buffer_height;
enum {
	quick_pixels_max = 16384, /* of a picture the viewer draws: a side */
	quick_clip_max = 1 << 30, /* of the text the viewer copies */
};
static int shown = -1;                 /* the buffer on show, which the viewer may not draw on */
static int sent_width, sent_height, sent_scale;
/* The files in the list the viewer was given, by their ids: it says which it
 * shows by its place there, and the folder may be read again meanwhile. */
static uint32_t *listed;
static size_t listed_count;
static enum seat_cursor viewer_cursor;   /* what the viewer asked the pointer to look like over it */
static bool modified;                  /* the viewer is editing and has changes not saved */
static unsigned held;                  /* buttons down that were pressed over the viewer, from BTN_LEFT up */

bool quick_is_open(void) {
	return child != 0;
}

bool quick_modified(void) {
	return child != 0 && modified;
}

void quick_ask_close(void) {
	if (child != 0 && socket_fd >= 0) {
		struct vp_msg message = vp_make(VP_ASK_CLOSE, 0, 0, 0, 0, 0);
		vp_send(socket_fd, &message, NULL, 0);
	}
}

/* The viewer draws into a picture of this window's: only it knows it is not
 * seen from here. (A viewer is opened with a key, so one is never born unseen.) */
void quick_suspended(bool on) {
	if (child != 0 && socket_fd >= 0) {
		struct vp_msg message = vp_make(VP_SUSPENDED, on, 0, 0, 0, 0);
		vp_send(socket_fd, &message, NULL, 0);
	}
}

static void buffers_drop(void) {
	for (size_t i = 0; i < LENGTH(buffers); i++) {
		if (buffers[i].pixels != NULL) {
			munmap(buffers[i].pixels, buffers[i].size);
		}
		buffers[i].pixels = NULL;
	}
	shown = -1;
}

static void list_drop(void) {
	free(listed);
	listed = NULL;
	listed_count = 0;
}

void quick_close(void) {
	if (child == 0) {
		return;
	}
	if (socket_fd >= 0) {
		struct vp_msg message = vp_make(VP_CLOSE, 0, 0, 0, 0, 0);
		vp_send(socket_fd, &message, NULL, 0);
		win_watch(socket_fd, NULL);
		close(socket_fd);
	}
	socket_fd = -1;
	/* It ends by itself, having seen the end of the line; not for long. */
	for (int tries = 0; tries < 50; tries++) {
		if (waitpid(child, NULL, WNOHANG) != 0) {
			child = 0;
			break;
		}
		usleep(4000);
	}
	if (child != 0) {
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
		child = 0;
	}
	buffers_drop();
	list_drop();
	sent_width = sent_height = 0;
	modified = false;
	held = 0;
	viewer_cursor = SEAT_CURSOR_DEFAULT;
	title_restore();
	win_inhibit(false);
	win_content_video(false);
	win_cursor(SEAT_CURSOR_DEFAULT);
	say("quick closed");
	win_redraw();
}

static void select_entry(int index) {
	if (index < 0 || (size_t)index >= listed_count) {
		return;
	}
	long entry = folder_find_id(&view->folder, listed[index]);
	if (entry < 0) {
		return; /* it is not there any more */
	}
	say("quick select %s", view->folder.entries[entry].name);
	view_select_only(view, entry);
	relayout();
	view_reveal(view, entry);
}

/* Whether what the viewer handed over holds `size` bytes and will go on
 * doing so: a viewer that cut its picture short would be a SIGBUS here. A
 * memfd that does not allow sealing is not taken. */
static bool handed_over(int fd, size_t size) {
	struct stat info;
	return fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW) == 0 && fstat(fd, &info) == 0 &&
		S_ISREG(info.st_mode) && (unsigned long long)info.st_size >= size;
}

static void ready(void) {
	struct vp_msg message;
	int fds[vp_fds_max], fd_count, got;
	while ((got = vp_recv(socket_fd, &message, fds, &fd_count)) == 1) {
		switch ((enum vp_type)message.type) {
		case VP_BUFFERS:
			buffers_drop();
			/* Both ways at most as big as a screen can be, so that the size is no overflow. */
			buffer_width = message.a > 0 && message.a <= quick_pixels_max ? message.a : 0;
			buffer_height = message.b > 0 && message.b <= quick_pixels_max ? message.b : 0;
			for (int i = 0; i < fd_count && i < 2 && buffer_width > 0 && buffer_height > 0; i++) {
				size_t size = (size_t)buffer_width * (size_t)buffer_height * 4;
				void *pixels = handed_over(fds[i], size) ? mmap(NULL, size, PROT_READ, MAP_SHARED, fds[i], 0) : MAP_FAILED;
				if (pixels != MAP_FAILED) {
					buffers[i].pixels = pixels;
					buffers[i].size = size;
				}
			}
			break;
		case VP_FRAME:
			if (message.a >= 0 && message.a < 2 && buffers[message.a].pixels != NULL) {
				/* The one on show before is the viewer's again. */
				if (shown >= 0 && shown != message.a) {
					struct vp_msg release = vp_make(VP_RELEASE, shown, 0, 0, 0, 0);
					vp_send(socket_fd, &release, NULL, 0);
				}
				if (shown < 0) {
					say("quick frame");
				}
				shown = message.a;
				win_redraw();
			}
			break;
		case VP_TITLE:
			win_title(message.text);
			break;
		case VP_CURSOR:
			/* The viewer has read a file from anywhere: a number out of
			 * range is not looked up. */
			if (message.a >= 0 && message.a <= SEAT_CURSOR_RESIZE_COLUMN) {
				viewer_cursor = (enum seat_cursor)message.a;
				win_cursor(viewer_cursor);
			}
			break;
		case VP_INHIBIT:
			/* A video is playing: the screen stays on, and tw does not slow the window. */
			win_inhibit(message.a != 0);
			win_content_video(message.a != 0);
			break;
		case VP_MODIFIED:
			modified = message.a != 0;
			break;
		case VP_CLIP_SET:
			if (fd_count == 1 && message.a > 0 && message.a <= quick_clip_max && handed_over(fds[0], (size_t)message.a)) {
				char *text = malloc((size_t)message.a + 1);
				if (text != NULL && pread(fds[0], text, (size_t)message.a, 0) == (ssize_t)message.a) {
					text[message.a] = '\0';
					const struct win_mime types[] = {{"text/plain;charset=utf-8", text}, {"text/plain", text}};
					win_clipboard_set(types, 2);
				}
				free(text);
			}
			break;
		case VP_CLIP_GET: {
			size_t length = 0;
			char *text = win_clipboard_get("text/plain;charset=utf-8", &length);
			if (text == NULL) {
				text = win_clipboard_get("text/plain", &length);
			}
			int fd = -1;
			if (text != NULL && length > 0 && length < (size_t)1 << 30) {
				fd = memfd_create("tw-files-clip", MFD_CLOEXEC);
				if (fd >= 0 && (ftruncate(fd, (off_t)length) != 0 || write(fd, text, length) != (ssize_t)length)) {
					close(fd);
					fd = -1;
				}
			}
			struct vp_msg answer = vp_make(VP_CLIP_DATA, fd >= 0 ? (int)length : 0, 0, 0, 0, 0);
			vp_send(socket_fd, &answer, fd >= 0 ? &fd : NULL, fd >= 0 ? 1 : 0);
			if (fd >= 0) {
				close(fd);
			}
			free(text);
			break;
		}
		case VP_SELECT:
			select_entry(message.a);
			win_redraw();
			break;
		case VP_QUIT:
			for (int i = 0; i < fd_count; i++) {
				close(fds[i]);
			}
			quick_close();
			return;
		default:
			break;
		}
		for (int i = 0; i < fd_count; i++) {
			close(fds[i]);
		}
	}
	if (got == 0) {
		/* The viewer went without saying: it is not installed, or it crashed. */
		message_set("Quick Look could not start tw-view");
		quick_close();
	}
}

/* The files to flip through: those of the folder shown that are not folders, in
 * the order shown. Returns the paths in a memfd, NUL-ended, and the index of
 * `entry` among them; -1 if it is not one. */
static int list_make(long entry, int *fd, int *count) {
	size_t room = 0, used = 0;
	char *text = NULL;
	list_drop();
	listed = calloc(view->folder.count + 1, sizeof(*listed));
	int index = -1;
	for (size_t i = 0; listed != NULL && i < view->folder.count; i++) {
		struct entry *item = &view->folder.entries[i];
		if (entry_is_dir(item)) {
			continue;
		}
		char *path = entry_path(&view->folder, item);
		if (path == NULL) {
			continue;
		}
		size_t length = strlen(path) + 1;
		if (used + length > room) {
			room = (used + length) * 2;
			char *grown = realloc(text, room);
			if (grown == NULL) {
				free(path);
				break;
			}
			text = grown;
		}
		memcpy(text + used, path, length);
		used += length;
		free(path);
		if ((long)i == entry) {
			index = (int)listed_count;
		}
		listed[listed_count++] = item->id;
	}
	*fd = -1;
	*count = (int)listed_count;
	if (text != NULL && index >= 0) {
		*fd = memfd_create("tw-files-list", MFD_CLOEXEC);
		if (*fd >= 0 && (ftruncate(*fd, (off_t)used) != 0 || write(*fd, text, used) != (ssize_t)used)) {
			close(*fd);
			*fd = -1;
		}
	}
	free(text);
	return *fd >= 0 ? index : -1;
}

bool quick_open(void) {
	if (child != 0) {
		return true;
	}
	if (view->folder.trash || view->folder.path == NULL) {
		return false;
	}
	long entry = view_selected_count(view) >= 1 ? view_selected_first(view) : -1;
	if (entry < 0 || entry_is_dir(&view->folder.entries[entry])) {
		return false;
	}
	int list_fd, count;
	int index = list_make(entry, &list_fd, &count);
	if (index < 0) {
		return false;
	}
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) {
		close(list_fd);
		return false;
	}
	child = fork();
	if (child < 0) {
		child = 0;
		close(pair[0]);
		close(pair[1]);
		close(list_fd);
		return false;
	}
	if (child == 0) {
		close(pair[0]);
		fcntl(pair[1], F_SETFD, 0);
		char embed[32];
		snprintf(embed, sizeof(embed), "--embed=%d", pair[1]);
		if (verbose) {
			execlp("tw-view", "tw-view", "-d", embed, (char *)NULL);
		} else {
			execlp("tw-view", "tw-view", embed, (char *)NULL);
		}
		_exit(127);
	}
	close(pair[1]);
	socket_fd = pair[0];
	win_watch(socket_fd, ready);
	struct vp_msg files = vp_make(VP_FILES, count, index, 0, 0, 0);
	vp_send(socket_fd, &files, &list_fd, 1);
	close(list_fd);
	sent_width = sent_height = 0;
	quick_layout();
	say("quick open %d of %d", index + 1, count);
	return true;
}

void quick_layout(void) {
	if (child == 0 || socket_fd < 0) {
		return;
	}
	int scale = win_scale();
	if (view_area.width == sent_width && view_area.height == sent_height && scale == sent_scale) {
		return;
	}
	sent_width = view_area.width;
	sent_height = view_area.height;
	sent_scale = scale;
	struct vp_msg message = vp_make(VP_SIZE, sent_width, sent_height, scale, 0, 0);
	vp_send(socket_fd, &message, NULL, 0);
}

bool quick_covers(void) {
	return child != 0 && shown >= 0 && buffers[shown].pixels != NULL &&
		buffer_width >= ui_px(view_area.width) && buffer_height >= ui_px(view_area.height);
}

void quick_draw(struct picture *picture) {
	if (child == 0 || shown < 0 || buffers[shown].pixels == NULL) {
		return;
	}
	int x0 = ui_px(view_area.x), y0 = ui_px(view_area.y);
	for (int row = 0; row < buffer_height && y0 + row < picture->height; row++) {
		int across = buffer_width;
		if (x0 + across > picture->width) {
			across = picture->width - x0;
		}
		if (across > 0) {
			memcpy(&picture->pixels[(size_t)(y0 + row) * (size_t)picture->width + (size_t)x0],
				&buffers[shown].pixels[(size_t)row * (size_t)buffer_width], (size_t)across * 4);
		}
	}
}

static bool inside(int x, int y) {
	return x >= view_area.x && y >= view_area.y && x < view_area.x + view_area.width &&
		y < view_area.y + view_area.height;
}

void quick_key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (socket_fd < 0) {
		return;
	}
	struct vp_msg message = vp_make(VP_KEY, (int)sym, (int)mods, 0, 0, 0);
	vp_text(&message, text);
	vp_send(socket_fd, &message, NULL, 0);
}

static void button_send(int x, int y, unsigned button, bool pressed, unsigned mods) {
	struct vp_msg message = vp_make(VP_BUTTON, x, y, (int)button, pressed, (int)mods);
	vp_send(socket_fd, &message, NULL, 0);
}

void quick_button(int x, int y, unsigned button, bool pressed, unsigned mods) {
	/* A button pressed over the viewer is its own until it is let go,
	 * wherever that is; no other release is. */
	unsigned bit = button - BTN_LEFT < 32 ? 1u << (button - BTN_LEFT) : 0;
	if (socket_fd >= 0 && (pressed ? inside(x, y) : (held & bit) != 0)) {
		held = pressed ? held | bit : held & ~bit;
		button_send(x - view_area.x, y - view_area.y, button, pressed, mods);
	}
}

bool quick_held(void) {
	return held != 0;
}

void quick_let_go(void) {
	for (unsigned i = 0; i < 32; i++) {
		if ((held & 1u << i) != 0 && socket_fd >= 0) {
			button_send(-1, -1, BTN_LEFT + i, false, 0);
		}
	}
	held = 0;
}

void quick_motion(int x, int y, unsigned mods) {
	if (socket_fd >= 0 && (held != 0 || inside(x, y))) {
		win_cursor(viewer_cursor); /* over the viewer again: its pointer, not the one the pane had */
		struct vp_msg message = vp_make(VP_MOTION, x - view_area.x, y - view_area.y, 0, 0, (int)mods);
		vp_send(socket_fd, &message, NULL, 0);
	}
}

void quick_scroll(int x, int y, int delta, bool wheel, unsigned mods) {
	if (socket_fd >= 0 && inside(x, y)) {
		struct vp_msg message = vp_make(VP_SCROLL, x - view_area.x, y - view_area.y, delta, wheel, (int)mods);
		vp_send(socket_fd, &message, NULL, 0);
	}
}

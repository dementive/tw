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

#include "length.h"
#include "../common/memory.h"
#include "../common/ui.h"
#include "../common/win.h"
#include "../view/proto.h"
#include "files.h"
#include "quick.h"

static pid_t child;
static int socket_fd = -1;
static struct {
	uint32_t *pixels;
	size_t size;
} buffers[vp_buffers];
static int buffer_width, buffer_height, generation;
static struct vp_out outgoing;
static int shown = -1;                 /* the buffer on show, which the viewer may not draw on */
static int sent_width, sent_height, sent_scale;
/* The files in the list the viewer was given, by their ids: it says which it
 * shows by its place there, and the folder may be read again meanwhile. */
static uint32_t *listed;
static size_t listed_count;
static enum seat_cursor viewer_cursor;   /* what the viewer asked the pointer to look like over it */
static bool modified;                  /* the viewer is editing and has changes not saved */
static unsigned held;                  /* buttons down that were pressed over the viewer, from BTN_LEFT up */

static bool submit(struct vp_msg message, const int *fds, int count) {
	bool waiting = outgoing.first != NULL;
	if (!vp_submit(&outgoing, socket_fd, message, fds, count)) {
		message_set("Quick Look is not responding");
		return false;
	}
	if (!waiting && outgoing.first != NULL) {
		win_writable(socket_fd, true);
	}
	return true;
}

static void send_value(enum vp_type type, int value) {
	submit(vp_make(type, value, type == VP_RELEASE ? generation : 0, 0, 0, 0), NULL, 0);
}

bool quick_is_open(void) {
	return child != 0;
}

bool quick_modified(void) {
	return child != 0 && modified;
}

void quick_ask_close(void) {
	if (child != 0 && socket_fd >= 0) {
		send_value(VP_ASK_CLOSE, 0);
	}
}

/* The viewer draws into a picture of this window's: only it knows it is not
 * seen from here. (A viewer is opened with a key, so one is never born unseen.) */
void quick_suspended(bool on) {
	if (child != 0 && socket_fd >= 0) {
		send_value(VP_SUSPENDED, on);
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
		vp_send_simple(socket_fd, VP_CLOSE, 0);
		win_watch(socket_fd, NULL);
		vp_clear(&outgoing);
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
	win_video(false);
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

static void ready(void) {
	if (outgoing.first != NULL) {
		if (!vp_flush(&outgoing, socket_fd)) {
			quick_close();
			return;
		}
		if (outgoing.first == NULL) {
			win_writable(socket_fd, false);
			quick_layout();
		}
	}
	struct vp_msg message;
	int fds[vp_fds_max], fd_count, got;
	while ((got = vp_recv(socket_fd, &message, fds, &fd_count)) == 1) {
		switch ((enum vp_type)message.type) {
		case VP_BUFFERS:
			buffers_drop();
			generation = message.buffers.generation;
			/* Both ways at most as big as a screen can be, so that the size is no overflow. */
			buffer_width = message.buffers.width > 0 && message.buffers.width <= vp_pixels_max ? message.buffers.width : 0;
			buffer_height = message.buffers.height > 0 && message.buffers.height <= vp_pixels_max ? message.buffers.height : 0;
			for (int i = 0; i < fd_count && i < vp_buffers && buffer_width > 0 && buffer_height > 0; i++) {
				size_t size = (size_t)buffer_width * (size_t)buffer_height * 4;
				void *pixels = memory_check(fds[i], size) ? mmap(NULL, size, PROT_READ, MAP_SHARED, fds[i], 0) : MAP_FAILED;
				if (pixels != MAP_FAILED) {
					buffers[i].pixels = pixels;
					buffers[i].size = size;
				}
			}
			break;
		case VP_FRAME:
			if (message.b == generation && message.a >= 0 && message.a < vp_buffers && buffers[message.a].pixels != NULL) {
				/* The one on show before is the viewer's again. */
				if (shown >= 0 && shown != message.a) {
					send_value(VP_RELEASE, shown);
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
			if (vp_cursor_valid(message.a)) {
				viewer_cursor = (enum seat_cursor)message.a;
				win_cursor(viewer_cursor);
			}
			break;
		case VP_INHIBIT:
			/* A video is playing: the screen stays on, and tw does not slow the window. */
			win_video(message.a != 0);
			break;
		case VP_MODIFIED:
			modified = message.a != 0;
			break;
		case VP_CLIP_SET: {
			char *text = fd_count == 1 ? vp_read_clip(fds[0], &message) : NULL;
			if (text != NULL) {
				win_text_set(text);
				free(text);
			}
			break;
		}
		case VP_CLIP_GET: {
			size_t length = 0;
			char *text = win_text_get(&length);
			if (vp_send_clip(&outgoing, socket_fd, VP_CLIP_DATA, text, length) && outgoing.first != NULL) {
				win_writable(socket_fd, true);
			}
			free(text);
			break;
		}
		case VP_SELECT:
			select_entry(message.a);
			win_redraw();
			break;
		case VP_QUIT:
			vp_close_fds(fds, fd_count);
			quick_close();
			return;
		default:
			break;
		}
		vp_close_fds(fds, fd_count);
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
	struct vp_list list = {0};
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
		bool added = vp_append(&list, path);
		free(path);
		if (!added) {
			free(list.paths);
			list_drop();
			return -1;
		}
		if ((long)i == entry) {
			index = (int)listed_count;
		}
		listed[listed_count++] = item->id;
	}
	if (index < 0) {
		free(list.paths);
		list_drop();
		return -1;
	}
	*count = (int)listed_count;
	*fd = vp_write_files(&list);
	return *fd >= 0 ? index : -1;
}

bool quick_open(void) {
	if (child != 0) {
		return true;
	}
	if (view->folder.trash || view->folder.path == NULL) {
		return false;
	}
	long entry = view_selected_first(view);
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
		snprintf(embed, sizeof(embed), VP_EMBED "%d", pair[1]);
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
	struct vp_msg files = {.type = VP_FILES, .files = {count, index}};
	bool started = submit(files, &list_fd, 1);
	close(list_fd);
	if (!started) {
		quick_close();
		return false;
	}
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
	struct vp_msg message = {.type = VP_SIZE, .size = {view_area.width, view_area.height, scale}};
	if (submit(message, NULL, 0)) {
		sent_width = view_area.width;
		sent_height = view_area.height;
		sent_scale = scale;
	}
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

bool quick_contains(int x, int y) {
	return x >= view_area.x && y >= view_area.y && x < view_area.x + view_area.width &&
		y < view_area.y + view_area.height;
}

void quick_key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (socket_fd < 0) {
		return;
	}
	struct vp_msg message = {.type = VP_KEY, .key = {(int)sym, (int)mods}};
	vp_text(&message, text);
	submit(message, NULL, 0);
}

static void pointer_send(enum vp_type type, int x, int y, int value, bool state, unsigned mods) {
	struct vp_msg message = {.type = type, .pointer = {x - view_area.x, y - view_area.y, value, state, (int)mods}};
	submit(message, NULL, 0);
}

void quick_button(int x, int y, unsigned button, bool pressed, unsigned mods) {
	/* A button pressed over the viewer is its own until it is let go,
	 * wherever that is; no other release is. */
	unsigned bit = button - BTN_LEFT < 32 ? 1u << (button - BTN_LEFT) : 0;
	if (socket_fd >= 0 && (pressed ? quick_contains(x, y) : (held & bit) != 0)) {
		held = pressed ? held | bit : held & ~bit;
		pointer_send(VP_BUTTON, x, y, (int)button, pressed, mods);
	}
}

bool quick_held(void) {
	return held != 0;
}

void quick_let_go(void) {
	for (unsigned i = 0; i < 32; i++) {
		if ((held & 1u << i) != 0 && socket_fd >= 0) {
			submit(vp_make(VP_BUTTON, -1, -1, BTN_LEFT + (int)i, 0, 0), NULL, 0);
		}
	}
	held = 0;
}

void quick_motion(int x, int y, unsigned mods) {
	if (socket_fd >= 0 && (held != 0 || quick_contains(x, y))) {
		win_cursor(viewer_cursor); /* over the viewer again: its pointer, not the one the pane had */
		pointer_send(VP_MOTION, x, y, 0, 0, mods);
	}
}

void quick_scroll(int x, int y, int delta, bool wheel, unsigned mods) {
	if (socket_fd >= 0 && quick_contains(x, y)) {
		pointer_send(VP_SCROLL, x, y, delta, wheel, mods);
	}
}

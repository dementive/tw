/*
 * What tw-files and an embedded tw-view say to each other over a
 * socketpair: one message to a datagram, so each arrives whole. The viewer
 * draws into two pictures in shared memory that it hands over once (with the
 * message, as file descriptors), says which is ready, and the file manager
 * copies it over the part of its window the viewer has and says when it is
 * done with it. Keys, the mouse and the size go the other way.
 */
#ifndef TW_VIEW_PROTO_H
#define TW_VIEW_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../common/input.h"

#define VP_EMBED "--embed="

enum vp_type {
	/* To the viewer. */
	VP_FILES = 1,   /* fd: a memfd of NUL-ended paths; a = how many, b = the one to show */
	VP_SIZE,        /* a, b = width and height in logical pixels, c = scale in 120ths */
	VP_KEY,         /* a = keysym, b = modifiers, text = what it types */
	VP_BUTTON,      /* a, b = x, y; c = button; d = pressed; e = modifiers */
	VP_MOTION,      /* a, b = x, y; e = modifiers */
	VP_SCROLL,      /* a, b = x, y; c = amount; d = wheel notches (else pixels); e = modifiers */
	VP_RELEASE,     /* a = the picture to reuse, b = its generation (0 for older peers) */
	VP_CLOSE,       /* end */
	VP_CLIP_DATA,   /* the clipboard asked for: fd: a memfd of its text, or none if it has none; a = its length */
	/* From the viewer. */
	VP_BUFFERS,     /* fds: the two pictures; a, b = width and height in pixels, c = generation */
	VP_FRAME,       /* a = the picture that is ready, b = generation */
	VP_TITLE,       /* text */
	VP_CURSOR,      /* a = a permitted seat_cursor */
	VP_INHIBIT,     /* a = 1 while the screen is to be kept on (a video plays), 0 after */
	VP_SELECT,      /* a = the file now shown, as an index into the list as it was sent */
	VP_QUIT,        /* the viewer is done: Escape, Space */
	VP_CLIP_SET,    /* fd: a memfd of text for the clipboard; a = its length */
	VP_CLIP_GET,    /* wants what the clipboard has: answered with VP_CLIP_DATA */
	VP_MODIFIED,    /* a = 1 while there are changes not saved, 0 after: the file manager keeps the viewer open */
	/* To the viewer. (Down here, so that the numbers above stay as they were.) */
	VP_ASK_CLOSE,   /* the window it is in is being closed: it asks what it must, and says VP_QUIT when it may go */
	VP_SUSPENDED,   /* a = 1 while nobody can see that window, 0 after */
};

enum {
	vp_text_max = 240,
	vp_buffers = 2,
	vp_pixels_max = 16384,
	vp_fds_max = vp_buffers,
	vp_clip_max = 1 << 30,
};

struct vp_msg {
	uint32_t type;
	union {
		struct { int32_t a, b, c, d, e; };
		struct { int32_t x, y, value, state, mods; } pointer;
		struct { int32_t width, height, scale; } size;
		struct { int32_t width, height, generation; } buffers;
		struct { int32_t sym, mods; } key;
		struct { int32_t count, index; } files;
	};
	uint32_t text_length;
	char text[vp_text_max];
};

/* An outbox exists only while the socket is full. Motion may be dropped.
 * Other messages and any descriptors stay in order until writable. */
struct vp_out {
	struct vp_pending *first, *last;
	unsigned count;
};

bool vp_submit(struct vp_out *out, int socket, struct vp_msg message, const int *fds, int count);
bool vp_flush(struct vp_out *out, int socket);
void vp_clear(struct vp_out *out);
void vp_close_fds(int *fds, int count);
bool vp_cursor_valid(int shape);

struct vp_list {
	char *paths;
	size_t used, room;
};
bool vp_append(struct vp_list *list, const char *path);
int vp_write_files(struct vp_list *list);

/* Sends a message, with up to vp_fds_max descriptors. False if the other end
 * is gone or its queue is full. */
bool vp_send(int socket, const struct vp_msg *message, const int *fds, int fd_count);
void vp_send_simple(int socket, enum vp_type type, int value);
/* Send a clipboard offer or reply. Receiving helpers borrow their descriptor. */
bool vp_send_clip(struct vp_out *out, int socket, enum vp_type type, const char *text, size_t length);
char *vp_read_clip(int fd, const struct vp_msg *message);
char **vp_read_files(int fd, int count);
/* Receives one: 1 for a message, 0 for the end of the conversation, -1 if
 * none is waiting. `fds` has room for vp_fds_max; `*fd_count` says how many
 * came. */
int vp_recv(int socket, struct vp_msg *message, int *fds, int *fd_count);
/* A message with no text. */
struct vp_msg vp_make(enum vp_type type, int a, int b, int c, int d, int e);
void vp_text(struct vp_msg *message, const char *text);

#endif

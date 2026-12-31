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

#define VP_EMBED "--embed="

enum vp_type {
	/* To the viewer. */
	VP_FILES = 1,   /* fd: a memfd of NUL-ended paths; a = how many, b = the one to show */
	VP_SIZE,        /* a, b = width and height in logical pixels, c = scale in 120ths */
	VP_KEY,         /* a = keysym, b = modifiers, text = what it types */
	VP_BUTTON,      /* a, b = x, y; c = button; d = pressed; e = modifiers */
	VP_MOTION,      /* a, b = x, y; e = modifiers */
	VP_SCROLL,      /* a, b = x, y; c = amount; d = wheel notches (else pixels); e = modifiers */
	VP_RELEASE,     /* a = the picture that has been copied and may be drawn on again */
	VP_CLOSE,       /* end */
	VP_CLIP_DATA,   /* the clipboard asked for: fd: a memfd of its text, or none if it has none; a = its length */
	/* From the viewer. */
	VP_BUFFERS,     /* fds: the two pictures; a, b = their width and height in pixels */
	VP_FRAME,       /* a = the picture that is ready */
	VP_TITLE,       /* text */
	VP_CURSOR,      /* a = a win_cursor */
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
	vp_fds_max = vp_buffers,
	vp_clip_max = 1 << 30,
};

struct vp_msg {
	uint32_t type;
	int32_t a, b, c, d, e;
	uint32_t text_length;
	char text[vp_text_max];
};

/* Sends a message, with up to vp_fds_max descriptors. False if the other end
 * is gone or its queue is full. */
bool vp_send(int socket, const struct vp_msg *message, const int *fds, int fd_count);
void vp_send_simple(int socket, enum vp_type type, int value);
/* Send a clipboard offer or reply. Receiving helpers borrow their descriptor. */
void vp_send_clip(int socket, enum vp_type type, const char *text, size_t length);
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

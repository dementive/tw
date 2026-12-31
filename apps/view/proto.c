#define _GNU_SOURCE
#include <errno.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "../common/memory.h"
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include "../common/utf8.h"
#include "proto.h"
#include "rights.h"

struct vp_msg vp_make(enum vp_type type, int a, int b, int c, int d, int e) {
	return (struct vp_msg){.type = type, .a = a, .b = b, .c = c, .d = d, .e = e};
}

void vp_text(struct vp_msg *message, const char *text) {
	message->text_length = (uint32_t)utf8_copy(message->text, vp_text_max, text);
}

bool vp_send(int socket, const struct vp_msg *message, const int *fds, int fd_count) {
	size_t size = offsetof(struct vp_msg, text) + message->text_length;
	struct iovec iov = {(void *)message, size};
	char control[CMSG_SPACE(sizeof(int) * vp_fds_max)] = {0};
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1};
	if (fd_count < 0 || fd_count > vp_fds_max || message->text_length >= vp_text_max) {
		errno = EINVAL;
		return false;
	}
	rights_attach(&header, control, fds, fd_count);
	ssize_t sent;
	do {
		sent = sendmsg(socket, &header, MSG_NOSIGNAL | MSG_DONTWAIT);
	} while (sent < 0 && errno == EINTR);
	return sent == (ssize_t)size;
}

void vp_close_fds(int *fds, int count) {
	for (int i = 0; i < count; i++) {
		close(fds[i]);
	}
}

bool vp_cursor_valid(int shape) {
	return shape == SEAT_CURSOR_DEFAULT || shape == SEAT_CURSOR_POINTER ||
		shape == SEAT_CURSOR_TEXT || shape == SEAT_CURSOR_RESIZE_COLUMN;
}

struct vp_pending {
	struct vp_pending *next;
	struct vp_msg message;
	int fds[vp_fds_max], count;
};

static void pop(struct vp_out *out) {
	struct vp_pending *first = out->first;
	out->first = first->next;
	if (out->first == NULL) {
		out->last = NULL;
	}
	out->count--;
	vp_close_fds(first->fds, first->count);
	free(first);
}

void vp_clear(struct vp_out *out) {
	while (out->first != NULL) {
		pop(out);
	}
}

bool vp_flush(struct vp_out *out, int socket) {
	while (out->first != NULL) {
		struct vp_pending *p = out->first;
		if (!vp_send(socket, &p->message, p->fds, p->count)) {
			return errno == EAGAIN || errno == EWOULDBLOCK;
		}
		pop(out);
	}
	return true;
}

bool vp_submit(struct vp_out *out, int socket, struct vp_msg message, const int *fds, int count) {
	if (out->first == NULL) {
		if (vp_send(socket, &message, fds, count)) {
			return true;
		}
		if (errno != EAGAIN && errno != EWOULDBLOCK) {
			return false;
		}
	}
	if (message.type == VP_MOTION) {
		return true;
	}
	/* Consecutive sizes and cursor changes replace one another. Reserve
	 * space for releases and closing even during a flood of input. */
	if (out->last != NULL && out->last->message.type == message.type &&
			(message.type == VP_SIZE || message.type == VP_CURSOR || message.type == VP_SUSPENDED)) {
		out->last->message = message;
		return true;
	}
	unsigned limit = message.type == VP_KEY || message.type == VP_SCROLL ? 48 : 64;
	if (out->count >= limit || count < 0 || count > vp_fds_max) {
		return false;
	}
	struct vp_pending *p = calloc(1, sizeof(*p));
	if (p == NULL) {
		return false;
	}
	p->message = message;
	for (; p->count < count; p->count++) {
		p->fds[p->count] = fcntl(fds[p->count], F_DUPFD_CLOEXEC, 0);
		if (p->fds[p->count] < 0) {
			vp_close_fds(p->fds, p->count);
			free(p);
			return false;
		}
	}
	if (out->last == NULL) {
		out->first = p;
	} else {
		out->last->next = p;
	}
	out->last = p;
	out->count++;
	return true;
}

int vp_recv(int socket, struct vp_msg *message, int *fds, int *fd_count) {
	*fd_count = 0;
	memset(message, 0, sizeof(*message));
	struct iovec iov = {message, sizeof(*message)};
	char control[CMSG_SPACE(sizeof(int) * vp_fds_max)];
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control,
		.msg_controllen = sizeof(control)};
	ssize_t got;
	do {
		got = recvmsg(socket, &header, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
	} while (got < 0 && errno == EINTR);
	if (got < 0) {
		return errno == EAGAIN || errno == EWOULDBLOCK ? -1 : 0;
	}
	*fd_count = rights_take(&header, fds, vp_fds_max);
	/* A datagram cut short, or longer than we know of, is the end of the line. */
	if (got == 0 || (size_t)got < offsetof(struct vp_msg, text) || (header.msg_flags & MSG_TRUNC) != 0) {
		vp_close_fds(fds, *fd_count);
		*fd_count = 0;
		return got == 0 ? 0 : -1;
	}
	if (message->text_length >= vp_text_max ||
			(size_t)got != offsetof(struct vp_msg, text) + message->text_length) {
		message->text_length = 0;
		message->text[0] = '\0';
	}
	message->text[message->text_length] = '\0';
	return 1;
}

void vp_send_simple(int socket, enum vp_type type, int value) {
	struct vp_msg message = vp_make(type, value, 0, 0, 0, 0);
	vp_send(socket, &message, NULL, 0);
}

bool vp_send_clip(struct vp_out *out, int socket, enum vp_type type, const char *text, size_t length) {
	int fd = text != NULL && length > 0 && length <= vp_clip_max ?
		memory_copy("tw-clip-text", text, length, type == VP_CLIP_SET ? MFD_ALLOW_SEALING : 0) : -1;
	if (fd >= 0) {
		struct vp_msg message = vp_make(type, (int)length, 0, 0, 0, 0);
		bool ok = vp_submit(out, socket, message, &fd, 1);
		close(fd);
		return ok;
	} else if (type == VP_CLIP_DATA) {
		return vp_submit(out, socket, vp_make(type, 0, 0, 0, 0, 0), NULL, 0);
	}
	return true;
}

char *vp_read_clip(int fd, const struct vp_msg *message) {
	int length = message->a;
	if (length <= 0 || length > vp_clip_max) {
		return NULL;
	}
	/* The file manager checks the viewer's offer. Its own reply may be unsealable. */
	struct stat info;
	if (message->type == VP_CLIP_SET ? !memory_check(fd, (size_t)length) :
			fstat(fd, &info) != 0 || info.st_size < length) {
		return NULL;
	}
	char *text = malloc((size_t)length + 1);
	if (text == NULL || pread(fd, text, (size_t)length, 0) != length) {
		free(text);
		return NULL;
	}
	text[length] = '\0';
	return text;
}

bool vp_append(struct vp_list *list, const char *path) {
	size_t length = strlen(path) + 1;
	if (length > SIZE_MAX / 2 - list->used) {
		return false;
	}
	if (list->used + length > list->room) {
		size_t room = (list->used + length) * 2;
		char *paths = realloc(list->paths, room);
		if (paths == NULL) {
			return false;
		}
		list->paths = paths;
		list->room = room;
	}
	memcpy(list->paths + list->used, path, length);
	list->used += length;
	return true;
}

int vp_write_files(struct vp_list *list) {
	int fd = list->used > 0 ? memory_copy("tw-files-list", list->paths, list->used, 0) : -1;
	free(list->paths);
	*list = (struct vp_list){0};
	return fd;
}

char **vp_read_files(int fd, int count) {
	struct stat info;
	if (count <= 0 || fstat(fd, &info) != 0 || info.st_size < count) {
		return NULL;
	}
	size_t size = (size_t)info.st_size;
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (map == MAP_FAILED) {
		return NULL;
	}
	char **list = calloc((size_t)count + 1, sizeof(*list));
	const char *at = map;
	for (int i = 0; list != NULL && i < count; i++) {
		const char *end = memchr(at, 0, (size_t)(map + size - at));
		size_t bytes = end == NULL ? 0 : (size_t)(end - at) + 1;
		if (bytes == 0 || (list[i] = malloc(bytes)) == NULL) {
			while (i > 0) {
				free(list[--i]);
			}
			free(list);
			list = NULL;
			break;
		}
		memcpy(list[i], at, bytes);
		at = end + 1;
	}
	munmap(map, size);
	return list;
}

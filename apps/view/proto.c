#define _GNU_SOURCE
#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include "proto.h"

struct vp_msg vp_make(enum vp_type type, int a, int b, int c, int d, int e) {
	return (struct vp_msg){.type = type, .a = a, .b = b, .c = c, .d = d, .e = e};
}

void vp_text(struct vp_msg *message, const char *text) {
	size_t length = strnlen(text, vp_text_max);
	if (length >= vp_text_max) {
		length = vp_text_max - 1;
		/* Not in the middle of a character. */
		while (length > 0 && ((unsigned char)text[length] & 0xc0) == 0x80) {
			length--;
		}
	}
	memcpy(message->text, text, length);
	message->text[length] = '\0';
	message->text_length = (uint32_t)length;
}

bool vp_send(int socket, const struct vp_msg *message, const int *fds, int fd_count) {
	size_t size = offsetof(struct vp_msg, text) + message->text_length;
	struct iovec iov = {(void *)message, size};
	char control[CMSG_SPACE(sizeof(int) * vp_fds_max)] = {0};
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1};
	if (fd_count > 0) {
		header.msg_control = control;
		header.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)fd_count);
		struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)fd_count);
		memcpy(CMSG_DATA(cmsg), fds, sizeof(int) * (size_t)fd_count);
	}
	ssize_t sent;
	do {
		sent = sendmsg(socket, &header, MSG_NOSIGNAL | MSG_DONTWAIT);
	} while (sent < 0 && errno == EINTR);
	return sent == (ssize_t)size;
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
	for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header); cmsg != NULL; cmsg = CMSG_NXTHDR(&header, cmsg)) {
		if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
			size_t count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
			int taken[vp_fds_max * 4];
			if (count > sizeof(taken) / sizeof(taken[0])) {
				count = sizeof(taken) / sizeof(taken[0]);
			}
			memcpy(taken, CMSG_DATA(cmsg), count * sizeof(int));
			for (size_t i = 0; i < count; i++) {
				if (*fd_count < vp_fds_max) {
					fds[(*fd_count)++] = taken[i];
				} else {
					close(taken[i]);
				}
			}
		}
	}
	/* A datagram cut short, or longer than we know of, is the end of the line. */
	if (got == 0 || (size_t)got < offsetof(struct vp_msg, text) || (header.msg_flags & MSG_TRUNC) != 0) {
		for (int i = 0; i < *fd_count; i++) {
			close(fds[i]);
		}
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

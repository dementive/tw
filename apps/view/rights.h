/* Descriptor passing for the viewer socket and the file readers. */
#ifndef TW_RIGHTS_H
#define TW_RIGHTS_H

#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static inline void rights_attach(struct msghdr *header, void *control, const int *fds, int count) {
	if (count == 0) {
		return;
	}
	size_t bytes = (size_t)count * sizeof(int);
	header->msg_control = control;
	header->msg_controllen = CMSG_SPACE(bytes);
	struct cmsghdr *cmsg = CMSG_FIRSTHDR(header);
	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type = SCM_RIGHTS;
	cmsg->cmsg_len = CMSG_LEN(bytes);
	memcpy(CMSG_DATA(cmsg), fds, bytes);
}

static inline int rights_take(struct msghdr *header, int *fds, int limit) {
	int count = 0;
	for (struct cmsghdr *c = CMSG_FIRSTHDR(header); c != NULL; c = CMSG_NXTHDR(header, c)) {
		if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) {
			continue;
		}
		size_t bytes = c->cmsg_len - CMSG_LEN(0);
		for (size_t i = 0; i + sizeof(int) <= bytes; i += sizeof(int)) {
			int fd;
			memcpy(&fd, CMSG_DATA(c) + i, sizeof(fd));
			if (count < limit) {
				fds[count++] = fd;
			} else {
				close(fd);
			}
		}
	}
	return count;
}

#endif

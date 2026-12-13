#define _GNU_SOURCE
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include "fuzz.h"
#include "proto.h"

/* What the other end of the socketpair between tw-files and tw-view may send:
 * any datagram, with any number of descriptors (the first byte says how
 * many). Whatever comes in, the message is whole or refused, its text ends
 * and is short, and no descriptor is left open. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	if (size == 0 || size > sizeof(struct vp_msg) + 16) {
		return 0;
	}
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) {
		abort();
	}
	int count = data[0] % 5, sent[4];
	for (int i = 0; i < count; i++) {
		sent[i] = memfd_create("fuzz", MFD_CLOEXEC);
	}
	struct iovec iov = {(void *)(data + 1), size - 1};
	char control[CMSG_SPACE(sizeof(int) * 4)] = {0};
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1};
	if (count > 0) {
		header.msg_control = control;
		header.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)count);
		struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)count);
		memcpy(CMSG_DATA(cmsg), sent, sizeof(int) * (size_t)count);
	}
	sendmsg(pair[0], &header, MSG_NOSIGNAL);
	struct vp_msg message;
	int fds[vp_fds_max], taken;
	int got = vp_recv(pair[1], &message, fds, &taken);
	if (got == 1) {
		if (message.text_length >= vp_text_max || message.text[message.text_length] != '\0' ||
				strlen(message.text) > message.text_length || taken < 0 || taken > vp_fds_max) {
			abort();
		}
	} else if (taken != 0) {
		abort(); /* descriptors with nothing to say are closed, not handed on */
	}
	for (int i = 0; i < taken; i++) {
		close(fds[i]);
	}
	for (int i = 0; i < count; i++) {
		close(sent[i]);
	}
	close(pair[0]);
	close(pair[1]);
	return 0;
}

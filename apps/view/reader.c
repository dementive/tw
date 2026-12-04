#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/close_range.h>
#include <signal.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "reader.h"

bool reader_start(const char *path, void (*work)(const char *path, int socket), pid_t *pid, int *socket) {
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) {
		return false;
	}
	pid_t child = fork();
	if (child < 0) {
		close(pair[0]);
		close(pair[1]);
		return false;
	}
	if (child == 0) {
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		/* Nothing of the viewer's is the child's but its end of the pair. */
		dup2(pair[1], 3);
		syscall(SYS_close_range, 4, ~0u, 0);
		work(path, 3);
		_exit(1);
	}
	close(pair[1]);
	*pid = child;
	*socket = pair[0];
	return true;
}

void reader_reply(int socket, const void *data, size_t size, int fd) {
	struct iovec iov = {(void *)data, size};
	char control[CMSG_SPACE(sizeof(int))] = {0};
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1};
	if (fd >= 0) {
		header.msg_control = control;
		header.msg_controllen = sizeof(control);
		struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
	}
	_exit(sendmsg(socket, &header, MSG_NOSIGNAL) < 0 ? 1 : 0);
}

int reader_receive(int socket, pid_t pid, void *data, size_t size, int *fd) {
	char control[CMSG_SPACE(sizeof(int))];
	struct iovec iov = {data, size};
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof(control)};
	ssize_t got = recvmsg(socket, &header, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
		return 0;
	}
	*fd = -1;
	for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header); cmsg != NULL; cmsg = CMSG_NXTHDR(&header, cmsg)) {
		if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
			memcpy(fd, CMSG_DATA(cmsg), sizeof(int));
		}
	}
	close(socket);
	waitpid(pid, NULL, 0);
	if (got != (ssize_t)size) {
		if (*fd >= 0) {
			close(*fd);
			*fd = -1;
		}
		return -1;
	}
	return 1;
}

void reader_cancel(int socket, pid_t pid) {
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
	close(socket);
}

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/close_range.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "core.h"
#include "reader.h"

bool reader_start(struct reader *reader, const char *path, void (*work)(const char *, int),
		void (*ready)(void)) {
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
		/* Not the viewer's handlers, which write to a pipe of the viewer's. */
		signal(SIGTERM, SIG_DFL);
		signal(SIGHUP, SIG_DFL);
		signal(SIGINT, SIG_DFL);
		/* It reads what anyone sends the viewer: no core file of it, and
		 * nothing it starts (ffmpeg) gains privileges. */
		prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
		setrlimit(RLIMIT_CORE, &(const struct rlimit){0, 0});
		/* Nothing of the viewer's is the child's but its end of the pair. */
		dup2(pair[1], 3);
		syscall(SYS_close_range, 4, ~0u, 0);
		work(path, 3);
		_exit(1);
	}
	close(pair[1]);
	*reader = (struct reader){.pid = child, .socket = pair[0]};
	core_watch(reader->socket, ready);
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

int reader_receive(struct reader *reader, void *data, size_t size, int *fd) {
	char control[CMSG_SPACE(sizeof(int))] = {0};
	struct iovec iov = {data, size};
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof(control)};
	ssize_t got = recvmsg(reader->socket, &header, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
		return 0;
	}
	*fd = -1;
	for (struct cmsghdr *cmsg = got >= 0 ? CMSG_FIRSTHDR(&header) : NULL; cmsg != NULL; cmsg = CMSG_NXTHDR(&header, cmsg)) {
		if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
			memcpy(fd, CMSG_DATA(cmsg), sizeof(int));
		}
	}
	reader_cancel(reader);
	if (got != (ssize_t)size) {
		if (*fd >= 0) {
			close(*fd);
			*fd = -1;
		}
		return -1;
	}
	return 1;
}

int reader_geometry(struct reader *reader, void *reply, size_t size, int *fd,
		const char *kind, char *error, size_t length) {
	int got = reader_receive(reader, reply, size, fd);
	const struct reader_status *status = reply;
	if (got == 0 || (got > 0 && status->ok && *fd >= 0)) {
		return got;
	}
	if (got < 0 || status->ok) {
		snprintf(error, length, "The reader ended without a %s (it may have crashed on this file)", kind);
	} else {
		snprintf(error, length, "%.*s", (int)sizeof(status->error) - 1, status->error);
	}
	if (*fd >= 0) {
		close(*fd);
		*fd = -1;
	}
	return -1;
}

void *reader_map(int fd, size_t *bytes, size_t limit, size_t a, size_t b, size_t c) {
	size_t size;
	/* Sealed first, measured after: the size cannot change in between. */
	if (__builtin_mul_overflow(a, b, &size) || __builtin_mul_overflow(size, c, &size) || size == 0 ||
			size > limit || !memory_check(fd, size)) {
		return MAP_FAILED;
	}
	void *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (map != MAP_FAILED) {
		*bytes = size;
	}
	return map;
}

void reader_cancel(struct reader *reader) {
	if (reader->pid == 0) {
		return;
	}
	core_watch(reader->socket, NULL);
	close(reader->socket);
	/* Even after a reply the child may not mean to end. */
	kill(reader->pid, SIGKILL);
	while (waitpid(reader->pid, NULL, 0) < 0 && errno == EINTR) {
	}
	*reader = (struct reader){0};
}

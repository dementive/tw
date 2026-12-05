#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/win.h"
#include "probe.h"

void probe_forget(struct probe *probe) {
	if (probe->fd >= 0) {
		win_watch(probe->fd, NULL);
		close(probe->fd);
		probe->fd = -1;
	}
}

bool probe_ask(struct probe *probe, void (*work)(int answer), void (*ready)(void)) {
	probe_forget(probe);
	probe->used = 0;
	int pipes[2];
	if (pipe2(pipes, O_CLOEXEC) != 0) {
		return false;
	}
	pid_t between = fork();
	if (between == 0) {
		/* The one that works is left to init at once: nothing here ever has
		 * to wait for a process that cannot end. */
		if (fork() != 0) {
			_exit(0);
		}
		/* Not the connection to the compositor, nor a job's pipes. */
		int answer = dup2(pipes[1], STDERR_FILENO + 1);
		close_range(STDERR_FILENO + 2, ~0U, 0);
		signal(SIGPIPE, SIG_DFL);
		work(answer);
		_exit(0);
	}
	close(pipes[1]);
	if (between < 0) {
		close(pipes[0]);
		return false;
	}
	while (waitpid(between, NULL, 0) < 0 && errno == EINTR) {
	}
	fcntl(pipes[0], F_SETFL, O_NONBLOCK);
	probe->fd = pipes[0];
	win_watch(probe->fd, ready);
	return true;
}

bool probe_read(struct probe *probe) {
	while (probe->fd >= 0) {
		char over[64];
		bool room = probe->used < probe_room;
		ssize_t got = read(probe->fd, room ? probe->answer + probe->used : over,
			room ? probe_room - probe->used : sizeof(over));
		if (got > 0) {
			probe->used += room ? (size_t)got : 0;
		} else if (got < 0 && errno == EINTR) {
			continue;
		} else if (got < 0 && errno == EAGAIN) {
			return false;
		} else {
			probe_forget(probe);
			return true;
		}
	}
	return false;
}

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "runner.h"

enum {
	running_max = 3,
	waiting_max = 256,
};

struct job {
	pid_t pid;
	int fd;                       /* a pidfd: readable when the program has ended */
	long long started;
	char **argv;
	void (*done)(bool ok, void *data);
	void *data;
};

static struct job running[running_max];
static struct job waiting[waiting_max];
static size_t waiting_count;
static void (*watch_fd)(int fd, void (*ready)(void));

static long long clock_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void argv_free(char **argv) {
	for (size_t i = 0; argv != NULL && argv[i] != NULL; i++) {
		free(argv[i]);
	}
	free(argv);
}

bool runner_has(const char *name) {
	if (strchr(name, '/') != NULL) {
		return access(name, X_OK) == 0;
	}
	const char *path = getenv("PATH");
	char *copy = strdup(path != NULL ? path : "/usr/bin:/bin");
	bool found = false;
	for (char *at = copy, *next; copy != NULL && at != NULL && !found; at = next) {
		next = strchr(at, ':');
		if (next != NULL) {
			*next++ = '\0';
		}
		char *full = NULL;
		if (asprintf(&full, "%s/%s", at[0] != '\0' ? at : ".", name) >= 0) {
			found = access(full, X_OK) == 0;
			free(full);
		}
	}
	free(copy);
	return found;
}

void runner_init(void (*watch)(int fd, void (*ready)(void))) {
	watch_fd = watch;
}

static void ready(void);

/* Starts a waiting program in a free place, if there is both. */
static void fill(void) {
	for (size_t slot = 0; slot < running_max && waiting_count > 0; slot++) {
		if (running[slot].pid != 0) {
			continue;
		}
		struct job job = waiting[0];
		memmove(&waiting[0], &waiting[1], (waiting_count - 1) * sizeof(waiting[0]));
		waiting_count--;
		pid_t pid = fork();
		if (pid == 0) {
			int null = open("/dev/null", O_RDWR);
			if (null >= 0) {
				dup2(null, 0);
				dup2(null, 1);
				dup2(null, 2);
			}
			execvp(job.argv[0], job.argv);
			_exit(127);
		}
		int fd = pid > 0 ? (int)syscall(SYS_pidfd_open, pid, 0) : -1;
		if (pid < 0 || fd < 0) {
			if (pid > 0) {
				kill(pid, SIGKILL);
				waitpid(pid, NULL, 0);
			}
			void (*done)(bool, void *) = job.done;
			void *data = job.data;
			argv_free(job.argv);
			if (done != NULL) {
				done(false, data);
			}
			slot--; /* the place is free still */
			continue;
		}
		job.pid = pid;
		job.fd = fd;
		job.started = clock_ms();
		running[slot] = job;
		if (watch_fd != NULL) {
			watch_fd(fd, ready);
		}
	}
}

bool runner_start(const char *const *argv, void (*done)(bool ok, void *data), void *data) {
	if (waiting_count == waiting_max) {
		return false;
	}
	size_t count = 0;
	while (argv[count] != NULL) {
		count++;
	}
	char **copy = calloc(count + 1, sizeof(*copy));
	for (size_t i = 0; copy != NULL && i < count; i++) {
		copy[i] = strdup(argv[i]);
		if (copy[i] == NULL) {
			argv_free(copy);
			copy = NULL;
		}
	}
	if (copy == NULL) {
		return false;
	}
	waiting[waiting_count++] = (struct job){.argv = copy, .done = done, .data = data};
	fill();
	return true;
}

/* Ends a running job, and tells how it went. */
static void finish(struct job *job, bool killed) {
	int status = 0;
	if (killed) {
		kill(job->pid, SIGKILL);
	}
	waitpid(job->pid, &status, 0);
	if (watch_fd != NULL) {
		watch_fd(job->fd, NULL);
	}
	close(job->fd);
	struct job copy = *job;
	*job = (struct job){0};
	argv_free(copy.argv);
	if (copy.done != NULL) {
		copy.done(!killed && WIFEXITED(status) && WEXITSTATUS(status) == 0, copy.data);
	}
}

static void ready(void) {
	for (size_t i = 0; i < running_max; i++) {
		if (running[i].pid != 0) {
			struct pollfd wait = {running[i].fd, POLLIN, 0};
			if (poll(&wait, 1, 0) > 0) {
				finish(&running[i], false);
			}
		}
	}
	fill();
}

int runner_check(int limit_ms) {
	long long now = clock_ms();
	long long next = 0;
	for (size_t i = 0; i < running_max; i++) {
		if (running[i].pid == 0) {
			continue;
		}
		if (now - running[i].started >= limit_ms) {
			finish(&running[i], true);
			continue;
		}
		long long left = running[i].started + limit_ms - now;
		next = next == 0 || left < next ? left : next;
	}
	fill();
	return next == 0 ? 0 : (int)next;
}

void runner_cancel(void) {
	for (size_t i = 0; i < waiting_count; i++) {
		argv_free(waiting[i].argv);
	}
	waiting_count = 0;
	for (size_t i = 0; i < running_max; i++) {
		if (running[i].pid != 0) {
			kill(running[i].pid, SIGKILL);
			waitpid(running[i].pid, NULL, 0);
			if (watch_fd != NULL) {
				watch_fd(running[i].fd, NULL);
			}
			close(running[i].fd);
			argv_free(running[i].argv);
			running[i] = (struct job){0};
		}
	}
}

size_t runner_busy(void) {
	size_t count = waiting_count;
	for (size_t i = 0; i < running_max; i++) {
		count += running[i].pid != 0;
	}
	return count;
}

void runner_close(void) {
	runner_cancel();
}

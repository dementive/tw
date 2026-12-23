#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/close_range.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "proc.h"

static bool runnable(const char *path) {
	struct stat info;
	return stat(path, &info) == 0 && S_ISREG(info.st_mode) && access(path, X_OK) == 0;
}

bool proc_found(const char *program) {
	if (program[0] == '\0') {
		return false;
	}
	if (strchr(program, '/') != NULL) {
		return runnable(program);
	}
	const char *dirs = getenv("PATH");
	if (dirs == NULL) {
		dirs = "/usr/bin:/bin"; /* as execvp() takes it */
	}
	while (*dirs != '\0') {
		size_t length = strcspn(dirs, ":");
		char path[PATH_MAX];
		if (length > 0 && snprintf(path, sizeof(path), "%.*s/%s", (int)length, dirs,
				program) < (int)sizeof(path) && runnable(path)) {
			return true;
		}
		dirs += length + (dirs[length] == ':');
	}
	return false;
}

/* In the child: becomes the program, or says over `report` why it could not.
 * Only what is safe after a fork of a program with threads, but for the
 * environment, which none of those that give one has. */
static _Noreturn void become(const char *const *argv, const struct proc_start *how, int report) {
	signal(SIGPIPE, SIG_DFL);
	int null = open("/dev/null", O_RDWR);
	if (null >= 0) {
		dup2(null, STDIN_FILENO);
		if (how == NULL || !how->output) {
			dup2(null, STDOUT_FILENO);
			dup2(null, STDERR_FILENO);
		}
		if (null > STDERR_FILENO) {
			close(null);
		}
	}
	/* Whatever was opened without saying so stays here. */
	close_range(STDERR_FILENO + 1, ~0U, CLOSE_RANGE_CLOEXEC);
	for (size_t i = 0; how != NULL && how->env != NULL && how->env[i] != NULL; i++) {
		putenv((char *)how->env[i]);
	}
	if (how != NULL && how->directory != NULL && chdir(how->directory) != 0) {
		fprintf(stderr, "%s: %s: no directory %s\n", program_invocation_short_name, argv[0],
			how->directory); /* it is started all the same */
	}
	execvp(argv[0], (char *const *)argv);
	int why = errno;
	ssize_t told = write(report, &why, sizeof(why));
	(void)told;
	_exit(127);
}

bool proc_spawn(const char *const *argv, const struct proc_start *how) {
	/* Closed by a successful exec: then there is nothing to read. */
	int report[2];
	if (pipe2(report, O_CLOEXEC) != 0) {
		return false;
	}
	/* Twice, so that the program is not this one's child and leaves no zombie. */
	pid_t child = fork();
	if (child == 0) {
		close(report[0]);
		setsid();
		pid_t again = fork();
		if (again == 0) {
			become(argv, how, report[1]);
		}
		if (again < 0) {
			int why = errno;
			ssize_t told = write(report[1], &why, sizeof(why));
			(void)told;
		}
		_exit(0);
	}
	int why = child < 0 ? errno : 0;
	close(report[1]);
	if (child > 0) {
		while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
		}
		ssize_t got;
		int told;
		while ((got = read(report[0], &told, sizeof(told))) < 0 && errno == EINTR) {
		}
		if (got == sizeof(told)) {
			why = told;
		}
	}
	close(report[0]);
	errno = why;
	return why == 0;
}

/* --- Run beside the app ------------------------------------------------------ */

enum {
	slots = 8,
	waiting_max = 256,
};

struct job {
	pid_t pid;  /* 0: the place is free; -1: it could not be started */
	int pidfd;  /* readable once it has ended */
	int pipe;   /* what it prints, or -1 */
	long long deadline;
	char **argv;
	int limit_ms;
	bool lasting; /* left to go on by proc_cancel() */
	char *output;
	size_t used, keep;
	void (*done)(enum proc_end end, const char *output, void *data);
	void *data;
};

static struct job running[slots];
static struct job waiting[waiting_max];
static size_t waiting_count, at_once = 3;
/* Ended for taking too long and not gone yet: one stuck reading a drive that
 * does not answer goes when the drive does. */
static pid_t lingering[slots * 2];
static int poller = -1, timer = -1;

/* What an event of the poller is about: a place, and which of its two. */
enum { FROM_PIDFD, FROM_PIPE, FROM_TIMER };

static long long clock_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool watch(int fd, size_t slot, int from) {
	struct epoll_event event = {.events = EPOLLIN, .data.u64 = slot * 4 + (uint64_t)from};
	return epoll_ctl(poller, EPOLL_CTL_ADD, fd, &event) == 0;
}

/* Closes a descriptor the poller watches. Taken off it by hand: closing does
 * not while a fork that never execs, as a file job's, holds it too, and its
 * end would then be told for ever, and of whatever job has the place next. */
static void unwatch(int fd) {
	epoll_ctl(poller, EPOLL_CTL_DEL, fd, NULL);
	close(fd);
}

int proc_fd(void) {
	if (poller < 0) {
		poller = epoll_create1(EPOLL_CLOEXEC);
		timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
		if (poller < 0 || timer < 0 || !watch(timer, 0, FROM_TIMER)) {
			close(poller);
			close(timer);
			poller = timer = -1;
		}
	}
	return poller;
}

/* Sets the timer for the job that is due first, or stops it. */
static void arm(void) {
	long long first = 0;
	for (size_t i = 0; i < slots; i++) {
		if (running[i].pid != 0 && (first == 0 || running[i].deadline < first)) {
			first = running[i].deadline;
		}
	}
	struct itimerspec spec = {.it_value = {first / 1000, (long)(first % 1000) * 1000000}};
	if (timer >= 0) {
		timerfd_settime(timer, TFD_TIMER_ABSTIME, &spec, NULL);
	}
}

static void argv_free(char **argv) {
	for (size_t i = 0; argv != NULL && argv[i] != NULL; i++) {
		free(argv[i]);
	}
	free(argv);
}

static void job_free(struct job *job) {
	argv_free(job->argv);
	free(job->output);
	*job = (struct job){0};
}

static bool start(struct job *job, size_t slot) {
	int pipes[2] = {-1, -1};
	if (job->keep > 0 && ((job->output = calloc(1, job->keep + 1)) == NULL ||
			pipe2(pipes, O_CLOEXEC) != 0)) {
		return false;
	}
	pid_t pid = fork();
	if (pid == 0) {
		setpgid(0, 0);
		signal(SIGPIPE, SIG_DFL);
		int null = open("/dev/null", O_RDWR);
		dup2(null, STDIN_FILENO);
		dup2(pipes[1] >= 0 ? pipes[1] : null, STDOUT_FILENO);
		dup2(null, STDERR_FILENO);
		close_range(STDERR_FILENO + 1, ~0U, CLOSE_RANGE_CLOEXEC);
		execvp(job->argv[0], job->argv);
		_exit(127);
	}
	if (pipes[1] >= 0) {
		close(pipes[1]);
		fcntl(pipes[0], F_SETFL, O_NONBLOCK);
	}
	int pidfd = pid > 0 ? (int)syscall(SYS_pidfd_open, pid, 0) : -1;
	if (pidfd < 0 || !watch(pidfd, slot, FROM_PIDFD) ||
			(pipes[0] >= 0 && !watch(pipes[0], slot, FROM_PIPE))) {
		if (pid > 0) {
			kill(pid, SIGKILL);
			waitpid(pid, NULL, 0);
		}
		close(pidfd);
		close(pipes[0]);
		return false;
	}
	job->pid = pid;
	job->pidfd = pidfd;
	job->pipe = pipes[0];
	job->deadline = clock_ms() + job->limit_ms;
	return true;
}

/* Has a program that was killed go, waiting no longer than one needs that can. */
static void bury(pid_t pid, int pidfd) {
	struct pollfd gone = {pidfd, POLLIN, 0};
	poll(&gone, 1, 50);
	if (waitpid(pid, NULL, WNOHANG) != 0) {
		return;
	}
	for (size_t i = 0; i < sizeof(lingering) / sizeof(lingering[0]); i++) {
		if (lingering[i] == 0) {
			lingering[i] = pid;
			return;
		}
	}
	/* Too many to note: it stays a zombie until this program ends. */
}

static void bury_lingering(void) {
	for (size_t i = 0; i < sizeof(lingering) / sizeof(lingering[0]); i++) {
		if (lingering[i] != 0 && waitpid(lingering[i], NULL, WNOHANG) != 0) {
			lingering[i] = 0;
		}
	}
}

/* Starts what waits while there are places. One that cannot be started takes
 * its place too, due at once, so that `done` is called as for any other and
 * never from inside proc_run(). */
static void fill(void) {
	bury_lingering();
	for (size_t slot = 0; slot < at_once && waiting_count > 0;) {
		if (running[slot].pid != 0) {
			slot++;
			continue;
		}
		struct job job = waiting[0];
		memmove(&waiting[0], &waiting[1], (--waiting_count) * sizeof(waiting[0]));
		if (!start(&job, slot)) {
			job.pid = job.pidfd = job.pipe = -1;
			job.deadline = 1;
		}
		running[slot++] = job;
	}
	arm();
}

/* Takes what the job has printed so far: what is past `keep` is read and
 * dropped, so that it is not left waiting to print it. */
static void drain(struct job *job) {
	char over[4096];
	while (job->pipe >= 0) {
		bool room = job->used < job->keep;
		ssize_t got = read(job->pipe, room ? job->output + job->used : over,
			room ? job->keep - job->used : sizeof(over));
		if (got > 0) {
			job->used += room ? (size_t)got : 0;
		} else if (got < 0 && errno == EINTR) {
			continue;
		} else {
			if (got == 0) {
				unwatch(job->pipe);
				job->pipe = -1;
			}
			return;
		}
	}
}

/* Lets go of a running job's process and descriptors; how it ended. */
static enum proc_end stop(struct job *job, bool overdue) {
	if (job->pid < 0) {
		return PROC_FAILED;
	}
	if (overdue) {
		kill(-job->pid, SIGKILL);
		kill(job->pid, SIGKILL); /* if it had no time to take its group */
		bury(job->pid, job->pidfd);
	}
	int status = 0;
	while (!overdue && waitpid(job->pid, &status, 0) < 0 && errno == EINTR) {
	}
	drain(job); /* what a program it left behind prints later is not waited for */
	unwatch(job->pidfd);
	if (job->pipe >= 0) {
		unwatch(job->pipe);
	}
	return overdue ? PROC_OVERDUE :
		WIFEXITED(status) && WEXITSTATUS(status) == 0 ? PROC_OK : PROC_FAILED;
}

static void finish(struct job *job, bool overdue) {
	enum proc_end end = stop(job, overdue);
	struct job over = *job;
	*job = (struct job){0};
	if (over.done != NULL) {
		over.done(end, over.output != NULL ? over.output : "", over.data);
	}
	job_free(&over);
}

static bool queue(const char *const *argv, int limit_ms, size_t keep, bool lasting,
		void (*done)(enum proc_end end, const char *output, void *data), void *data) {
	if (proc_fd() < 0 || waiting_count == waiting_max) {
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
	waiting[waiting_count++] = (struct job){.argv = copy, .limit_ms = limit_ms > 0 ? limit_ms : 1,
		.lasting = lasting, .keep = keep, .done = done, .data = data};
	fill();
	return true;
}

bool proc_run(const char *const *argv, int limit_ms, size_t keep,
		void (*done)(enum proc_end end, const char *output, void *data), void *data) {
	return queue(argv, limit_ms, keep, false, done, data);
}

bool proc_run_lasting(const char *const *argv, int limit_ms,
		void (*done)(enum proc_end end, const char *output, void *data), void *data) {
	/* With nothing it prints kept: a pipe nobody reads would end it. */
	return queue(argv, limit_ms, 0, true, done, data);
}

/* One thing at a time: what `done` starts or cancels cannot then be mistaken
 * for what another event was about. The descriptor stays readable while there
 * is more. */
void proc_ready(void) {
	struct epoll_event event;
	if (poller < 0 || epoll_wait(poller, &event, 1, 0) != 1) {
		return;
	}
	size_t slot = (size_t)(event.data.u64 / 4);
	switch (event.data.u64 % 4) {
	case FROM_PIDFD:
		if (running[slot].pid != 0) {
			finish(&running[slot], false);
		}
		break;
	case FROM_PIPE:
		if (running[slot].pid != 0) {
			drain(&running[slot]);
		}
		break;
	case FROM_TIMER: {
		uint64_t fired;
		ssize_t got = read(timer, &fired, sizeof(fired));
		(void)got;
		long long now = clock_ms();
		for (size_t i = 0; i < slots; i++) {
			if (running[i].pid != 0 && now >= running[i].deadline) {
				finish(&running[i], true);
				break;
			}
		}
		break;
	}
	}
	fill();
}

size_t proc_busy(void) {
	size_t count = waiting_count;
	for (size_t i = 0; i < slots; i++) {
		count += running[i].pid != 0;
	}
	return count;
}

void proc_wait(int limit_ms) {
	long long until = clock_ms() + limit_ms;
	while (proc_busy() > 0) {
		long long left = until - clock_ms();
		struct pollfd wait = {poller, POLLIN, 0};
		if (left <= 0 || (poll(&wait, 1, (int)left) < 0 && errno != EINTR)) {
			return;
		}
		proc_ready();
	}
}

void proc_at_once(size_t count) {
	at_once = count < 1 ? 1 : count > slots ? slots : count;
}

void proc_forget(void (*done)(enum proc_end end, const char *output, void *data),
		void (*dropped)(void *data)) {
	size_t kept = 0;
	for (size_t i = 0; i < waiting_count; i++) {
		if (waiting[i].done != done) {
			waiting[kept++] = waiting[i];
			continue;
		}
		void *data = waiting[i].data;
		job_free(&waiting[i]);
		dropped(data);
	}
	waiting_count = kept;
}

void proc_cancel(void) {
	for (size_t i = 0; i < waiting_count; i++) {
		job_free(&waiting[i]);
	}
	waiting_count = 0;
	for (size_t i = 0; i < slots; i++) {
		if (running[i].pid == 0) {
			continue;
		}
		if (running[i].lasting && running[i].pid > 0) {
			unwatch(running[i].pidfd);
		} else {
			stop(&running[i], true);
		}
		job_free(&running[i]);
	}
	arm();
}

void proc_close(void) {
	proc_cancel();
	if (poller >= 0) {
		close(poller);
		close(timer);
	}
	poller = timer = -1;
}

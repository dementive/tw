#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/close_range.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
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

#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <unistd.h>

#include "once.h"
#include "say.h"

static int held = -1;

bool only_one(const char *name) {
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	char path[4096];
	if (runtime == NULL || snprintf(path, sizeof(path), "%s/%s.pid", runtime, name) >=
			(int)sizeof(path)) {
		return true;
	}
	int lock = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (lock < 0) {
		return true;
	}
	if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
		char text[32] = "";
		ssize_t length = read(lock, text, sizeof(text) - 1);
		long pid = length > 0 ? strtol(text, NULL, 10) : 0;
		if (pid > 0) {
			kill((pid_t)pid, SIGTERM);
			say("closed the one that was open");
		}
		close(lock);
		return false;
	}
	char text[32];
	int length = snprintf(text, sizeof(text), "%d\n", (int)getpid());
	if (ftruncate(lock, 0) != 0 || write(lock, text, (size_t)length) != length) {
		say("could not write %s", path);
	}
	held = lock; /* until the exit */
	return true;
}

void only_one_done(void) {
	if (held >= 0) {
		flock(held, LOCK_UN); /* also for a parent that has it open */
		close(held);
		held = -1;
	}
}

/*
 * tw-agent: what the owner's assistant sees and does on the desktop goes through
 * here. Started by tw for the program in its config.h, with that program at one end
 * of a socket and tw at one end of another; ends with either. docs/agent.md.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "agent.h"

enum { app_line_most = 16 * 1024 * 1024, threads_most = 32 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed;
static pthread_t main_thread;
static unsigned waiting, working;
static struct channel app = {.fd = -1};
static int again = -1;

long long now_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void main_again(void) {
	if (!pthread_equal(pthread_self(), main_thread)) {
		eventfd_write(again, 1);
	}
}

static _Thread_local const bool *halt;

void halt_with(const bool *flag) {
	halt = flag;
}

bool halted(void) {
	return halt != NULL && *halt;
}

void wake_waiters(void) {
	if (waiting > 0) {
		pthread_cond_broadcast(&changed);
	}
}

bool wait_change(long long until) {
	if (halted()) {
		return false;
	}
	waiting++;
	int result;
	if (until == 0) {
		result = pthread_cond_wait(&changed, &lock);
	} else {
		struct timespec end = {until / 1000, (long)(until % 1000) * 1000000};
		result = pthread_cond_timedwait(&changed, &lock, &end);
	}
	waiting--;
	return result == 0 && !halted();
}

bool wait_for(const bool *done, int limit) {
	long long until = now_ms() + limit;
	while ((done == NULL || !*done) && limit > 0 && wait_change(until)) {
	}
	return done != NULL && *done;
}

/* --- Work ----------------------------------------------------------------------------- */

struct work {
	void (*work)(void *data);
	void *data;
};

static void *work_run(void *data) {
	struct work work = *(struct work *)data;
	free(data);
	pthread_mutex_lock(&lock);
	work.work(work.data);
	working--;
	wake_waiters();
	pthread_mutex_unlock(&lock);
	return NULL;
}

static bool work_start(void (*function)(void *data), void *data, unsigned limit) {
	struct work *work = working < limit ? malloc(sizeof(*work)) : NULL;
	if (work == NULL) {
		return false;
	}
	*work = (struct work){function, data};
	pthread_attr_t attributes;
	pthread_t thread;
	pthread_attr_init(&attributes);
	pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&attributes, 512 * 1024);
	int failed = pthread_create(&thread, &attributes, work_run, work);
	pthread_attr_destroy(&attributes);
	if (failed) {
		free(work);
		return false;
	}
	working++;
	return true;
}

bool work_begin(void (*function)(void *data), void *data) {
	return work_start(function, data, threads_most);
}

bool work_begin_control(void (*function)(void *data), void *data) {
	return work_start(function, data, threads_most + 1);
}

/* --- The app --------------------------------------------------------------------------- */

void app_say(struct text *line) {
	channel_send(&app, line);
	main_again();
}

void app_event(const char *format, ...) {
	struct text line = {0};
	va_list args;
	va_start(args, format);
	text_vformat(&line, format, args);
	va_end(args);
	app_say(&line);
}

/* --- Waiting for what comes --------------------------------------------------------------- */

static bool turn(void) {
	enum { TW, APP, AGAIN, LISTENER, FIREFOX, NATIVE, COPY, COUNT };
	struct pollfd wait[COUNT];
	int limit = hold_expire(), look = show_turn();
	limit = look >= 0 && (limit < 0 || look < limit) ? look : limit;
	if (!channel_flush(&app) || !hands_flush()) {
		return false;
	}
	if (page_here()) {
		page_flush();
	}
	wait[TW] = (struct pollfd){.fd = hands_fd(), .events = POLLIN};
	wait[APP] = (struct pollfd){.fd = app.fd, .events = (short)(POLLIN | (channel_waits(&app) ? POLLOUT : 0))};
	wait[AGAIN] = (struct pollfd){.fd = again, .events = POLLIN};
	wait[LISTENER] = (struct pollfd){.fd = page_listener(), .events = POLLIN};
	wait[FIREFOX] = (struct pollfd){.fd = page_fd(), .events = (short)(POLLIN | (page_waits() ? POLLOUT : 0))};
	wait[NATIVE] = (struct pollfd){.fd = native_fd(), .events = POLLIN};
	wait[COPY] = (struct pollfd){.fd = hands_copy_fd(), .events = POLLIN};
	pthread_mutex_unlock(&lock);
	int ready = poll(wait, COUNT, limit);
	pthread_mutex_lock(&lock);
	if (ready < 0 && errno != EINTR) {
		hands_ready(false);
		return false;
	}
	if (ready <= 0) {
		return hands_ready(false);
	}
	/* Dispatching tw can replace the blocking pipe that poll saw. */
	if (wait[COPY].revents != 0) {
		hands_copy_read();
	}
	if (!hands_ready(wait[TW].revents != 0)) {
		return false;
	}
	if (wait[AGAIN].revents != 0) {
		eventfd_t times;
		eventfd_read(again, &times);
	}
	if ((wait[APP].revents & (POLLIN | POLLHUP | POLLERR)) != 0 && !channel_read(&app, work_line)) {
		return false;
	}
	if (page_fd() >= 0 && wait[FIREFOX].fd == page_fd() && (wait[FIREFOX].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
		page_receive();
	}
	if (wait[LISTENER].revents != 0) {
		page_accept();
	}
	if (wait[NATIVE].revents != 0 && wait[NATIVE].fd == native_fd()) {
		native_ready();
	}
	wake_waiters();
	return true;
}

int main(int argc, char **argv) {
	/* Firefox gives its helpers the path of the manifest and the add-on's name, and
	 * takes no arguments for them. */
	if ((argc == 2 && strcmp(argv[1], "--firefox") == 0) || (argc == 3 && strcmp(argv[2], "tw-agent@tw") == 0)) {
		return helper_run();
	}
	const char *number = getenv("TW_AGENT_APP");
	char *end = NULL;
	long fd = number != NULL ? strtol(number, &end, 10) : -1;
	if (argc != 1 || fd <= 2 || *end != '\0' || fcntl((int)fd, F_SETFD, FD_CLOEXEC) != 0) {
		fprintf(stderr, "tw-agent is started by tw, for the program that agent_program in its config.h names\n");
		return 2;
	}
	unsetenv("TW_AGENT_APP");
	/* What it has read stays in its memory: no other program of the account may look into
	 * that, and no core of it is written. */
	prctl(PR_SET_DUMPABLE, 0);
	setrlimit(RLIMIT_CORE, &(struct rlimit){0, 0});
	signal(SIGPIPE, SIG_IGN);
	pthread_condattr_t attributes;
	pthread_condattr_init(&attributes);
	pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	pthread_cond_init(&changed, &attributes);
	main_thread = pthread_self();
	again = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	channel_open(&app, (int)fd, app_line_most);
	pthread_mutex_lock(&lock);
	if (again < 0 || !hands_open()) {
		fprintf(stderr, "tw-agent: expected a private connection from tw with agent protocol version 5\n");
		return 1;
	}
	page_open();
	while (turn()) {
	}
	/* With everything it held; threads that wait never wake, as this has the lock. */
#ifdef TW_AGENT_TESTING
	/* For the sanitizer, which wants to know that nothing is left. */
	page_close();
	for (int i = 0; i < 200 && working > 0; i++) {
		hold_drop_all();
		pthread_cond_broadcast(&changed);
		wait_for(NULL, 10);
	}
	if (working == 0) {
		work_close();
		page_close();
		hands_close();
		channel_close(&app);
		pthread_mutex_unlock(&lock);
		prctl(PR_SET_DUMPABLE, 1);
		exit(0);
	}
#endif
	_exit(0);
}

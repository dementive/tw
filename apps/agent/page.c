/*
 * The add-on in the owner's Firefox: who may speak for it, waking it, and asking it
 * things. The add-on costs nothing while nobody asks: it does not run. A key that
 * only it knows, sent to a window of Firefox, starts it; it then starts this program
 * again as its helper (helper.c), which comes to the socket here.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "agent.h"
#include "config.h"

#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77
#endif

enum { answer_line_most = 64 * 1024 * 1024, question_most = 1024 * 1024 - 64 /* Firefox's limit */ };

static const char wake_key[] = "ctrl+alt+F12"; /* as in firefox/manifest.json */

static int listener = -1;
static struct channel firefox = {.fd = -1};
static bool here, waking;
#define missing_words "the add-on in Firefox does not answer: it is not installed, or switched off"

/* A question to the add-on, on the stack of the thread that asks it. */
struct question {
	struct question *next;
	unsigned id;
	bool done;
	struct json answer;
};

static struct question *questions;
static unsigned last_question;
/* The next number for an element, by what the add-on has said: Firefox may be started anew, and no number is
 * to stand for two things. */
static double next_number = 1;

/* Which window of Firefox's is which of tw's. */
static struct { double firefox; uint32_t id; } known[32];
static size_t known_next;

/* --- Who is at the door ------------------------------------------------------------------ */

/* The file a process runs, as it was called when it started. */
static bool program_of(long pid, char *out, size_t size) {
	char link[64];
	snprintf(link, sizeof(link), "/proc/%ld/exe", pid);
	ssize_t length = readlink(link, out, size - 1);
	if (length <= 0) {
		return false;
	}
	out[length] = '\0';
	/* An update has replaced it since. */
	char *gone = strstr(out, " (deleted)");
	if (gone != NULL && gone[10] == '\0') {
		*gone = '\0';
	}
	return true;
}

static long parent_of(long pid) {
	char path[64], line[1024];
	snprintf(path, sizeof(path), "/proc/%ld/stat", pid);
	FILE *stream = fopen(path, "re");
	long parent = -1;
	if (stream != NULL) {
		size_t length = fread(line, 1, sizeof(line) - 1, stream);
		line[length] = '\0';
		/* "pid (name) state parent": the name may hold anything. */
		char *after = strrchr(line, ')');
		if (after == NULL || sscanf(after + 1, " %*c %ld", &parent) != 1) {
			parent = -1;
		}
		fclose(stream);
	}
	return parent;
}

static bool is_firefox(const char *program) {
#ifdef TW_AGENT_TESTING /* the tests' own build, which is not installed */
	const char *tested = getenv("TW_AGENT_FIREFOX");
	if (tested != NULL && strcmp(program, tested) == 0) {
		return true;
	}
#endif
	return app_is(program, firefox_programs, sizeof(firefox_programs) / sizeof(firefox_programs[0]));
}

/* This program itself, run by Firefox: anybody else of the account could otherwise
 * pretend to be a page, or listen to what is written into one. */
static bool welcome(int fd) {
	int process = -1;
	socklen_t length = sizeof(process);
	if (getsockopt(fd, SOL_SOCKET, SO_PEERPIDFD, &process, &length) != 0) {
		return false;
	}
	char path[64], line[256], mine[PATH_MAX], theirs[PATH_MAX], parents[PATH_MAX];
	long pid = -1;
	snprintf(path, sizeof(path), "/proc/self/fdinfo/%d", process);
	FILE *stream = fopen(path, "re");
	while (stream != NULL && fgets(line, sizeof(line), stream) != NULL) {
		sscanf(line, "Pid: %ld", &pid);
	}
	if (stream != NULL) {
		fclose(stream);
	}
	bool good = pid > 0 && program_of(getpid(), mine, sizeof(mine)) && program_of(pid, theirs, sizeof(theirs)) &&
		strcmp(mine, theirs) == 0 && program_of(parent_of(pid), parents, sizeof(parents)) && is_firefox(parents);
	/* The number was still its own while all this was looked up. */
	struct pollfd ended = {.fd = process, .events = POLLIN};
	good = good && poll(&ended, 1, 0) == 0;
	close(process);
	return good;
}

/* --- The connection -------------------------------------------------------------------------- */

bool page_open(void) {
	struct sockaddr_un address = {.sun_family = AF_UNIX};
	if (!socket_path(address.sun_path, sizeof(address.sun_path))) {
		return false;
	}
	char *slash = strrchr(address.sun_path, '/');
	*slash = '\0';
	mkdir(address.sun_path, 0700);
	*slash = '/';
	unlink(address.sun_path);
	listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	return listener >= 0 && bind(listener, (struct sockaddr *)&address, sizeof(address)) == 0 && listen(listener, 4) == 0;
}

static void gone(void) {
	channel_close(&firefox);
	here = false;
	memset(known, 0, sizeof(known));
	for (struct question *question = questions; question != NULL; question = question->next) {
		question->done = true;
	}
	work_page_gone();
	show_page_gone();
	point_lost();
}

void page_close(void) {
	gone();
	if (listener >= 0) {
		close(listener);
		listener = -1;
	}
}

int page_listener(void) {
	return listener;
}

int page_fd(void) {
	return firefox.fd;
}

bool page_waits(void) {
	return channel_waits(&firefox);
}

bool page_here(void) {
	return here;
}

void page_accept(void) {
	int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
	if (fd < 0) {
		return;
	}
	if (here || !welcome(fd)) {
		close(fd);
		return;
	}
	channel_open(&firefox, fd, answer_line_most);
	here = true;
	struct text hello = {0};
	text_format(&hello, "{\"do\":\"hello\",\"next\":%.0f}", next_number);
	channel_send(&firefox, &hello);
	channel_flush(&firefox);
}

static void on_line(const char *text, size_t length) {
	struct json line;
	if (!json_parse(text, length, &line)) {
		return;
	}
	double id = json_number(json_get(&line, "id"), -1), next = json_number(json_get(&line, "next"), 1);
	next_number = next > next_number && next < 1e15 ? next : next_number;
	if (json_get(&line, "event") != NULL) {
		point_said(&line);
		return;
	}
	for (struct question *question = questions; question != NULL; question = question->next) {
		if (question->id == id && !question->done) {
			question->answer = line;
			question->done = true;
			return;
		}
	}
	/* What nobody asked for: the owner has done something in a page. */
	for (size_t i = 0; i < line.count; i++) {
		if (strcmp(line.children[i].key, "shown") == 0) {
			show_page(&line.children[i]);
		}
	}
	json_free(&line);
}

void page_ready(bool readable, bool writable) {
	if ((writable && !channel_flush(&firefox)) || (readable && !channel_read(&firefox, on_line))) {
		gone();
	}
}

/* --- Asking -------------------------------------------------------------------------------------- */

/* Presses the add-on's key in up to three windows of Firefox, until it is here. The
 * window that the owner has in front comes last: a key lends it the focus. */
/* When the add-on was called in vain, and in which windows: as long as one of them is there it is the same Firefox. */
static long long missed;
static uint32_t missed_in[8];

bool page_missing(void) {
	if (here || missed == 0) {
		return false;
	}
	struct window *windows;
	size_t count;
	bool same = false;
	windows_now(&windows, &count, NULL);
	for (size_t i = 0; i < count; i++) {
		for (size_t j = 0; j < sizeof(missed_in) / sizeof(missed_in[0]); j++) {
			same = same || (missed_in[j] == windows[i].id && app_is(windows[i].app, firefox_apps, sizeof(firefox_apps) / sizeof(firefox_apps[0])));
		}
	}
	windows_free(windows, count);
	missed = same ? missed : 0;
	return same;
}

void page_expect(void) {
	missed = 0;
}

bool page_call(char *why) {
	struct window *windows;
	size_t count, tried = 0;
	bool pressed = false;
	windows_now(&windows, &count, NULL);
	snprintf(why, why_most, "Firefox is not running");
	for (int focused = 0; focused < 2; focused++) {
		for (size_t i = 0; i < count && !(pressed && here) && tried < 3; i++) {
			if (windows[i].focused != (focused == 1) || !app_is(windows[i].app, firefox_apps, sizeof(firefox_apps) / sizeof(firefox_apps[0]))) {
				continue;
			}
			tried++;
			enum status status = hand_key(windows[i].id, wake_key);
			pressed = status == DONE;
			if (!pressed) {
				snprintf(why, why_most, "%s", status_words(status));
			} else if (!wait_for(&here, wake_limit)) {
				snprintf(why, why_most, missing_words);
				missed = now_ms();
				memset(missed_in, 0, sizeof(missed_in));
				for (size_t j = 0, n = 0; j < count; j++) {
					if (n < sizeof(missed_in) / sizeof(missed_in[0]) && app_is(windows[j].app, firefox_apps, sizeof(firefox_apps) / sizeof(firefox_apps[0]))) {
						missed_in[n++] = windows[j].id;
					}
				}
			}
		}
	}
	windows_free(windows, count);
	return pressed && here;
}

static bool wake(char *why) {
	while (!here && waking && !halted()) {
		wait_for(NULL, 20);
	}
	if (here || halted()) {
		return here;
	}
	waking = true;
	/* The owner may have switched it on since: it is tried again, but not for each thing that is asked. */
	if (page_missing() && now_ms() - missed < missing_kept) {
		snprintf(why, why_most, missing_words);
	} else {
		page_call(why);
	}
	waking = false;
	return here;
}

bool page_ask(struct text *line, int limit, struct json *answer, char *why) {
	*answer = (struct json){0};
	if (line->length > question_most + 1) {
		snprintf(why, why_most, "that is more text than Firefox takes at once");
		text_clear(line);
		return false;
	}
	/* Waking Firefox releases the lock. Stop may have run as the add-on connected. */
	if (halted() || !wake(why) || halted()) {
		text_clear(line);
		return false;
	}
	struct question question = {.next = questions, .id = ++last_question};
	text_format(line, ",\"id\":%u}", question.id);
	if (line->failed) {
		text_clear(line);
		snprintf(why, why_most, "there is no memory for a Firefox request");
		return false;
	}
	questions = &question;
	channel_send(&firefox, line);
	main_again();
	bool in_time = wait_for(&question.done, limit);
	struct question **at = &questions;
	while (*at != &question) {
		at = &(*at)->next;
	}
	*at = question.next;
	*answer = question.answer;
	if (!in_time || question.answer.kind != JSON_OBJECT) {
		json_free(answer);
		snprintf(why, why_most, in_time ? "Firefox went away" :
			"Firefox does not answer: it is busy");
		return false;
	}
	const char *wrong = json_string(json_get(answer, "why"), NULL);
	if (wrong != NULL) {
		snprintf(why, why_most, "%s", wrong);
		json_free(answer);
		return false;
	}
	return true;
}

void page_tell(struct text *line) {
	if (here) {
		channel_send(&firefox, line);
		main_again();
	}
	text_clear(line);
}

/* --- Which window is which --------------------------------------------------------------------------- */

void page_forget_window(uint32_t id) {
	for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		if (known[i].id == id) {
			known[i].id = 0;
		}
	}
}

/* Firefox does not know what tw calls its windows, but tw sees their titles: the one
 * in question is given a mark in front of its title for a moment. */
uint32_t page_window(double window) {
	for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		if (known[i].id != 0 && known[i].firefox == window) {
			return known[i].id;
		}
	}
	/* A page that could tell what comes would have it in its own title. */
	char mark[48], why[why_most];
	uint64_t chance[2];
	if (getrandom(chance, sizeof(chance), 0) != sizeof(chance)) {
		return 0;
	}
	snprintf(mark, sizeof(mark), "tw-agent-%016llx%08llx ", (unsigned long long)chance[0], (unsigned long long)chance[1] >> 32);
	struct text line = {0};
	struct json answer;
	text_format(&line, "{\"do\":\"name\",\"window\":%.0f,\"title\":\"%s\"", window, mark);
	if (!page_ask(&line, answer_limit, &answer, why)) {
		return 0;
	}
	json_free(&answer);
	uint32_t found = 0;
	for (int tries = 0; tries < 60 && found == 0 && !halted(); tries++) {
		struct window *windows;
		size_t count;
		if (tries > 0) {
			wait_for(NULL, 25);
		}
		windows_now(&windows, &count, NULL);
		for (size_t i = 0; i < count; i++) {
			if (strncmp(windows[i].title, mark, strlen(mark)) == 0) {
				found = windows[i].id;
			}
		}
		windows_free(windows, count);
	}
	/* Taken off again, also when the owner has stopped the rest. */
	text_format(&line, "{\"id\":0,\"do\":\"name\",\"window\":%.0f,\"title\":\"\"}", window);
	page_tell(&line);
	if (found != 0) {
		known[known_next % (sizeof(known) / sizeof(known[0]))].firefox = window;
		known[known_next++ % (sizeof(known) / sizeof(known[0]))].id = found;
	}
	return found;
}

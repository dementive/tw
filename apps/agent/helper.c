/*
 * What Firefox starts for the add-on: carries its messages (four bytes of length,
 * then JSON) to tw-agent as lines, and tw-agent's lines back. Says nothing on
 * stderr, which Firefox would put in its console, and ends when either side does.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "agent.h"

enum { message_most = 64 * 1024 * 1024, to_firefox_most = 1024 * 1024 };

bool socket_path(char *out, size_t size) {
	const char *dir = getenv("XDG_RUNTIME_DIR");
	return dir != NULL && dir[0] == '/' && snprintf(out, size, "%s/tw-agent/firefox", dir) < (int)size;
}

static bool write_all(int fd, const char *bytes, size_t length) {
	while (length > 0) {
		ssize_t done = write(fd, bytes, length);
		if (done < 0 && errno == EINTR) {
			continue;
		}
		if (done <= 0) {
			return false;
		}
		bytes += done;
		length -= (size_t)done;
	}
	return true;
}

/* Reads once. False at the end. */
static bool take(int fd, struct text *into) {
	char bytes[65536];
	ssize_t got;
	while ((got = read(fd, bytes, sizeof(bytes))) < 0 && errno == EINTR) {
	}
	if (got > 0) {
		text_add(into, bytes, (size_t)got);
	}
	return got > 0 && !into->failed;
}

static void used_up(struct text *text, size_t length) {
	if (length == text->length) {
		text_clear(text); /* what a page said does not stay here */
		return;
	}
	text->length -= length;
	memmove(text->data, text->data + length, text->length);
}

/* Whole messages of Firefox's, as lines. */
static bool to_agent(int agent, struct text *in) {
	for (;;) {
		uint32_t length;
		if (in->length < sizeof(length)) {
			return true;
		}
		memcpy(&length, in->data, sizeof(length));
		if (length > message_most) {
			return false;
		}
		if (in->length < sizeof(length) + length) {
			return true;
		}
		if (memchr(in->data + sizeof(length), '\n', length) != NULL ||
				!write_all(agent, in->data + sizeof(length), length) || !write_all(agent, "\n", 1)) {
			return false;
		}
		used_up(in, sizeof(length) + length);
	}
}

static bool to_firefox(struct text *in, size_t *looked) {
	char *end;
	while (in->length > *looked && (end = memchr(in->data + *looked, '\n', in->length - *looked)) != NULL) {
		uint32_t length = (uint32_t)(end - in->data);
		if (length > to_firefox_most || !write_all(STDOUT_FILENO, (const char *)&length, sizeof(length)) ||
				!write_all(STDOUT_FILENO, in->data, length)) {
			return false;
		}
		used_up(in, (size_t)length + 1);
		*looked = 0;
	}
	*looked = in->length;
	return in->length <= to_firefox_most;
}

int helper_run(void) {
	struct sockaddr_un address = {.sun_family = AF_UNIX};
	int agent = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (agent < 0 || !socket_path(address.sun_path, sizeof(address.sun_path)) ||
			connect(agent, (struct sockaddr *)&address, sizeof(address)) != 0) {
		return 1;
	}
	struct text from_firefox = {0}, from_agent = {0};
	size_t looked = 0;
	bool known = false;
	struct pollfd wait[] = {{.fd = STDIN_FILENO, .events = POLLIN}, {.fd = agent, .events = POLLIN}};
	for (;;) {
		if (poll(wait, 2, -1) < 0) {
			if (errno == EINTR) {
				continue;
			}
			break;
		}
		if (wait[0].revents != 0 && (!take(STDIN_FILENO, &from_firefox) || !to_agent(agent, &from_firefox))) {
			break;
		}
		if (wait[1].revents != 0) {
			if (!take(agent, &from_agent) || !to_firefox(&from_agent, &looked)) {
				break;
			}
			if (!known) {
				/* tw-agent has looked who this is, for which it had to be let; from now on
				 * no other program may look into this one. */
				known = true;
				prctl(PR_SET_DUMPABLE, 0);
			}
		}
	}
	text_clear(&from_firefox);
	text_clear(&from_agent);
	return 0;
}

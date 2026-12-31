#define _GNU_SOURCE
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "agent.h"

struct parcel {
	struct parcel *next;
	struct text line;
	size_t sent;
};

void channel_open(struct channel *channel, int fd, size_t line_most) {
	*channel = (struct channel){.fd = fd, .line_most = line_most};
	channel->out_end = &channel->out;
}

static void parcel_drop(struct channel *channel) {
	struct parcel *parcel = channel->out;
	channel->out = parcel->next;
	if (channel->out == NULL) {
		channel->out_end = &channel->out;
	}
	text_clear(&parcel->line);
	free(parcel);
}

void channel_close(struct channel *channel) {
	while (channel->out != NULL) {
		parcel_drop(channel);
	}
	text_clear(&channel->in);
	if (channel->fd >= 0) {
		close(channel->fd);
	}
	channel->fd = -1;
}

void channel_send(struct channel *channel, struct text *line) {
	text_put(line, "\n");
	struct parcel *parcel = line->failed || channel->fd < 0 ? NULL : malloc(sizeof(*parcel));
	if (parcel == NULL) {
		text_clear(line);
		return;
	}
	*parcel = (struct parcel){.line = *line};
	*line = (struct text){0};
	*channel->out_end = parcel;
	channel->out_end = &parcel->next;
}

bool channel_waits(const struct channel *channel) {
	return channel->out != NULL;
}

bool channel_flush(struct channel *channel) {
	while (channel->out != NULL) {
		struct parcel *parcel = channel->out;
		ssize_t sent = send(channel->fd, parcel->line.data + parcel->sent, parcel->line.length - parcel->sent,
			MSG_NOSIGNAL | MSG_DONTWAIT);
		if (sent < 0) {
			if (errno == EINTR) {
				continue;
			}
			return errno == EAGAIN;
		}
		parcel->sent += (size_t)sent;
		if (parcel->sent == parcel->line.length) {
			parcel_drop(channel);
		}
	}
	return true;
}

bool channel_read(struct channel *channel, void (*line)(const char *text, size_t length)) {
	enum { most = 65536 };
	/* Only what is there: with a sender faster than this program the others would
	 * never have their turn. */
	for (int i = 0; i < 64; i++) {
		struct text *in = &channel->in;
		/* A short request should not allocate and wipe 64 KiB. */
		if (!text_reserve(in, in->room == 0 ? 1023 : 1)) {
			return false;
		}
		size_t space = in->room - in->length - 1;
		size_t chunk = space < most ? space : most;
		ssize_t got = recv(channel->fd, in->data + in->length, chunk, MSG_DONTWAIT);
		if (got < 0 && errno == EINTR) {
			continue;
		}
		if (got < 0 && errno == EAGAIN) {
			break;
		}
		if (got <= 0) {
			return false;
		}
		in->length += (size_t)got;
		in->data[in->length] = '\0';
		char *end;
		size_t from = 0;
		while ((end = memchr(in->data + channel->looked, '\n', in->length - channel->looked)) != NULL) {
			size_t at = (size_t)(end - in->data);
			if (at - from > channel->line_most) {
				return false;
			}
			line(in->data + from, at - from);
			if (channel->fd < 0) {
				return true; /* closed by what the line said */
			}
			from = channel->looked = at + 1;
		}
		if (from == in->length) {
			text_clear(in);
		} else if (from > 0) {
			in->length -= from;
			memmove(in->data, in->data + from, in->length);
			explicit_bzero(in->data + in->length, from);
		}
		channel->looked = in->length;
		if (in->length > channel->line_most) {
			return false;
		}
		if ((size_t)got < chunk) {
			break;
		}
	}
	return true;
}

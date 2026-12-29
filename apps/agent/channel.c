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
	int file;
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
	if (parcel->file >= 0) {
		close(parcel->file);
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

void channel_send(struct channel *channel, struct text *line, int file) {
	text_put(line, "\n");
	struct parcel *parcel = line->failed || channel->fd < 0 ? NULL : malloc(sizeof(*parcel));
	if (parcel == NULL) {
		text_clear(line);
		if (file >= 0) {
			close(file);
		}
		return;
	}
	*parcel = (struct parcel){.line = *line, .file = file};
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
		struct iovec bytes = {parcel->line.data + parcel->sent, parcel->line.length - parcel->sent};
		union {
			struct cmsghdr align;
			char room[CMSG_SPACE(sizeof(int))];
		} control = {0};
		struct msghdr message = {.msg_iov = &bytes, .msg_iovlen = 1};
		if (parcel->file >= 0) {
			message.msg_control = control.room;
			message.msg_controllen = sizeof(control.room);
			struct cmsghdr *header = CMSG_FIRSTHDR(&message);
			*header = (struct cmsghdr){.cmsg_level = SOL_SOCKET, .cmsg_type = SCM_RIGHTS, .cmsg_len = CMSG_LEN(sizeof(int))};
			memcpy(CMSG_DATA(header), &parcel->file, sizeof(int));
		}
		ssize_t sent = sendmsg(channel->fd, &message, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (sent < 0) {
			if (errno == EINTR) {
				continue;
			}
			return errno == EAGAIN;
		}
		if (parcel->file >= 0) {
			close(parcel->file);
			parcel->file = -1;
		}
		parcel->sent += (size_t)sent;
		if (parcel->sent == parcel->line.length) {
			parcel_drop(channel);
		}
	}
	return true;
}

bool channel_read(struct channel *channel, void (*line)(const char *text, size_t length)) {
	char bytes[65536];
	/* Only what is there: with a sender faster than this program the others would
	 * never have their turn. */
	for (int i = 0; i < 64; i++) {
		ssize_t got = recv(channel->fd, bytes, sizeof(bytes), MSG_DONTWAIT);
		if (got < 0 && errno == EINTR) {
			continue;
		}
		if (got < 0 && errno == EAGAIN) {
			break;
		}
		if (got <= 0) {
			return false;
		}
		text_add(&channel->in, bytes, (size_t)got);
		explicit_bzero(bytes, (size_t)got);
		if (channel->in.failed) {
			return false;
		}
		char *end;
		size_t from = 0;
		while ((end = memchr(channel->in.data + channel->looked, '\n', channel->in.length - channel->looked)) != NULL) {
			size_t at = (size_t)(end - channel->in.data);
			line(channel->in.data + from, at - from);
			if (channel->fd < 0) {
				return true; /* closed by what the line said */
			}
			from = channel->looked = at + 1;
		}
		if (from == channel->in.length) {
			text_clear(&channel->in);
		} else if (from > 0) {
			channel->in.length -= from;
			memmove(channel->in.data, channel->in.data + from, channel->in.length);
		}
		channel->looked = channel->in.length;
		if (channel->in.length > channel->line_most) {
			return false;
		}
		if ((size_t)got < sizeof(bytes)) {
			break;
		}
	}
	return true;
}

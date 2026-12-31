/*
 * A file read in a child of the viewer, whose answer comes back over a
 * socketpair with, if it has one, a memfd that holds the data: a decoder or a
 * parser that crashes, or takes seconds, costs the viewer nothing, and no
 * thread is needed. The child closes every descriptor but its end of the
 * pair and dies with the viewer.
 */
#ifndef TW_VIEW_READER_H
#define TW_VIEW_READER_H

#include <stdbool.h>
#include "../common/memory.h"
#include <stddef.h>
#include <sys/types.h>

/* Zero when idle. Only the reader owns the watch and the child. */
struct reader {
	pid_t pid;
	int socket;
};

/* Run work in a child and watch its socket until a reply or cancellation. */
bool reader_start(struct reader *reader, const char *path, void (*work)(const char *, int),
	void (*ready)(void));
/* In the child, a sealable memfd holding the whole payload, or -1. */
static inline int reader_memory(const char *name, const void *data, size_t size) {
	return memory_copy(name, data, size, MFD_ALLOW_SEALING);
}
/* In the child: sends the answer (`size` bytes) and the descriptor if >= 0, and exits. */
void reader_reply(int socket, const void *data, size_t size, int fd) __attribute__((noreturn));
/* In the viewer, when the socket can be read: 1 with the answer, and the
 * descriptor (or -1) in `*fd`; 0 if there is nothing yet; -1 if the child
 * went without answering. Either way but 0 the child is done with and its
 * socket closed. */
int reader_receive(struct reader *reader, void *data, size_t size, int *fd);
/* Geometry replies start with this status and carry one descriptor on success. */
struct reader_status {
	int ok;
	char error[160];
};
int reader_geometry(struct reader *reader, void *reply, size_t size, int *fd,
	const char *kind, char *error, size_t length);
/* In the viewer: the memfd a child handed over, mapped read-only, of `a * b * c`
 * bytes (all of them, at most `limit`). MAP_FAILED, with `*bytes` unset, if
 * that does not fit in a size, is more than `limit` or more than the memfd
 * holds, or if the descriptor is not a memfd that allows sealing. The memfd
 * is sealed against shrinking and growing, so that a child cannot cut it
 * short under the viewer's feet (a SIGBUS); what is in it, it can still
 * change, so it must be read as pixels and numbers, never as structure. */
void *reader_map(int fd, size_t *bytes, size_t limit, size_t a, size_t b, size_t c);
/* Ends a child that has not answered. */
void reader_cancel(struct reader *reader);

#endif

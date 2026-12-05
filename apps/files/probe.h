/*
 * Questions to the filesystem that may never be answered: a drive whose server
 * has gone keeps whoever asks it waiting. Each is asked by a process of its
 * own, whose answer comes through a pipe the window watches, so that nothing
 * waits and nothing wakes meanwhile.
 */
#ifndef TW_FILES_PROBE_H
#define TW_FILES_PROBE_H

#include <stdbool.h>
#include <stddef.h>

enum { probe_room = 256 };

struct probe {
	int fd;                  /* the answer comes here; -1: nothing is being asked */
	size_t used;             /* of answer; what is past probe_room is dropped */
	char answer[probe_room];
};

#define PROBE_INIT {.fd = -1}

/*
 * Runs `work` in a process that sees this one's memory as it is now and holds
 * nothing of it but `answer`, to write to. `ready` is called when something
 * has come, and calls probe_read(). A question still open is forgotten. False
 * if it cannot be asked.
 */
bool probe_ask(struct probe *probe, void (*work)(int answer), void (*ready)(void));
/* True once the answer is whole, in probe->answer: the question is closed. */
bool probe_read(struct probe *probe);
/* Forgets the question: whoever is still on it ends when it tries to answer. */
void probe_forget(struct probe *probe);

#endif

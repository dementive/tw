/*
 * What is done to files: copying, moving, trashing, deleting, linking,
 * making, restoring. A job is a list of steps run one after another in a
 * child process of its own, so that nothing a big copy does can stop the
 * window, and no thread is needed. The child tells the window what it has
 * done and asks when a name is taken; the window answers and may cancel.
 *
 * What each step did is told back as it is done, and the steps that undo
 * them are made from that: a copy is undone by trashing what it made, never
 * by deleting, so Ctrl+Z cannot lose anything.
 */
#ifndef TW_FILES_OPS_H
#define TW_FILES_OPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum step_kind {
	STEP_COPY,    /* a to b */
	STEP_MOVE,    /* a to b; a rename, or a copy and a delete across filesystems */
	STEP_TRASH,   /* a */
	STEP_DELETE,  /* a, for good */
	STEP_LINK,    /* a symbolic link at b, to a */
	STEP_MKDIR,   /* a */
	STEP_CREATE,  /* an empty file, a */
	STEP_RMDIR,   /* a, only if empty */
	STEP_RESTORE, /* from the trash c, the entry named b, to its place a */
	STEP_EMPTY,   /* the trash */
	STEP_PURGE,   /* the entry named b of the trash c, for good */
};

struct step {
	enum step_kind kind;
	char *a, *b, *c;
};

/* What a conflict can be answered with. */
enum answer {
	ANSWER_REPLACE,
	ANSWER_REPLACE_ALL,
	ANSWER_SKIP,
	ANSWER_SKIP_ALL,
	ANSWER_KEEP_BOTH,
	ANSWER_CANCEL,
};

/* What the window is told, from the job's pipe handler. */
struct job_events {
	/* How far it has got: bytes done of the total (0 if not known) and
	 * what is being worked on. */
	void (*progress)(long long done, long long total, const char *what);
	/* `target` is taken. The job waits for job_answer(). */
	void (*conflict)(const char *source, const char *target, bool folder);
	/* A step failed; the job goes on with the next. */
	void (*error)(const char *what, const char *why);
	/* The job started with `owner` is over. `done` are the steps as done and
	 * `undo` those that undo them (in the order to run them); both are the
	 * callee's to free with steps_free(), and the owner is its again. */
	void (*finished)(void *owner, bool cancelled, struct step *done, size_t done_count,
		struct step *undo, size_t undo_count);
	/* A job that is not going to run: the owner is the callee's again. May be
	 * NULL where there is nothing to let go of. */
	void (*dropped)(void *owner);
	/* The pipe of the job running, for the window to watch and call
	 * job_ready() when it can be read: `on` as it is made, off before it is
	 * closed, since the next thing opened may get its number. May be NULL. */
	void (*watch)(int fd, bool on);
};

void job_events_set(const struct job_events *events);
/* Starts the steps, which it takes over, or queues them behind the one
 * running; `owner` is whatever the caller knows the job by. False if no
 * process can be made or too many wait: the owner is then the caller's still. */
bool job_start(struct step *steps, size_t count, void *owner);
/* True while a job runs or waits. */
bool job_busy(void);
/* The owner of the job running, or NULL, and how many wait behind it. */
void *job_owner(void);
size_t job_waiting(void);
/* The pipe of the job running (job_events.watch), or -1. */
int job_fd(void);
void job_ready(void);
void job_answer(enum answer answer);
/* Ends the job running; those waiting go on. */
void job_cancel(void);
/* Ends the job running and drops those waiting, for one about to leave: their
 * owners are handed to `dropped` at once. */
void job_cancel_all(void);

/* A step with its strings copied (NULL ones stay NULL). */
struct step step_make(enum step_kind kind, const char *a, const char *b, const char *c);
void steps_free(struct step *steps, size_t count);

/* A name in `folder` that is not taken, for `name`: "name (copy 1).ext", or,
 * with `link`, "link to name". In a new string. */
char *name_unique(const char *folder, const char *name, bool link);

#endif

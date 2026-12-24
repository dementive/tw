#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "plan.h"
#include "proc.h"
#include "say.h"
#include "sound.h"

enum {
	ring = 2 * sound_rate,     /* what is not handed over yet, two seconds */
	slack = sound_rate / 10,   /* further off the clock than this is a gap */
	patience = sound_rate / 2, /* a stream this far behind has nothing to say */
	each = sound_channels * (int)sizeof(int16_t),
};

struct stream {
	pid_t pid;
	int fd; /* -1: none */
	bool begun;
	int64_t have; /* how far its samples go, from the start */
};

static struct stream streams[sound_streams] = {{.fd = -1}, {.fd = -1}};
static int32_t mix[ring][sound_channels];
static int64_t start = -1; /* microseconds; -1: not yet */
static int64_t taken;      /* samples handed over */

static int64_t now_us(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

static int64_t sample_at(int64_t time) {
	return (time - start) * sound_rate / 1000000;
}

static void stream_open(struct stream *stream, const char *properties) {
	int pipes[2];
	if (pipe2(pipes, O_CLOEXEC) != 0) {
		return;
	}
	pid_t parent = getpid();
	stream->pid = fork();
	if (stream->pid == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		if (getppid() != parent) {
			_exit(0);
		}
		signal(SIGPIPE, SIG_DFL);
		signal(SIGXFSZ, SIG_DFL);
		int null = open("/dev/null", O_RDWR | O_CLOEXEC);
		dup2(null, STDIN_FILENO);
		dup2(null, STDERR_FILENO);
		dup2(pipes[1], STDOUT_FILENO);
		execlp("pw-record", "pw-record", "--raw", "--format=s16", "--rate=48000",
			"--channels=2", "--latency=20ms", "-P", properties, "-", (char *)NULL);
		_exit(127);
	}
	close(pipes[1]);
	if (stream->pid < 0 || fcntl(pipes[0], F_SETFL, O_NONBLOCK) != 0) {
		close(pipes[0]);
		return;
	}
	stream->fd = pipes[0];
}

static void stream_close(struct stream *stream) {
	if (stream->fd >= 0) {
		close(stream->fd);
		stream->fd = -1;
	}
	if (stream->pid > 0) {
		kill(stream->pid, SIGKILL); /* it has nothing to put away */
		while (waitpid(stream->pid, NULL, 0) < 0 && errno == EINTR) {
		}
		stream->pid = 0;
	}
}

bool sound_open(bool microphone) {
	if (!proc_found("pw-record")) {
		return false;
	}
	/* The speakers' own, whichever they are at the time. */
	stream_open(&streams[0], "{ stream.capture.sink = true node.name = tw-clip }");
	if (microphone) {
		stream_open(&streams[1], "{ node.name = tw-clip-microphone }");
	}
	return streams[0].fd >= 0 || streams[1].fd >= 0;
}

size_t sound_poll(struct pollfd *fds) {
	size_t count = 0;
	for (size_t i = 0; i < sound_streams; i++) {
		if (streams[i].fd >= 0) {
			fds[count++] = (struct pollfd){.fd = streams[i].fd, .events = POLLIN};
		}
	}
	return count;
}

/* Adds samples to the mix, those that are to be there still. */
static void stream_mix(struct stream *stream, const int16_t *samples, int64_t count, int64_t at) {
	for (int64_t i = 0; i < count; i++) {
		int64_t to = at + i;
		if (to >= taken && to < taken + ring) {
			for (int c = 0; c < sound_channels; c++) {
				mix[to % ring][c] += samples[i * sound_channels + c];
			}
		}
	}
	stream->have = at + count;
}

static void stream_read(struct stream *stream) {
	/* All that waits, so that the end of it is now. */
	static unsigned char bytes[1 << 17];
	size_t used = 0;
	bool ended = false;
	while (used < sizeof(bytes)) {
		ssize_t got = read(stream->fd, bytes + used, sizeof(bytes) - used);
		if (got > 0) {
			used += (size_t)got;
		} else if (got == 0 || (errno != EINTR && errno != EAGAIN)) {
			ended = true;
			break;
		} else if (errno == EAGAIN) {
			break;
		}
	}
	/* PipeWire writes whole buffers; half a sample is the last of a writer
	 * that was cut off. */
	int64_t count = (int64_t)used / each;
	if (start >= 0 && count > 0) {
		int64_t at = sample_at(now_us()) - count;
		int64_t to = plan_sound(at, stream->have, stream->begun ? slack : 0);
		if (stream->begun && to != stream->have) {
			say("sound: %lld samples off, put right", (long long)(at - stream->have));
			/* What is in the mix already is not heard twice. */
			int64_t past = stream->have - to;
			if (past >= count) {
				count = 0;
				to = stream->have;
			} else if (past > 0) {
				count -= past;
				to = stream->have;
				memmove(bytes, bytes + past * each, (size_t)(count * each));
			}
		}
		stream->begun = true;
		if (count > 0) {
			stream_mix(stream, (const int16_t *)(const void *)bytes, count, to);
		}
	}
	if (ended) {
		say("sound: a stream has ended");
		stream_close(stream);
	}
}

void sound_read(void) {
	for (size_t i = 0; i < sound_streams; i++) {
		if (streams[i].fd >= 0) {
			stream_read(&streams[i]);
		}
	}
}

void sound_start(int64_t time) {
	sound_read(); /* and dropped */
	start = time;
	taken = 0;
}

void sound_take(int64_t now, bool last,
		void (*take)(const int16_t *samples, size_t count, void *data), void *data) {
	int64_t end = sample_at(now), until = end;
	for (size_t i = 0; i < sound_streams && !last; i++) {
		if (streams[i].fd >= 0 && streams[i].have < until) {
			until = streams[i].have;
		}
	}
	/* A stream that says nothing does not hold up the rest. */
	if (until < end - patience) {
		until = end - patience;
	}
	while (taken < until) {
		int16_t block[1024][sound_channels];
		size_t count = 0;
		for (; count < 1024 && taken < until; count++, taken++) {
			int32_t *from = mix[taken % ring];
			for (int c = 0; c < sound_channels; c++) {
				block[count][c] = (int16_t)(from[c] > INT16_MAX ? INT16_MAX :
					from[c] < INT16_MIN ? INT16_MIN : from[c]);
				from[c] = 0;
			}
		}
		take(&block[0][0], count, data);
	}
}

void sound_close(void) {
	for (size_t i = 0; i < sound_streams; i++) {
		stream_close(&streams[i]);
	}
}

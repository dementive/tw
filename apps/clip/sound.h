/*
 * What the speakers play, and the microphone if asked for, as one stream of
 * samples in step with the clock. PipeWire's own recorder (pw-record) is run
 * for each and writes to a pipe: tw-clip links no sound library, and records
 * without sound where there is none.
 */
#ifndef TW_CLIP_SOUND_H
#define TW_CLIP_SOUND_H

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
	sound_rate = 48000,
	sound_channels = 2,
	sound_streams = 2,
};

/* Starts recording. False if nothing will be heard. */
bool sound_open(bool microphone);
/* What to wait on, `sound_streams` of them at most; returns how many. */
size_t sound_poll(struct pollfd *fds);
/* Reads what has come. */
void sound_read(void);
/* The recording begins now, at this time (CLOCK_MONOTONIC, microseconds):
 * what was heard before is dropped. */
void sound_start(int64_t time);
/* Hands over what is complete, in order and without a gap; `last`, all there
 * is up to `now`, with silence where nothing came. */
void sound_take(int64_t now, bool last,
	void (*take)(const int16_t *samples, size_t count, void *data), void *data);
void sound_close(void);

#endif

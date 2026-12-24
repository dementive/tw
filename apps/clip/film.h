/*
 * The video: pictures and sound into an MP4 file that every program plays,
 * H.264 and AAC. Made by the graphics card the pictures are on where it can,
 * with none of them going through main memory, else by the processor (x264).
 *
 * The file is whole at any moment, up to the last second or two, whatever
 * becomes of this program or the machine: it is written in fragments, each on
 * the disk before the next is due, and made an ordinary file at the end.
 */
#ifndef TW_CLIP_FILM_H
#define TW_CLIP_FILM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "plan.h"

enum { film_fragment_us = 2000000 };

/* A picture as the compositor made it. Times are microseconds. */
struct film_picture {
	int width, height;
	struct plan_box part; /* what of it goes into the video */
	uint32_t format;      /* DRM_FORMAT_... */
	int white;            /* of a screen in HDR (PQ, BT.2020), how bright it shows
	                       * white, in cd/m2; 0: of an ordinary one */
	uint32_t stride, offset;
	const void *pixels; /* in shared memory; NULL: in the card's */
	int fd;             /* in the card's: the dmabuf */
	uint64_t modifier;
	/* Called once the picture is no longer read. */
	void (*done)(void *data);
	void *data;
};

/* True if the card this device (/dev/dri/renderD...) is on is worth trying. */
bool film_card(const char *device);
/* Begins the file, for a video of this size. `device` NULL: the processor does
 * it, and pictures are to be in shared memory. The file must be there, and
 * empty. False: film_error(). */
bool film_open(const char *path, const char *device, int width, int height, bool sound);
/* Readies the card for pictures like this one, which is not recorded: its
 * programs take up to a second to build. */
bool film_warm(const struct film_picture *picture);
/* The next picture, shown from `time` on. The first begins the video. `again`:
 * it is the last one, which costs next to nothing; to be given every
 * `film_fragment_us` while nothing new comes, so that the file is still whole
 * up to then. */
bool film_picture(const struct film_picture *picture, int64_t time, bool again);
/* The sound that follows what was given before. */
bool film_sound(const int16_t *samples, size_t count);
/* The drive is nearly full. */
bool film_crowded(int least_mb);
/* Finishes the file. After an error what is there is left as it is: a video up
 * to its last whole fragment. */
bool film_close(int64_t end);
const char *film_error(void);
/* How much of the file is whole, however this program ends, is kept there; -1
 * once its end is being written, after which it is not to be cut. */
void film_tell(int64_t *whole);

#endif

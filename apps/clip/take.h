/*
 * The pictures of a screen or a window as they change, through
 * ext-image-copy-capture: into the graphics card's memory, or into shared
 * memory for the processor. One is asked for at a time, and comes when there
 * is something new to see; until then nothing runs.
 */
#ifndef TW_CLIP_TAKE_H
#define TW_CLIP_TAKE_H

#include <stdbool.h>
#include <stdint.h>

#include "film.h"

struct wl_output;
struct wl_registry;

struct take_app {
	/* A picture came, made at this time (CLOCK_MONOTONIC, microseconds). It
	 * stays as it is until the next one has come and it is released. */
	void (*picture)(const struct film_picture *picture, int64_t time);
	/* No more will come: the window or the screen has gone. */
	void (*stopped)(void);
};

/* To be called with every global. True if it was one of these. */
bool take_global(struct wl_registry *registry, uint32_t name, const char *interface,
	uint32_t version);
bool take_globals(void);
/* Begins with a screen, the pointer in the picture, or with the window that
 * the list recorders use calls `identifier`. False if there is none. Nothing is
 * taken yet, but take_known() soon says true. `white`: bright_screen()'s. */
bool take_screen(const struct take_app *app, struct wl_output *output, int white);
bool take_window(const struct take_app *app, const char *identifier);
/* The window recorded has closed; else, if its pictures stopped, it is there
 * and tw draws in another way now (HDR on or off, a card that was reset). */
bool take_closed(void);
/* The size of the pictures is known. */
bool take_known(int *width, int *height);
/* The card's device its pictures can be in the memory of, or NULL. */
const char *take_device(void);
/* From now on, in the card's memory or in shared memory; `linear`: laid out in
 * the plainest way, for an encoder that knows no other. False if it cannot be. */
bool take_into(bool card, bool linear);
/* Asks for the next picture. */
void take_next(void);
/* One is asked for and has not come. */
bool take_waiting(void);
/* The last picture that came, to be read once more, or NULL. */
const struct film_picture *take_latest(void);
/* Memory such as the pictures will be in, with nothing in it yet. */
bool take_blank(struct film_picture *picture);
void take_end(void);

#endif

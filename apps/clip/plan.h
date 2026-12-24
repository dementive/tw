/*
 * What tw-clip decides: the size of the video, where a picture goes in it,
 * when the next is taken and where sound goes in time. No Wayland, no
 * encoder; unit tested.
 */
#ifndef TW_CLIP_PLAN_H
#define TW_CLIP_PLAN_H

#include <stdbool.h>
#include <stdint.h>

struct plan_box {
	int x, y, width, height;
};

/* The size of the video of something this large: even, as H.264's colours
 * want it, and no more than an encoder takes (4096 either way), in the same
 * shape. */
void plan_size(int width, int height, int *video_width, int *video_height);
/* Where a picture goes in a video that is not its size: as large as fits, in
 * its own shape, in the middle, on even pixels. */
struct plan_box plan_fit(int width, int height, int video_width, int video_height);
/* The part of `box` inside a screen; 0 wide if none is. */
struct plan_box plan_clip(struct plan_box box, int width, int height);

/* Pictures are due every `interval` (any unit), and taken when the screen
 * next changes after that. Given when the last was due and when it came, when
 * the next is due: the average is the interval, whatever the screen's rate,
 * and a screen that stood still is not made up for. */
int64_t plan_due(int64_t due, int64_t came, int64_t interval);

/* Where sound that began at sample `at` goes in a track that has `have`: right
 * after, unless it is further off than `slack`; then a gap is left, or what is
 * already past is passed over, and it goes where it belongs. */
int64_t plan_sound(int64_t at, int64_t have, int64_t slack);

/* The corner of a screen for a mark `size` large that is not in `taken`: 0 top
 * right, 1 top left, 2 bottom right, 3 bottom left, -1 if it is in all. */
int plan_corner(struct plan_box taken, int width, int height, int size);

/* What `tw-shot choose` says was chosen. */
struct plan_choice {
	bool window;
	uint32_t id; /* the window's, in tw_windows_v1 */
	char output[64];
	struct plan_box box; /* in the output's pixels */
};
/* False if the line is not one. */
bool plan_choice(const char *line, struct plan_choice *choice);

#endif

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "plan.h"

enum { video_most = 4096 };

static int even(int64_t length) {
	return length < 2 ? 2 : (int)(length / 2 * 2);
}

void plan_size(int width, int height, int *video_width, int *video_height) {
	int longest = width > height ? width : height;
	int64_t most = longest > video_most ? video_most : longest;
	*video_width = even(width * most / longest);
	*video_height = even(height * most / longest);
}

struct plan_box plan_fit(int width, int height, int video_width, int video_height) {
	struct plan_box box = {0, 0, video_width, video_height};
	int whole_width, whole_height;
	plan_size(width, height, &whole_width, &whole_height);
	if (whole_width == video_width && whole_height == video_height) {
		return box; /* what an odd pixel loses is no reason for an edge */
	}
	if ((int64_t)width * video_height > (int64_t)height * video_width) {
		box.height = even((int64_t)video_width * height / width);
	} else {
		box.width = even((int64_t)video_height * width / height);
	}
	box.x = (video_width - box.width) / 4 * 2;
	box.y = (video_height - box.height) / 4 * 2;
	return box;
}

struct plan_box plan_clip(struct plan_box box, int width, int height) {
	int64_t right = (int64_t)box.x + box.width, bottom = (int64_t)box.y + box.height;
	int x = box.x > 0 ? box.x : 0, y = box.y > 0 ? box.y : 0;
	right = right < width ? right : width;
	bottom = bottom < height ? bottom : height;
	if (right <= x || bottom <= y) {
		return (struct plan_box){0};
	}
	return (struct plan_box){x, y, (int)(right - x), (int)(bottom - y)};
}

int64_t plan_due(int64_t due, int64_t came, int64_t interval) {
	return came - due > interval / 2 ? came + interval : due + interval;
}

int64_t plan_sound(int64_t at, int64_t have, int64_t slack) {
	int64_t off = at - have;
	return off > slack || off < -slack ? at : have;
}

int plan_corner(struct plan_box taken, int width, int height, int size) {
	for (int corner = 0; corner < 4; corner++) {
		struct plan_box mark = {corner % 2 == 0 ? width - size : 0,
			corner < 2 ? 0 : height - size, size, size};
		if (mark.x >= taken.x + taken.width || taken.x >= mark.x + size ||
				mark.y >= taken.y + taken.height || taken.y >= mark.y + size) {
			return corner;
		}
	}
	return -1;
}

bool plan_choice(const char *line, struct plan_choice *choice) {
	*choice = (struct plan_choice){0};
	struct plan_box *box = &choice->box;
	int end = 0;
	if (sscanf(line, "window %" SCNu32 " %63s %d %d %d %d%n", &choice->id, choice->output,
			&box->x, &box->y, &box->width, &box->height, &end) == 6 && end > 0) {
		choice->window = true;
	} else if (sscanf(line, "region %63s %d %d %d %d%n", choice->output, &box->x, &box->y,
			&box->width, &box->height, &end) != 5 || end == 0) {
		return false;
	}
	return line[end + (int)strspn(line + end, "\r\n")] == '\0' && box->width > 0 && box->height > 0;
}

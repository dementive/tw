#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "choice.h"

#define WIDTH_(n) #n
#define WIDTH(n) WIDTH_(n)
#define OUTPUT "%" WIDTH(OUTPUT_NAME_MAX) "s"

int choice_format(char line[choice_line_max], uint32_t id, const char *output, struct plan_box box) {
	if (*output == '\0' || strlen(output) > OUTPUT_NAME_MAX || strpbrk(output, " \t\r\n") != NULL) {
		return -1;
	}
	int start = id != 0 ? snprintf(line, choice_line_max, "window %" PRIu32 " ", id) :
		snprintf(line, choice_line_max, "region ");
	if (start < 0 || start >= choice_line_max) {
		return -1;
	}
	return snprintf(line + start, choice_line_max - (size_t)start, "%s %d %d %d %d\n", output,
		box.x, box.y, box.width, box.height);
}

bool plan_choice(const char *line, struct plan_choice *choice) {
	*choice = (struct plan_choice){0};
	struct plan_box *box = &choice->box;
	int end = 0;
	if (sscanf(line, "window %" SCNu32 " " OUTPUT " %d %d %d %d%n", &choice->id, choice->output,
			&box->x, &box->y, &box->width, &box->height, &end) == 6 && end > 0) {
		choice->window = true;
	} else if (sscanf(line, "region " OUTPUT " %d %d %d %d%n", choice->output, &box->x, &box->y,
			&box->width, &box->height, &end) != 5 || end == 0) {
		return false;
	}
	return line[end + (int)strspn(line + end, "\r\n")] == '\0' && box->width > 0 && box->height > 0;
}

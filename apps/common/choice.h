#ifndef TW_CAPTURE_CHOICE_H
#define TW_CAPTURE_CHOICE_H

#include <stdbool.h>
#include <stdint.h>

#define OUTPUT_NAME_MAX 63
enum { choice_line_max = OUTPUT_NAME_MAX + 96 };

struct plan_box {
	int x, y, width, height;
};

/* What `tw-shot choose` says was chosen. */
struct plan_choice {
	bool window;
	uint32_t id; /* the window's, in tw_windows_v1 */
	char output[OUTPUT_NAME_MAX + 1];
	struct plan_box box; /* in the output's pixels */
};
/* False if the line is not one. */
bool plan_choice(const char *line, struct plan_choice *choice);

int choice_format(char line[choice_line_max], uint32_t id, const char *output, struct plan_box box);

#endif

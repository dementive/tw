#ifndef TW_AGENT_PROCESS_H
#define TW_AGENT_PROCESS_H

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* Firefox needs the parent, terminal watches the foreground group. */
struct process_ids {
	long parent, group, front;
};

static inline bool process_ids(long pid, struct process_ids *ids) {
	char path[64], line[1024];
	snprintf(path, sizeof(path), "/proc/%ld/stat", pid);
	FILE *stream = fopen(path, "re");
	if (stream == NULL) {
		return false;
	}
	size_t length = fread(line, 1, sizeof(line) - 1, stream);
	fclose(stream);
	line[length] = '\0';
	/* The name in parentheses may itself contain ')' or a newline. */
	const char *after = strrchr(line, ')');
	return after != NULL && sscanf(after + 1, " %*c %ld %ld %*d %*d %ld",
		&ids->parent, &ids->group, &ids->front) == 3;
}

#endif

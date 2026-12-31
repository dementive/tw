/*
 * A command line taken apart as a shell would, as far as rules.c has to know it:
 * which programs it starts, with what words, and what is handed from one to the
 * next. Nothing is run or looked up, and what only a shell knows (variables, names
 * with "*") stays as it is written. Pure; tests/agent_rules_test.c.
 */
#ifndef TW_AGENT_SHELL_H
#define TW_AGENT_SHELL_H

#include <stdbool.h>
#include <stddef.h>

#include "../common/json.h"

struct command {
	char **words;      /* without their quotes; the first is the program, or what stands before it */
	size_t count;
	char *input;       /* the file behind "<", or NULL */
	char *output;      /* the last one behind ">" */
	bool text;         /* what it takes is written out in the command: "<<" */
	bool feeds;        /* what it says goes to another one: "|", "$( )" */
	bool fed;          /* another one's goes to this one */
	unsigned program;  /* rules.c resolves wrappers once after parsing, at most count */
};

struct commands {
	struct command *list;
	size_t count, room;
};

/* The line that is being written in a terminal: what stood there before is part of a command. Only what is written
 * with the keys here is known; what a shell fills in itself, by Tab or out of its history, is not. */
struct shell_line {
	struct text text, cut;
	size_t at; /* the cursor */
};

void shell_line_write(struct shell_line *line, const char *text);
/* A key by the name that key_told() gives it. True if the line is run by it. */
bool shell_line_key(struct shell_line *line, const char *name);
/* It was run: another begins, unless it goes on. */
void shell_line_run(struct shell_line *line);
void shell_line_clear(struct shell_line *line);

void shell_read(const char *line, struct commands *out);
void shell_free(struct commands *commands);

#endif

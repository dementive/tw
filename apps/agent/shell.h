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

struct command {
	char **words;      /* without their quotes; the first is the program, or what stands before it */
	size_t count;
	char *input;       /* the file behind "<", or NULL */
	char *output;      /* the last one behind ">" */
	bool text;         /* what it takes is written out in the command: "<<" */
	bool feeds;        /* what it says goes to another one: "|", "$( )" */
	bool fed;          /* another one's goes to this one */
};

struct commands {
	struct command *list;
	size_t count, room;
};

void shell_read(const char *line, struct commands *out);
void shell_free(struct commands *commands);

#endif

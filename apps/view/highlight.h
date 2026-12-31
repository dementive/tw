/*
 * Syntax highlighting without a grammar library: a table of languages, each
 * a few keyword lists and the ways a comment or a string begins, and one
 * tokenizer that goes a line at a time and carries what is open (a block
 * comment, a triple-quoted string) from one line to the next as a small
 * state number. Enough to read code by, not to parse it. No Wayland and no
 * drawing: tests/view_test.c runs it alone.
 */
#ifndef TW_VIEW_HIGHLIGHT_H
#define TW_VIEW_HIGHLIGHT_H

#include <stddef.h>
#include <stdint.h>

/* What a byte of a line is, for colouring. */
enum token_class {
	C_NORMAL,
	C_KEYWORD,
	C_TYPE,
	C_STRING,
	C_COMMENT,
	C_NUMBER,
	C_PREPROC,
	C_FUNCTION,
	C_CONSTANT,
	C_KEY,
	C_HEADING,
	C_ADDED,
	C_REMOVED,
	C_EMPHASIS,
	C_OPERATOR,
	C_CLASS_COUNT,
};

struct lang;

/* The language of a file, by its name and, failing that, its first line (a
 * "#!" line); NULL for plain text. `head` is the start of the file. */
const struct lang *lang_find(const char *name, const char *head, size_t head_length);
const char *lang_name(const struct lang *lang);
/*
 * Tokenizes one line (without its line break) that begins in `state`, and
 * returns the state the next line begins in (0 at the start of a file).
 * `classes`, if not NULL, gets a token_class for each of the `length` bytes.
 */
uint8_t lang_line(const struct lang *lang, uint8_t state, const char *line, size_t length,
	uint8_t *classes);

/* Heading marker after indentation, followed by whitespace or end of line. */
static inline size_t heading_level(const char *s, size_t n) {
	size_t i = 0;
	while (i < n && i < 7 && s[i] == '#') {
		i++;
	}
	return i <= 6 && (i == n || s[i] == ' ' || s[i] == '\t') ? i : 0;
}

#endif

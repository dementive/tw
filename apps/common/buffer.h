/*
 * A text being edited: the bytes in a gap buffer (cheap where the caret is),
 * an index of where each line starts, an undo history, and whether it differs
 * from what was last saved. UTF-8 throughout: positions are byte offsets and
 * the moving functions step over whole characters. A file whose lines all end
 * in CR LF is held with LF alone and written back as it was; in one with a mix
 * the CRs stay, and each CR LF is one break. No Wayland and no
 * drawing: the viewer's editor is the first user, a text editor of its own
 * would be the next, and tests/buffer_test.c runs it alone.
 */
#ifndef TW_BUFFER_H
#define TW_BUFFER_H

#include <stdbool.h>
#include <stddef.h>

struct buffer;

struct buffer *buffer_new(void);
void buffer_free(struct buffer *buffer);

/* Replaces everything with `data` and forgets the history. False (the buffer is
 * then empty) for text with a NUL or that is not UTF-8: that is not for editing
 * as text. */
bool buffer_load(struct buffer *buffer, const char *data, size_t length);

size_t buffer_length(const struct buffer *buffer);
/* The lines: one more than the line breaks, so the empty one after a final
 * break is there. */
size_t buffer_lines(const struct buffer *buffer);
size_t buffer_line_start(const struct buffer *buffer, size_t line);
/* Where the line's text ends: before its break, LF or CR LF. */
size_t buffer_line_end(const struct buffer *buffer, size_t line);
/* The line an offset is in (the end of text is in the last). */
size_t buffer_line_of(const struct buffer *buffer, size_t offset);
/* The text of a line, without its break, in one piece. Good until the next
 * change or call: it may move the gap, so the buffer is not const. */
const char *buffer_line(struct buffer *buffer, size_t line, size_t *length);

/* The byte at an offset, or 0 past the end. */
char buffer_at(const struct buffer *buffer, size_t offset);
/* Copies up to `length` bytes from `offset`; returns how many. */
size_t buffer_copy(const struct buffer *buffer, size_t offset, size_t length, char *out);
/* The same in a new NUL-ended string. */
char *buffer_text(const struct buffer *buffer, size_t offset, size_t length);

/* --- Changing -------------------------------------------------------------------------- */

/* Takes out `remove` bytes at `position` and puts `text` there; returns where the
 * caret goes after it. The history records it: typing a character after
 * another, and Backspace or Delete after another, are one step until
 * buffer_break(). False (nothing done) for a range that is not in the text or
 * that cuts a character in two. */
bool buffer_replace(struct buffer *buffer, size_t position, size_t remove, const char *text, size_t length,
	size_t *caret);
/* The next change starts a new step of the history (the caret moved, a word ended). */
void buffer_break(struct buffer *buffer);
/* What is changed between begin and end is one step: Replace All, a block indented. */
void buffer_group_begin(struct buffer *buffer);
void buffer_group_end(struct buffer *buffer);

bool buffer_can_undo(const struct buffer *buffer);
bool buffer_can_redo(const struct buffer *buffer);
/* Each says where the caret goes; false if there was nothing to do. */
bool buffer_undo(struct buffer *buffer, size_t *caret);
bool buffer_redo(struct buffer *buffer, size_t *caret);

/* A number that is different after every change to the text (a change, an undo, a redo), for knowing that
 * something kept from it is out of date. */
unsigned long buffer_revision(const struct buffer *buffer);
/* Is the text other than when it was loaded or last saved? */
bool buffer_modified(const struct buffer *buffer);
void buffer_saved(struct buffer *buffer);

/* Did the file end its lines with CR LF? */
bool buffer_crlf(const struct buffer *buffer);
/* Writes the text as the file had it (CR LF if it did) to `fd`; false on an error. */
bool buffer_write(const struct buffer *buffer, int fd);

/* --- Finding ---------------------------------------------------------------------------- */

/* The first place `needle` is at or after `from` (forward), or the last that begins
 * before `from` (backward); `fold` ignores the case of ASCII letters. False if there is
 * none. It does not go round: the caller tries again from the other end. */
bool buffer_find(const struct buffer *buffer, const char *needle, size_t from, bool backward, bool fold, size_t *at);

/* --- Moving ----------------------------------------------------------------------------- */

size_t buffer_prev_char(const struct buffer *buffer, size_t offset);
size_t buffer_next_char(const struct buffer *buffer, size_t offset);
/* To the start of the word before, the end of the word after: a run of letters
 * and digits, or of other marks, with spaces (and one line break) skipped. */
size_t buffer_prev_word(const struct buffer *buffer, size_t offset);
size_t buffer_next_word(const struct buffer *buffer, size_t offset);
/* The word an offset is in or at the end of, for a double click. */
void buffer_word_at(const struct buffer *buffer, size_t offset, size_t *start, size_t *end);

#endif

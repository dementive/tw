/*
 * apps/common/buffer.c alone: the text, its lines, undo and redo, the modified
 * state, line endings, and a long run of random edits checked against a plain
 * string kept beside it.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "buffer.h"

static int failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

static bool is(struct buffer *buffer, const char *expected) {
	char *text = buffer_text(buffer, 0, buffer_length(buffer));
	bool same = text != NULL && strcmp(text, expected) == 0 && buffer_length(buffer) == strlen(expected);
	if (!same) {
		fprintf(stderr, "  buffer has \"%s\", wanted \"%s\"\n", text != NULL ? text : "(null)", expected);
	}
	free(text);
	return same;
}

static void typing(struct buffer *buffer, size_t at, const char *text) {
	size_t caret;
	for (; *text != '\0'; text++, at++) {
		buffer_replace(buffer, at, 0, text, 1, &caret);
	}
}

static void lines_and_text(void) {
	struct buffer *buffer = buffer_new();
	CHECK(buffer_lines(buffer) == 1 && buffer_length(buffer) == 0 && !buffer_modified(buffer));
	CHECK(buffer_load(buffer, "one\ntwo\n\nfour", 13));
	CHECK(buffer_lines(buffer) == 4);
	CHECK(buffer_line_start(buffer, 1) == 4 && buffer_line_end(buffer, 1) == 7);
	CHECK(buffer_line_start(buffer, 2) == 8 && buffer_line_end(buffer, 2) == 8);
	CHECK(buffer_line_of(buffer, 0) == 0 && buffer_line_of(buffer, 3) == 0 && buffer_line_of(buffer, 4) == 1 &&
		buffer_line_of(buffer, 13) == 3);
	size_t length;
	const char *line = buffer_line(buffer, 3, &length);
	CHECK(length == 4 && memcmp(line, "four", 4) == 0);
	/* A final break has an empty line after it. */
	CHECK(buffer_load(buffer, "a\n", 2) && buffer_lines(buffer) == 2 && buffer_line_end(buffer, 1) == 2);
	/* A line is in one piece however the gap lies. */
	CHECK(buffer_load(buffer, "hello world\nsecond", 18));
	size_t caret;
	CHECK(buffer_replace(buffer, 5, 0, ",", 1, &caret) && caret == 6);
	line = buffer_line(buffer, 0, &length);
	CHECK(length == 12 && memcmp(line, "hello, world", 12) == 0);
	line = buffer_line(buffer, 1, &length);
	CHECK(length == 6 && memcmp(line, "second", 6) == 0);
	/* Text that is not for editing as text. */
	CHECK(!buffer_load(buffer, "a\0b", 3) && buffer_length(buffer) == 0);
	CHECK(!buffer_load(buffer, "\xff\xfe", 2));
	CHECK(!buffer_load(buffer, "\xc3", 1));              /* cut in the middle of a character */
	CHECK(!buffer_load(buffer, "\xed\xa0\x80", 3));      /* a surrogate */
	CHECK(buffer_load(buffer, "caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80", 14));
	/* A change must not cut a character in two. */
	CHECK(!buffer_replace(buffer, 4, 0, "x", 1, &caret));  /* between the bytes of é */
	CHECK(!buffer_replace(buffer, 0, 99, "", 0, &caret));
	CHECK(!buffer_replace(buffer, 0, 0, "\xc3", 1, &caret)); /* half a character in */
	buffer_free(buffer);
}

static void line_endings(void) {
	struct buffer *buffer = buffer_new();
	CHECK(buffer_load(buffer, "a\r\nb\r\nc", 7));
	CHECK(buffer_crlf(buffer) && is(buffer, "a\nb\nc") && buffer_lines(buffer) == 3);
	size_t caret;
	buffer_replace(buffer, 1, 0, "!", 1, &caret);
	/* An unnamed file: another run of this, or another user, cannot be in its way. */
	int fd = open("/tmp", O_RDWR | O_TMPFILE, 0600);
	CHECK(fd >= 0 && buffer_write(buffer, fd));
	char back[64] = "";
	lseek(fd, 0, SEEK_SET);
	ssize_t got = read(fd, back, sizeof(back) - 1);
	CHECK(got == 8 && memcmp(back, "a!\r\nb\r\nc", 8) == 0);   /* as the file had it, no final break kept missing */
	close(fd);
	/* A mix is kept as it is, the CRs being text. */
	CHECK(buffer_load(buffer, "a\r\nb\nc", 6) && !buffer_crlf(buffer) && buffer_length(buffer) == 6);
	/* Each CR LF in it is one break still: no place between the two. */
	CHECK(buffer_load(buffer, "one\r\ntwo\r\nthree\n", 16) && !buffer_crlf(buffer));
	CHECK(buffer_line_end(buffer, 0) == 3 && buffer_line_end(buffer, 1) == 8 && buffer_line_end(buffer, 2) == 15);
	CHECK(buffer_next_char(buffer, 3) == 5 && buffer_prev_char(buffer, 5) == 3);
	CHECK(buffer_next_word(buffer, 3) == 5 && buffer_prev_word(buffer, 5) == 3 && buffer_prev_word(buffer, 3) == 0);
	size_t from, to;
	buffer_word_at(buffer, 3, &from, &to); /* a double click past the end of the line */
	CHECK(from == 0 && to == 3);
	CHECK(buffer_load(buffer, "a \r\nb\n\r", 7));
	buffer_word_at(buffer, 2, &from, &to);
	CHECK(from == 1 && to == 2);
	/* A CR that ends the text breaks nothing: it is the last line's own. */
	CHECK(buffer_line_end(buffer, 2) == 7);
	CHECK(buffer_load(buffer, "plain\n", 6) && !buffer_crlf(buffer));
	buffer_free(buffer);
}

static void history(void) {
	struct buffer *buffer = buffer_new();
	buffer_load(buffer, "", 0);
	size_t caret;
	typing(buffer, 0, "hello");
	CHECK(is(buffer, "hello") && buffer_modified(buffer));
	typing(buffer, 5, " world");
	CHECK(is(buffer, "hello world"));
	/* Typing is steps of a word: undo takes " world" off, then "hello". */
	CHECK(buffer_undo(buffer, &caret) && is(buffer, "hello") && caret == 5);
	CHECK(buffer_undo(buffer, &caret) && is(buffer, "") && caret == 0);
	CHECK(!buffer_undo(buffer, &caret) && !buffer_can_undo(buffer) && !buffer_modified(buffer));
	CHECK(buffer_redo(buffer, &caret) && is(buffer, "hello") && caret == 5);
	CHECK(buffer_redo(buffer, &caret) && is(buffer, "hello world") && caret == 11);
	CHECK(!buffer_redo(buffer, &caret));
	/* A change after an undo ends the redo. */
	buffer_undo(buffer, &caret);
	buffer_break(buffer);
	buffer_replace(buffer, 5, 0, "!", 1, &caret);
	CHECK(!buffer_can_redo(buffer) && is(buffer, "hello!"));
	/* Backspace after backspace is one step, and puts the characters back together. */
	buffer_load(buffer, "abcdef", 6);
	buffer_replace(buffer, 5, 1, "", 0, &caret);
	buffer_replace(buffer, 4, 1, "", 0, &caret);
	buffer_replace(buffer, 3, 1, "", 0, &caret);
	CHECK(is(buffer, "abc"));
	CHECK(buffer_undo(buffer, &caret) && is(buffer, "abcdef") && !buffer_can_undo(buffer));
	/* Delete after delete likewise. */
	buffer_replace(buffer, 1, 1, "", 0, &caret);
	buffer_replace(buffer, 1, 1, "", 0, &caret);
	CHECK(is(buffer, "adef") && buffer_undo(buffer, &caret) && is(buffer, "abcdef"));
	/* A selection replaced is one step, and undo gives it back. */
	buffer_load(buffer, "one two three", 13);
	buffer_replace(buffer, 4, 3, "2", 1, &caret);
	CHECK(is(buffer, "one 2 three") && buffer_undo(buffer, &caret) && is(buffer, "one two three") && caret == 7);
	/* A group is one step. */
	buffer_group_begin(buffer);
	buffer_replace(buffer, 0, 3, "1", 1, &caret);
	buffer_replace(buffer, 2, 3, "2", 1, &caret);
	buffer_group_end(buffer);
	CHECK(is(buffer, "1 2 three"));
	CHECK(buffer_undo(buffer, &caret) && is(buffer, "one two three"));
	CHECK(buffer_redo(buffer, &caret) && is(buffer, "1 2 three"));
	/* Modified: back at the saved state is not modified; saving ends a step. */
	buffer_load(buffer, "x", 1);
	typing(buffer, 1, "yz");
	CHECK(buffer_modified(buffer));
	buffer_saved(buffer);
	CHECK(!buffer_modified(buffer));
	typing(buffer, 3, "w");
	CHECK(buffer_modified(buffer) && buffer_undo(buffer, &caret) && !buffer_modified(buffer) && is(buffer, "xyz"));
	buffer_undo(buffer, &caret);
	CHECK(buffer_modified(buffer) && buffer_redo(buffer, &caret) && !buffer_modified(buffer));
	/* A new change after undoing past the saved state can never be "not modified" again. */
	buffer_undo(buffer, &caret);
	buffer_break(buffer);
	buffer_replace(buffer, 0, 0, "q", 1, &caret);
	buffer_undo(buffer, &caret);
	CHECK(buffer_modified(buffer));
	/* The lines follow undo and redo. */
	buffer_load(buffer, "a\nb", 3);
	buffer_replace(buffer, 1, 0, "\n\n", 2, &caret);
	CHECK(buffer_lines(buffer) == 4 && buffer_line_start(buffer, 3) == 4);
	buffer_undo(buffer, &caret);
	CHECK(buffer_lines(buffer) == 2 && buffer_line_start(buffer, 1) == 2);
	/* The revision is different after any change, undo or redo. */
	buffer_load(buffer, "abc", 3);
	unsigned long before = buffer_revision(buffer);
	buffer_replace(buffer, 1, 0, "x", 1, &caret);
	CHECK(buffer_revision(buffer) != before);
	before = buffer_revision(buffer);
	buffer_undo(buffer, &caret);
	CHECK(buffer_revision(buffer) != before);
	before = buffer_revision(buffer);
	buffer_redo(buffer, &caret);
	CHECK(buffer_revision(buffer) != before);
	buffer_free(buffer);
}

static void mixed_deletions(void) {
	struct buffer *buffer = buffer_new();
	const char *start = "0123456789abcdefghijklmnopqrstuvwxyz\nend";
	CHECK(buffer_load(buffer, start, strlen(start)));
	size_t caret = 18;
	for (int i = 0; i < 12; i++) {
		CHECK(buffer_replace(buffer, caret - 1, 1, "", 0, &caret));
		CHECK(buffer_replace(buffer, caret, 1, "", 0, &caret));
	}
	CHECK(is(buffer, "012345uvwxyz\nend"));
	CHECK(buffer_line_start(buffer, 1) == 13);
	CHECK(buffer_undo(buffer, &caret) && is(buffer, start));
	CHECK(buffer_redo(buffer, &caret) && is(buffer, "012345uvwxyz\nend"));
	CHECK(buffer_replace(buffer, 0, 2, "a\n", 2, &caret));
	CHECK(buffer_line_start(buffer, 1) == 2 && buffer_line_start(buffer, 2) == 13);
	int fd = open("/tmp", O_RDWR | O_TMPFILE, 0600);
	CHECK(fd >= 0 && buffer_write(buffer, fd));
	char back[32] = "";
	CHECK(pread(fd, back, sizeof(back), 0) == 16 && !strcmp(back, "a\n2345uvwxyz\nend"));
	close(fd);
	buffer_free(buffer);
}

static void moving(void) {
	struct buffer *buffer = buffer_new();
	buffer_load(buffer, "caf\xc3\xa9 foo_bar, baz\n  next", 24);
	CHECK(buffer_next_char(buffer, 3) == 5 && buffer_prev_char(buffer, 5) == 3);
	CHECK(buffer_prev_char(buffer, 0) == 0 && buffer_next_char(buffer, buffer_length(buffer)) == buffer_length(buffer));
	CHECK(buffer_next_word(buffer, 0) == 5);               /* café */
	CHECK(buffer_next_word(buffer, 5) == 13);              /* foo_bar */
	CHECK(buffer_next_word(buffer, 13) == 14);             /* , */
	CHECK(buffer_prev_word(buffer, 13) == 6);
	CHECK(buffer_prev_word(buffer, 6) == 0);
	size_t from, to;
	buffer_word_at(buffer, 8, &from, &to);
	CHECK(from == 6 && to == 13);
	buffer_word_at(buffer, 13, &from, &to);                /* at the end of foo_bar: that word... */
	CHECK(from == 13 && to == 14);                         /* ...or the mark that begins here */
	/* A line break is a stop, not a run. */
	size_t end_of_line = buffer_line_end(buffer, 0);
	CHECK(buffer_next_word(buffer, end_of_line) == end_of_line + 1);
	CHECK(buffer_prev_word(buffer, end_of_line + 1) == end_of_line);
	buffer_free(buffer);
}

static void finding(void) {
	struct buffer *buffer = buffer_new();
	buffer_load(buffer, "Foo bar foo\nbaz FOO", 19);
	size_t at;
	CHECK(buffer_find(buffer, "foo", 0, false, true, &at) && at == 0);
	CHECK(buffer_find(buffer, "foo", 1, false, true, &at) && at == 8);
	CHECK(buffer_find(buffer, "foo", 9, false, true, &at) && at == 16);
	CHECK(!buffer_find(buffer, "foo", 17, false, true, &at));
	CHECK(buffer_find(buffer, "foo", 0, false, false, &at) && at == 8);   /* exact */
	CHECK(buffer_find(buffer, "foo", 16, true, true, &at) && at == 8);    /* backward: before 16 */
	CHECK(!buffer_find(buffer, "foo", 0, true, true, &at));
	CHECK(buffer_find(buffer, "FOO", 19, true, false, &at) && at == 16);
	CHECK(!buffer_find(buffer, "", 0, false, true, &at) && !buffer_find(buffer, "nothing", 0, false, true, &at));
	/* Across the gap. */
	size_t caret;
	buffer_replace(buffer, 9, 0, "XY", 2, &caret);
	CHECK(!buffer_find(buffer, "oXYo", 0, false, false, &at));
	CHECK(buffer_find(buffer, "fXYo", 0, false, false, &at) && at == 8);
	CHECK(buffer_find(buffer, "fXYo", 9, true, false, &at) && at == 8);
	CHECK(!buffer_find(buffer, "fXYo", 8, true, false, &at));
	CHECK(buffer_find(buffer, "FOO", 11, false, false, &at) && at == 18);
	CHECK(buffer_find(buffer, "f", 21, true, false, &at) && at == 8);
	CHECK(!buffer_find(buffer, "f", 80, false, false, &at));
	buffer_free(buffer);
}

/* A long run of random edits against a string kept beside it. */
static void random_edits(void) {
	struct buffer *buffer = buffer_new();
	char model[4096] = "";
	char *snapshots[256];
	size_t snapshot_count = 0;
	buffer_load(buffer, "", 0);
	unsigned seed = 12345;
	srand(seed);
	const char *pieces[] = {"a", "bc", "\n", "xyz\n", " ", "é", "", "line one\nline two\n", "\r\n", "\r"};
	for (int round = 0; round < 4000; round++) {
		size_t length = strlen(model);
		int op = rand() % 10;
		size_t caret;
		if (op < 6 || length == 0) {
			const char *text = pieces[rand() % 10];
			size_t position = length == 0 ? 0 : (size_t)rand() % (length + 1);
			while (position < length && ((unsigned char)model[position] & 0xc0) == 0x80) {
				position++;
			}
			size_t remove = 0;
			if (rand() % 3 == 0 && position < length) {
				remove = (size_t)rand() % ((length - position) < 8 ? (length - position) : 8);
				while (position + remove < length && ((unsigned char)model[position + remove] & 0xc0) == 0x80) {
					remove++;
				}
			}
			if (strlen(model) + strlen(text) < sizeof(model) - 10) {
				CHECK(buffer_replace(buffer, position, remove, text, strlen(text), &caret));
				memmove(model + position + strlen(text), model + position + remove, length - position - remove + 1);
				memcpy(model + position, text, strlen(text));
				if (snapshot_count < 256 && rand() % 4 == 0) {
					snapshots[snapshot_count++] = strdup(model);
				}
			}
		} else if (op < 8) {
			buffer_break(buffer);
		} else if (op == 8) {
			size_t undone = 0;
			while (undone < 3 && buffer_undo(buffer, &caret)) {
				undone++;
			}
			size_t redone = 0;
			while (redone < undone && buffer_redo(buffer, &caret)) {
				redone++;
			}
			CHECK(redone == undone);
		} else {
			/* Undo everything, then redo everything: the text is as it was. */
			char *before = strdup(model);
			size_t steps = 0;
			while (buffer_undo(buffer, &caret)) {
				steps++;
			}
			CHECK(is(buffer, ""));
			for (size_t i = 0; i < steps; i++) {
				CHECK(buffer_redo(buffer, &caret));
			}
			CHECK(is(buffer, before));
			free(before);
		}
		CHECK(is(buffer, model));
		/* Every line is where the model says. */
		size_t lines = 1;
		for (const char *at = model; *at != '\0'; at++) {
			lines += *at == '\n';
		}
		if (buffer_lines(buffer) != lines) {
			CHECK(buffer_lines(buffer) == lines);
			break;
		}
		size_t start = 0, index = 0;
		for (size_t i = 0; i <= strlen(model); i++) {
			if (model[i] == '\n' || model[i] == '\0') {
				size_t end = i > start && model[i] == '\n' && model[i - 1] == '\r' ? i - 1 : i;
				if (buffer_line_start(buffer, index) != start || buffer_line_end(buffer, index) != end) {
					CHECK(buffer_line_start(buffer, index) == start && buffer_line_end(buffer, index) == end);
					round = 4000;
					break;
				}
				size_t got;
				const char *text = buffer_line(buffer, index, &got);
				if (got != end - start || memcmp(text, model + start, got) != 0) {
					CHECK(got == end - start);
					round = 4000;
					break;
				}
				start = i + 1;
				index++;
			}
		}
		if (failures > 20) {
			break;
		}
	}
	for (size_t i = 0; i < snapshot_count; i++) {
		free(snapshots[i]);
	}
	buffer_free(buffer);
}

/* A large text: edits at both ends and the middle stay quick and right. */
static void large(void) {
	struct buffer *buffer = buffer_new();
	size_t lines = 200000;
	char *text = malloc(lines * 12 + 1);
	size_t used = 0;
	for (size_t i = 0; i < lines; i++) {
		used += (size_t)sprintf(text + used, "line %06zu\n", i);
	}
	CHECK(buffer_load(buffer, text, used) && buffer_lines(buffer) == lines + 1);
	size_t caret;
	for (int i = 0; i < 2000; i++) {
		CHECK(buffer_replace(buffer, (size_t)i * 997 % used, 0, "x", 1, &caret));
	}
	CHECK(buffer_length(buffer) == used + 2000);
	/* Every line starts where a scan of the text says. */
	char *whole = buffer_text(buffer, 0, buffer_length(buffer));
	size_t index = 1, bad = 0;
	for (size_t i = 0; whole != NULL && whole[i] != '\0'; i++) {
		if (whole[i] == '\n') {
			bad += buffer_line_start(buffer, index) != i + 1;
			index++;
		}
	}
	CHECK(bad == 0 && index == buffer_lines(buffer));
	free(whole);
	free(text);
	buffer_free(buffer);
}

/* A new edit after an undo throws away what could be redone, and the bytes
 * it held stop counting against the history limit: the steps before it stay. */
static void history_bytes_after_undo(void) {
	struct buffer *buffer = buffer_new();
	size_t big = 10 * 1024 * 1024, caret;
	char *chunk = malloc(big);
	memset(chunk, 'y', big);
	for (int i = 0; i < 5; i++) {
		buffer_break(buffer);
		CHECK(buffer_replace(buffer, (size_t)i, 0, chunk, big, &caret));
		CHECK(buffer_undo(buffer, &caret));
		buffer_break(buffer);
		CHECK(buffer_replace(buffer, (size_t)i, 0, "x", 1, &caret));
	}
	CHECK(is(buffer, "xxxxx"));
	int steps = 0;
	while (buffer_undo(buffer, &caret)) {
		steps++;
	}
	CHECK(steps == 5 && is(buffer, ""));
	free(chunk);
	buffer_free(buffer);
}

int main(void) {
	lines_and_text();
	line_endings();
	history();
	history_bytes_after_undo();
	mixed_deletions();
	moving();
	finding();
	random_edits();
	large();
	if (failures == 0) {
		puts("ok");
	}
	return failures != 0;
}

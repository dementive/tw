#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "buffer.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))

enum {
	undo_limit = 32 * 1024 * 1024, /* bytes of history kept; the oldest goes first */
	merge_limit = 256,             /* typing is one step up to this long */
};

struct edit {
	size_t position;
	char *removed, *inserted;
	size_t removed_length, inserted_length;
	unsigned group;                /* 0 on its own */
};

struct buffer {
	char *data;
	size_t capacity, gap_start, gap_end;   /* the text is data[0, gap_start) and data[gap_end, capacity) */
	size_t *lines, line_count, line_room;
	struct edit *undo, *redo;
	size_t undo_count, undo_room, redo_count, redo_room;
	size_t history_bytes;
	long saved;                    /* undo_count when saved, or -1: not to be got back to */
	bool no_merge;
	unsigned group, next_group;
	int group_depth;
	bool crlf;
	unsigned long revision;
};

struct buffer *buffer_new(void) {
	struct buffer *buffer = calloc(1, sizeof(*buffer));
	if (buffer != NULL) {
		buffer->lines = calloc(1, sizeof(*buffer->lines));
		if (buffer->lines == NULL) {
			free(buffer);
			return NULL;
		}
		buffer->line_count = buffer->line_room = 1;
	}
	return buffer;
}

static void edit_free(struct edit *edit) {
	free(edit->removed);
	free(edit->inserted);
}

static void history_clear(struct buffer *buffer) {
	for (size_t i = 0; i < buffer->undo_count; i++) {
		edit_free(&buffer->undo[i]);
	}
	for (size_t i = 0; i < buffer->redo_count; i++) {
		edit_free(&buffer->redo[i]);
	}
	buffer->undo_count = buffer->redo_count = buffer->history_bytes = 0;
}

void buffer_free(struct buffer *buffer) {
	if (buffer == NULL) {
		return;
	}
	history_clear(buffer);
	free(buffer->undo);
	free(buffer->redo);
	free(buffer->lines);
	free(buffer->data);
	free(buffer);
}

size_t buffer_length(const struct buffer *buffer) {
	return buffer->capacity - (buffer->gap_end - buffer->gap_start);
}

/* --- The gap ---------------------------------------------------------------------------- */

static size_t physical(const struct buffer *buffer, size_t offset) {
	return offset < buffer->gap_start ? offset : offset + (buffer->gap_end - buffer->gap_start);
}

static void gap_move(struct buffer *buffer, size_t offset) {
	if (offset < buffer->gap_start) {
		size_t length = buffer->gap_start - offset;
		memmove(buffer->data + buffer->gap_end - length, buffer->data + offset, length);
		buffer->gap_start = offset;
		buffer->gap_end -= length;
	} else if (offset > buffer->gap_start) {
		size_t length = offset - buffer->gap_start;
		memmove(buffer->data + buffer->gap_start, buffer->data + buffer->gap_end, length);
		buffer->gap_start += length;
		buffer->gap_end += length;
	}
}

/* Room for `extra` more bytes in the gap. */
static bool gap_room(struct buffer *buffer, size_t extra) {
	size_t gap = buffer->gap_end - buffer->gap_start;
	if (gap >= extra) {
		return true;
	}
	size_t length = buffer_length(buffer), want = length + extra + length / 4 + 4096;
	char *grown = malloc(want);
	if (grown == NULL) {
		return false;
	}
	if (buffer->gap_start > 0) {
		memcpy(grown, buffer->data, buffer->gap_start);
	}
	size_t tail = buffer->capacity - buffer->gap_end;
	if (tail > 0) {
		memcpy(grown + want - tail, buffer->data + buffer->gap_end, tail);
	}
	free(buffer->data);
	buffer->data = grown;
	buffer->gap_end = want - tail;
	buffer->capacity = want;
	return true;
}

char buffer_at(const struct buffer *buffer, size_t offset) {
	return offset < buffer_length(buffer) ? buffer->data[physical(buffer, offset)] : 0;
}

size_t buffer_copy(const struct buffer *buffer, size_t offset, size_t length, char *out) {
	size_t total = buffer_length(buffer);
	if (offset >= total) {
		return 0;
	}
	length = MIN(length, total - offset);
	size_t first = offset < buffer->gap_start ? MIN(length, buffer->gap_start - offset) : 0;
	if (first > 0) {
		memcpy(out, buffer->data + offset, first);
	}
	if (length > first) {
		memcpy(out + first, buffer->data + physical(buffer, offset + first), length - first);
	}
	return length;
}

char *buffer_text(const struct buffer *buffer, size_t offset, size_t length) {
	char *text = malloc(length + 1);
	if (text != NULL) {
		text[buffer_copy(buffer, offset, length, text)] = '\0';
	}
	return text;
}

/* --- Lines ------------------------------------------------------------------------------ */

static bool lines_room(struct buffer *buffer, size_t count) {
	if (count <= buffer->line_room) {
		return true;
	}
	size_t room = count + count / 2 + 16;
	size_t *grown = realloc(buffer->lines, room * sizeof(*grown));
	if (grown == NULL) {
		return false;
	}
	buffer->lines = grown;
	buffer->line_room = room;
	return true;
}

/* The first line whose start is after `offset`: how many lines begin at or before it. */
static size_t lines_after(const struct buffer *buffer, size_t offset) {
	size_t low = 0, high = buffer->line_count;
	while (low < high) {
		size_t middle = (low + high) / 2;
		if (buffer->lines[middle] <= offset) {
			low = middle + 1;
		} else {
			high = middle;
		}
	}
	return low;
}

size_t buffer_lines(const struct buffer *buffer) {
	return buffer->line_count;
}

size_t buffer_line_start(const struct buffer *buffer, size_t line) {
	return line < buffer->line_count ? buffer->lines[line] : buffer_length(buffer);
}

/* Whether a CR LF break begins here: one still in the text, in a file whose breaks
 * are mixed. It is one break, with no place for the caret inside. */
static bool crlf_at(const struct buffer *buffer, size_t offset) {
	return buffer_at(buffer, offset) == '\r' && buffer_at(buffer, offset + 1) == '\n';
}

size_t buffer_line_end(const struct buffer *buffer, size_t line) {
	if (line + 1 < buffer->line_count) {
		size_t end = buffer->lines[line + 1] - 1;
		return end > buffer->lines[line] && crlf_at(buffer, end - 1) ? end - 1 : end;
	}
	return buffer_length(buffer);
}

size_t buffer_line_of(const struct buffer *buffer, size_t offset) {
	return lines_after(buffer, offset) - 1;
}

const char *buffer_line(struct buffer *buffer, size_t line, size_t *length) {
	if (line >= buffer->line_count) {
		*length = 0;
		return "";
	}
	size_t start = buffer_line_start(buffer, line), end = buffer_line_end(buffer, line);
	*length = end - start;
	/* In one piece unless the gap is inside it, and then the gap goes to its end. */
	if (start < buffer->gap_start && end > buffer->gap_start) {
		gap_move(buffer, end);
	}
	return buffer->data + physical(buffer, start);
}

/* The index after taking out [position, position + remove) and putting `length` bytes of
 * `text` there. */
static bool lines_replace(struct buffer *buffer, size_t position, size_t remove, const char *text, size_t length) {
	size_t first = lines_after(buffer, position);
	size_t last = lines_after(buffer, position + remove);
	size_t added = 0;
	for (size_t i = 0; i < length; i++) {
		added += text[i] == '\n';
	}
	size_t count = buffer->line_count - (last - first) + added;
	if (!lines_room(buffer, count)) {
		return false;
	}
	memmove(buffer->lines + first + added, buffer->lines + last, (buffer->line_count - last) * sizeof(size_t));
	size_t at = first;
	for (size_t i = 0; i < length; i++) {
		if (text[i] == '\n') {
			buffer->lines[at++] = position + i + 1;
		}
	}
	/* What came after has moved by the change. */
	for (size_t i = first + added; i < count; i++) {
		buffer->lines[i] = buffer->lines[i] + length - remove;
	}
	buffer->line_count = count;
	return true;
}

/* --- Loading ---------------------------------------------------------------------------- */

static bool utf8_valid(const unsigned char *text, size_t length) {
	for (size_t i = 0; i < length;) {
		unsigned char c = text[i];
		size_t more = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : 99;
		if (c == 0 || more == 99 || i + more >= length) {
			return false;
		}
		for (size_t k = 1; k <= more; k++) {
			if ((text[i + k] & 0xc0) != 0x80) {
				return false;
			}
		}
		if (more == 2 && ((c == 0xe0 && text[i + 1] < 0xa0) || (c == 0xed && text[i + 1] >= 0xa0))) {
			return false; /* overlong, surrogate */
		}
		if (more == 3 && ((c == 0xf0 && text[i + 1] < 0x90) || (c == 0xf4 && text[i + 1] >= 0x90))) {
			return false;
		}
		i += more + 1;
	}
	return true;
}

bool buffer_load(struct buffer *buffer, const char *data, size_t length) {
	history_clear(buffer);
	buffer->revision++;
	buffer->saved = 0;
	buffer->no_merge = true;
	buffer->crlf = false;
	buffer->gap_start = 0;
	buffer->gap_end = buffer->capacity;
	buffer->line_count = 1;
	buffer->lines[0] = 0;
	if (!utf8_valid((const unsigned char *)data, length)) {
		return false;
	}
	/* Every line break CR LF: held as LF, written back as it was. A mix is kept as it is. */
	size_t breaks = 0, crlf = 0;
	for (size_t i = 0; i < length; i++) {
		if (data[i] == '\n') {
			breaks++;
			crlf += i > 0 && data[i - 1] == '\r';
		}
	}
	buffer->crlf = breaks > 0 && crlf == breaks;
	char *plain = NULL;
	if (buffer->crlf) {
		plain = malloc(length + 1);
		if (plain == NULL) {
			return false;
		}
		size_t used = 0;
		for (size_t i = 0; i < length; i++) {
			if (!(data[i] == '\r' && i + 1 < length && data[i + 1] == '\n')) {
				plain[used++] = data[i];
			}
		}
		data = plain;
		length = used;
	}
	bool ok = gap_room(buffer, length);
	if (ok) {
		if (length > 0) {
			memcpy(buffer->data, data, length);
		}
		buffer->gap_start = length;
		ok = lines_replace(buffer, 0, 0, data, length);
		if (!ok) {
			buffer->gap_start = 0;
		}
	}
	free(plain);
	return ok;
}

/* --- Changing --------------------------------------------------------------------------- */

static bool boundary(const struct buffer *buffer, size_t offset) {
	return offset >= buffer_length(buffer) || ((unsigned char)buffer_at(buffer, offset) & 0xc0) != 0x80;
}

/* Does the change keep the text valid UTF-8 at its edges? `text` is whole characters,
 * or the caller would be putting half of one in. */
static bool whole(const char *text, size_t length) {
	return utf8_valid((const unsigned char *)text, length);
}

static struct edit *push(struct edit **stack, size_t *count, size_t *room) {
	if (*count == *room) {
		size_t grown = *room == 0 ? 64 : *room * 2;
		struct edit *items = realloc(*stack, grown * sizeof(**stack));
		if (items == NULL) {
			return NULL;
		}
		*stack = items;
		*room = grown;
	}
	return &(*stack)[(*count)++];
}

/* Keeps the history within its limit, the oldest steps going first. */
static void history_trim(struct buffer *buffer) {
	size_t drop = 0;
	while (buffer->history_bytes > undo_limit && drop + 1 < buffer->undo_count) {
		struct edit *edit = &buffer->undo[drop++];
		buffer->history_bytes -= edit->removed_length + edit->inserted_length;
		edit_free(edit);
	}
	if (drop > 0) {
		memmove(buffer->undo, buffer->undo + drop, (buffer->undo_count - drop) * sizeof(struct edit));
		buffer->undo_count -= drop;
		buffer->saved = buffer->saved >= (long)drop ? buffer->saved - (long)drop : -1;
	}
}

/* Does the change carry on the step before it (typing, Backspace, Delete in a row)? */
static bool merges(struct buffer *buffer, size_t position, size_t remove, const char *text, size_t length) {
	if (buffer->no_merge || buffer->group_depth > 0 || buffer->undo_count == 0) {
		return false;
	}
	struct edit *last = &buffer->undo[buffer->undo_count - 1];
	if (last->group != 0) {
		return false;
	}
	bool typing = remove == 0 && length > 0 && last->removed_length == 0 &&
		position == last->position + last->inserted_length && memchr(text, '\n', length) == NULL &&
		last->inserted_length + length <= merge_limit;
	if (typing) {
		/* A space ends the word: the next word is a step of its own. */
		return !(text[0] == ' ' && last->inserted[last->inserted_length - 1] != ' ');
	}
	bool backspace = length == 0 && remove > 0 && last->inserted_length == 0 && position + remove == last->position &&
		last->removed_length < merge_limit;
	bool forward = length == 0 && remove > 0 && last->inserted_length == 0 && position == last->position &&
		last->removed_length < merge_limit;
	return backspace || forward;
}

bool buffer_replace(struct buffer *buffer, size_t position, size_t remove, const char *text, size_t length,
		size_t *caret) {
	size_t total = buffer_length(buffer);
	if (position > total || remove > total - position || !boundary(buffer, position) ||
			!boundary(buffer, position + remove) || !whole(text, length)) {
		return false;
	}
	if (remove == 0 && length == 0) {
		*caret = position;
		return true;
	}
	char *removed = remove > 0 ? buffer_text(buffer, position, remove) : NULL;
	if (remove > 0 && removed == NULL) {
		return false;
	}
	/* The index first: the one thing that can fail before the text changes. */
	if (!lines_replace(buffer, position, remove, text, length)) {
		free(removed);
		return false;
	}
	if (!gap_room(buffer, length > remove ? length : 0)) {
		lines_replace(buffer, position, length, removed != NULL ? removed : "", remove);
		free(removed);
		return false;
	}
	gap_move(buffer, position);
	buffer->gap_end += remove;
	if (length > 0) {
		memcpy(buffer->data + buffer->gap_start, text, length);
	}
	buffer->gap_start += length;
	/* The history. */
	bool merged = false;
	if (merges(buffer, position, remove, text, length)) {
		struct edit *last = &buffer->undo[buffer->undo_count - 1];
		if (length > 0) {
			char *longer = realloc(last->inserted, last->inserted_length + length);
			if (longer != NULL) {
				memcpy(longer + last->inserted_length, text, length);
				last->inserted = longer;
				last->inserted_length += length;
				merged = true;
			}
		} else if (position < last->position) {
			char *longer = malloc(last->removed_length + remove);
			if (longer != NULL) {
				memcpy(longer, removed, remove);
				memcpy(longer + remove, last->removed, last->removed_length);
				free(last->removed);
				last->removed = longer;
				last->removed_length += remove;
				last->position = position;
				merged = true;
			}
		} else {
			char *longer = realloc(last->removed, last->removed_length + remove);
			if (longer != NULL) {
				memcpy(longer + last->removed_length, removed, remove);
				last->removed = longer;
				last->removed_length += remove;
				merged = true;
			}
		}
		if (merged) {
			buffer->history_bytes += length + remove;
			free(removed);
		}
	}
	if (!merged) {
		/* A change after an undo is a new line of history: what could be redone is gone. */
		for (size_t i = 0; i < buffer->redo_count; i++) {
			buffer->history_bytes -= buffer->redo[i].removed_length + buffer->redo[i].inserted_length;
			edit_free(&buffer->redo[i]);
		}
		if (buffer->redo_count > 0 && buffer->saved > (long)buffer->undo_count) {
			buffer->saved = -1;
		}
		buffer->redo_count = 0;
		struct edit *edit = push(&buffer->undo, &buffer->undo_count, &buffer->undo_room);
		char *inserted = length > 0 ? malloc(length) : NULL;
		if (edit == NULL || (length > 0 && inserted == NULL)) {
			if (edit != NULL) {
				buffer->undo_count--;
			}
			free(inserted);
			free(removed);
			*caret = position + length;
			return true; /* done, but not to be undone: out of memory is not a reason to fail */
		}
		if (length > 0) {
			memcpy(inserted, text, length);
		}
		*edit = (struct edit){position, removed, inserted, remove, length,
			buffer->group_depth > 0 ? buffer->group : 0};
		buffer->history_bytes += length + remove;
	}
	buffer->no_merge = false;
	buffer->revision++;
	history_trim(buffer);
	*caret = position + length;
	return true;
}

void buffer_break(struct buffer *buffer) {
	buffer->no_merge = true;
}

void buffer_group_begin(struct buffer *buffer) {
	if (buffer->group_depth++ == 0) {
		buffer->group = ++buffer->next_group;
		buffer->no_merge = true;
	}
}

void buffer_group_end(struct buffer *buffer) {
	if (buffer->group_depth > 0 && --buffer->group_depth == 0) {
		buffer->no_merge = true;
	}
}

bool buffer_can_undo(const struct buffer *buffer) {
	return buffer->undo_count > 0;
}

bool buffer_can_redo(const struct buffer *buffer) {
	return buffer->redo_count > 0;
}

/* Does the opposite of one step: puts back what it took out and takes out what it put in. */
static void apply(struct buffer *buffer, const struct edit *edit, bool forward, size_t *caret) {
	const char *put = forward ? edit->inserted : edit->removed;
	size_t take_length = forward ? edit->removed_length : edit->inserted_length;
	size_t put_length = forward ? edit->inserted_length : edit->removed_length;
	lines_replace(buffer, edit->position, take_length, put != NULL ? put : "", put_length);
	if (gap_room(buffer, put_length > take_length ? put_length : 0)) {
		gap_move(buffer, edit->position);
		buffer->gap_end += take_length;
		if (put_length > 0) {
			memcpy(buffer->data + buffer->gap_start, put, put_length);
		}
		buffer->gap_start += put_length;
	}
	*caret = edit->position + put_length;
}

static bool step(struct buffer *buffer, bool undo, size_t *caret) {
	struct edit **from = undo ? &buffer->undo : &buffer->redo;
	size_t *from_count = undo ? &buffer->undo_count : &buffer->redo_count;
	if (*from_count == 0) {
		return false;
	}
	unsigned group = (*from)[*from_count - 1].group;
	do {
		struct edit edit = (*from)[--*from_count];
		apply(buffer, &edit, !undo, caret);
		struct edit *to = undo ? push(&buffer->redo, &buffer->redo_count, &buffer->redo_room) :
			push(&buffer->undo, &buffer->undo_count, &buffer->undo_room);
		if (to != NULL) {
			*to = edit;
		} else {
			buffer->history_bytes -= edit.removed_length + edit.inserted_length;
			edit_free(&edit);
		}
	} while (group != 0 && *from_count > 0 && (*from)[*from_count - 1].group == group);
	buffer->no_merge = true;
	buffer->revision++;
	return true;
}

bool buffer_undo(struct buffer *buffer, size_t *caret) {
	return step(buffer, true, caret);
}

bool buffer_redo(struct buffer *buffer, size_t *caret) {
	return step(buffer, false, caret);
}

unsigned long buffer_revision(const struct buffer *buffer) {
	return buffer->revision;
}

bool buffer_modified(const struct buffer *buffer) {
	return buffer->saved != (long)buffer->undo_count;
}

void buffer_saved(struct buffer *buffer) {
	buffer->saved = (long)buffer->undo_count;
	buffer->no_merge = true;
}

bool buffer_crlf(const struct buffer *buffer) {
	return buffer->crlf;
}

/* --- Saving ----------------------------------------------------------------------------- */

struct sink {
	int fd;
	char block[65536];
	size_t used;
	bool failed;
};

static void sink_flush(struct sink *sink) {
	for (size_t done = 0; done < sink->used && !sink->failed;) {
		ssize_t wrote = write(sink->fd, sink->block + done, sink->used - done);
		if (wrote < 0 && errno == EINTR) {
			continue;
		}
		if (wrote <= 0) {
			sink->failed = true;
		} else {
			done += (size_t)wrote;
		}
	}
	sink->used = 0;
}

static void sink_put(struct sink *sink, const char *text, size_t length, bool crlf) {
	for (size_t i = 0; i < length; i++) {
		if (sink->used + 2 > sizeof(sink->block)) {
			sink_flush(sink);
		}
		if (crlf && text[i] == '\n') {
			sink->block[sink->used++] = '\r';
		}
		sink->block[sink->used++] = text[i];
	}
}

bool buffer_write(const struct buffer *buffer, int fd) {
	struct sink *sink = malloc(sizeof(*sink));
	if (sink == NULL) {
		return false;
	}
	sink->fd = fd;
	sink->used = 0;
	sink->failed = false;
	sink_put(sink, buffer->data, buffer->gap_start, buffer->crlf);
	sink_put(sink, buffer->data + buffer->gap_end, buffer->capacity - buffer->gap_end, buffer->crlf);
	sink_flush(sink);
	bool ok = !sink->failed;
	free(sink);
	return ok;
}

/* --- Finding ---------------------------------------------------------------------------- */

static bool matches_at(const struct buffer *buffer, size_t at, const char *needle, size_t length, bool fold) {
	for (size_t k = 0; k < length; k++) {
		char c = buffer_at(buffer, at + k);
		if (fold ? tolower((unsigned char)c) != tolower((unsigned char)needle[k]) : c != needle[k]) {
			return false;
		}
	}
	return true;
}

bool buffer_find(const struct buffer *buffer, const char *needle, size_t from, bool backward, bool fold, size_t *at) {
	size_t length = strlen(needle), total = buffer_length(buffer);
	if (length == 0 || length > total) {
		return false;
	}
	size_t last = total - length;
	if (!backward) {
		for (size_t i = from; i <= last; i++) {
			if (matches_at(buffer, i, needle, length, fold)) {
				*at = i;
				return true;
			}
		}
	} else if (from > 0) {
		for (size_t i = MIN(from - 1, last) + 1; i-- > 0;) {
			if (matches_at(buffer, i, needle, length, fold)) {
				*at = i;
				return true;
			}
		}
	}
	return false;
}

/* --- Moving ----------------------------------------------------------------------------- */

size_t buffer_prev_char(const struct buffer *buffer, size_t offset) {
	if (offset == 0) {
		return 0;
	}
	size_t at = MIN(offset, buffer_length(buffer)) - 1;
	while (at > 0 && ((unsigned char)buffer_at(buffer, at) & 0xc0) == 0x80) {
		at--;
	}
	return at > 0 && crlf_at(buffer, at - 1) ? at - 1 : at;
}

size_t buffer_next_char(const struct buffer *buffer, size_t offset) {
	size_t total = buffer_length(buffer);
	if (offset >= total) {
		return total;
	}
	if (crlf_at(buffer, offset)) {
		return offset + 2;
	}
	size_t at = offset + 1;
	while (at < total && ((unsigned char)buffer_at(buffer, at) & 0xc0) == 0x80) {
		at++;
	}
	return at;
}

/* 0 a space, 1 a letter, digit or part of a character beyond ASCII, 2 any other mark, 3 a break. */
static int kind(const struct buffer *buffer, size_t offset) {
	char c = buffer_at(buffer, offset);
	unsigned char u = (unsigned char)c;
	if (c == '\n' || crlf_at(buffer, offset)) {
		return 3;
	}
	if (c == ' ' || c == '\t' || c == '\r') {
		return 0;
	}
	return (u >= 0x80 || u == '_' || (u >= '0' && u <= '9') || ((u | 0x20) >= 'a' && (u | 0x20) <= 'z')) ? 1 : 2;
}

size_t buffer_prev_word(const struct buffer *buffer, size_t offset) {
	size_t at = MIN(offset, buffer_length(buffer));
	while (at > 0 && kind(buffer, at - 1) == 0) {
		at--;
	}
	if (at > 0 && kind(buffer, at - 1) == 3) {
		return buffer_prev_char(buffer, at); /* the break before: the end of the line above */
	}
	int run = at > 0 ? kind(buffer, at - 1) : 0;
	while (at > 0 && kind(buffer, at - 1) == run) {
		at--;
	}
	return at;
}

size_t buffer_next_word(const struct buffer *buffer, size_t offset) {
	size_t total = buffer_length(buffer), at = MIN(offset, total);
	while (at < total && kind(buffer, at) == 0) {
		at++;
	}
	if (at < total && kind(buffer, at) == 3) {
		return buffer_next_char(buffer, at);
	}
	int run = at < total ? kind(buffer, at) : 0;
	while (at < total && kind(buffer, at) == run) {
		at++;
	}
	return at;
}

void buffer_word_at(const struct buffer *buffer, size_t offset, size_t *start, size_t *end) {
	size_t total = buffer_length(buffer), at = MIN(offset, total);
	/* On a character of the word, else at the end of one. */
	int run = at < total ? kind(buffer, at) : 3;
	if ((run == 0 || run == 3) && at > 0 && kind(buffer, at - 1) != 3) {
		run = kind(buffer, at - 1);
	}
	size_t from = at, to = at;
	if (run != 3) {
		while (from > 0 && kind(buffer, from - 1) == run) {
			from--;
		}
		while (to < total && kind(buffer, to) == run) {
			to++;
		}
	}
	*start = from;
	*end = to;
}

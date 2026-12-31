/*
 * Finding: a search of the file or of the text being edited, replacing in the
 * latter, and what takes a while on a large file (to its end, to a line far
 * down it), done a slice at a time.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "say.h"
#include "text_parts.h"

/* --- Search ------------------------------------------------------------------------------------------------------ */

/* The line a byte offset is in. */
static size_t line_of(struct text *t, size_t offset) {
	if (t->buf != NULL) {
		return buffer_line_of(t->buf, offset);
	}
	while (!t->complete && t->scanned <= offset) {
		text_scan_to(t, t->line_count + 1024, 0);
	}
	size_t low = 0, high = t->line_count;
	while (low + 1 < high) {
		size_t mid = (low + high) / 2;
		if (t->lines[mid] <= offset) {
			low = mid;
		} else {
			high = mid;
		}
	}
	return low;
}

static const char *find_bytes(const struct text *t, const char *from, const char *to, bool backward) {
	size_t length = strlen(t->needle);
	if (length == 0 || (size_t)(to - from) < length) {
		return NULL;
	}
	bool fold = text_needle_fold(t);
	if (!backward) {
		for (const char *at = from; at + length <= to; at++) {
			size_t k = 0;
			while (k < length && (fold ? tolower((unsigned char)at[k]) == (unsigned char)t->needle[k] :
					at[k] == t->needle[k])) {
				k++;
			}
			if (k == length) {
				return at;
			}
		}
	} else {
		for (const char *at = to - length; at >= from; at--) {
			size_t k = 0;
			while (k < length && (fold ? tolower((unsigned char)at[k]) == (unsigned char)t->needle[k] :
					at[k] == t->needle[k])) {
				k++;
			}
			if (k == length) {
				return at;
			}
		}
	}
	return NULL;
}

/* The first (or last) place the needle is within [from, to) of the file, read a megabyte at a time. */
static bool file_find(const struct text *t, size_t from, size_t to, bool backward, size_t *at) {
	size_t length = strlen(t->needle), block = (size_t)1 << 20;
	if (length == 0 || to <= from || to - from < length) {
		return false;
	}
	char *chunk = malloc(block + length);
	if (chunk == NULL) {
		return false;
	}
	bool found = false;
	if (!backward) {
		for (size_t begin = from; begin < to && !found;) {
			size_t want = MIN(block + length - 1, to - begin), got = text_read(t, begin, chunk, want);
			const char *hit = find_bytes(t, chunk, chunk + got, false);
			if (hit != NULL) {
				*at = begin + (size_t)(hit - chunk);
				found = true;
			}
			if (got < want || begin + want >= to) {
				break;
			}
			begin += block; /* the next block starts a needle's length less one back: a match across is found */
		}
	} else {
		for (size_t end = to; end > from && !found;) {
			size_t begin = end - from > block + length - 1 ? end - (block + length - 1) : from;
			size_t want = end - begin, got = text_read(t, begin, chunk, want);
			const char *hit = find_bytes(t, chunk, chunk + got, true);
			if (hit != NULL) {
				*at = begin + (size_t)(hit - chunk);
				found = true;
			}
			if (begin == from || got < want) {
				break;
			}
			end = begin + length - 1;
		}
	}
	free(chunk);
	return found;
}


/* --- Work on a large file ------------------------------------------------------------------------------ */

/* Going to the end of a large file, to a line far down it, or to what is looked for takes a while. It is
 * done in slices with the window answering between them, and a key or the wheel gives it up. A small file
 * is done within the first. */
enum {
	work_slice_ms = 20,
	work_pieces_least = 16, /* done however long they take: a file of a few megabytes is never left half done */
	find_step = 1 << 18,
};

void find_stop(struct text *t) {
	if (t->work != WORK_NONE) {
		t->work = WORK_NONE;
		core_timer(0);
		core_redraw();
	}
}

static void show_end(struct text *t) {
	size_t last = text_total_rows(t);
	t->top = last > 0 ? last - 1 : 0;
	t->sub = text_line_rows(t, t->top) - 1;
	text_scroll_rows(t, -(long)MAX(0, t->rows - 1));
}

static void show_line(struct text *t, size_t number) {
	t->top = MIN(number - 1, text_lines(t) > 0 ? text_lines(t) - 1 : 0);
	t->sub = 0;
	if (t->buf != NULL) {
		t->caret = t->anchor = buffer_line_start(t->buf, t->top);
		t->want_col = -1;
		buffer_break(t->buf);
		if (t->md != NULL) {
			mdview_live_column_reset(t->md);
		}
		edit_reveal(t);
	} else if (text_rendering(t)) {
		mdview_show_source(t->md, textmd_offset_of_line(t, t->top));
	}
}

static void show_match(struct text *t) {
	if (t->hex) {
		t->top = t->match / hex_per_row;
	} else {
		t->top = line_of(t, t->match);
	}
	t->sub = 0;
	text_scroll_rows(t, -(long)(t->rows / 3));
}

/* The next piece of a search: false once there is no more to do. */
static bool find_step_once(struct text *t) {
	size_t length = strlen(t->needle), hit = 0;
	bool found = false, over;
	if (!t->work_backward) {
		size_t end = MIN(t->work_at + find_step + length - 1, t->size);
		found = file_find(t, t->work_at, end, false, &hit);
		over = end >= t->size;
		t->work_at += find_step;
	} else {
		size_t begin = t->work_at > find_step + length - 1 ? t->work_at - (find_step + length - 1) : 0;
		found = file_find(t, begin, t->work_at, true, &hit);
		over = begin == 0;
		t->work_at = begin + length - 1;
	}
	if (found) {
		t->matched = true;
		t->match = hit;
		say("found %zu", hit);
		if (!t->hex && !t->complete && t->scanned <= hit) {
			t->work = WORK_REVEAL; /* the line it is on is yet to be read to */
			t->work_goal = hit;
			return true;
		}
		show_match(t); /* at once: what is found is not left to be given up */
		return false;
	} else if (over && !t->work_wrapped) {
		t->work_wrapped = true; /* round to the other end */
		t->work_at = t->work_backward ? t->size : 0;
	} else if (over) {
		t->matched = false;
		say("not found");
		return false;
	}
	return true;
}

/* Does some of the work; false once it is done. `chunk` is for scanning. */
static bool work_step(struct text *t, char *chunk) {
	switch (t->work) {
	case WORK_END:
		if (!t->complete) {
			text_scan_chunk(t, chunk);
			return true;
		}
		show_end(t);
		say("end %zu", text_total_rows(t));
		return false;
	case WORK_LINE:
		if (!t->complete && t->line_count < t->work_goal + 2) {
			text_scan_chunk(t, chunk);
			return true;
		}
		show_line(t, t->work_goal);
		return false;
	case WORK_FIND:
		return find_step_once(t);
	case WORK_REVEAL:
		if (!t->complete && t->scanned <= t->work_goal) {
			text_scan_chunk(t, chunk);
			return true;
		}
		show_match(t);
		return false;
	case WORK_NONE:
		break;
	}
	return false;
}

static void work_run(struct text *t) {
	char *chunk = malloc(scan_chunk_size);
	long long until = now_ms() + work_slice_ms;
	bool more = chunk != NULL;
	for (int pieces = 1; more; pieces++) {
		more = work_step(t, chunk);
		if (pieces >= work_pieces_least && now_ms() >= until) {
			break;
		}
	}
	free(chunk);
	if (more) {
		core_timer(1);
	} else {
		t->work = WORK_NONE;
	}
	core_redraw();
}

static void work_start(struct text *t, enum work work) {
	core_timer(0);
	t->work = work;
	work_run(t);
	if (t->work != WORK_NONE) {
		say("working");
	}
}

void find_timer(void *state) {
	struct text *t = state;
	if (t->work != WORK_NONE) {
		work_run(t);
		if (t->work == WORK_NONE) {
			say("work done");
		}
	}
}

void find_status(const struct text *t, char *out, size_t size) {
	size_t done = t->work == WORK_FIND ? t->work_at : t->scanned;
	snprintf(out, size, "%s   at %d%%   Esc: stop", t->work == WORK_FIND ? "Searching\u2026" : "Reading\u2026",
		t->size > 0 ? (int)((double)MIN(done, t->size) * 100 / (double)t->size) : 0);
}

void find_end(struct text *t) {
	if (!t->hex && t->buf == NULL) {
		work_start(t, WORK_END);
		return;
	}
	find_stop(t);
	show_end(t);
}

void find_as_typed(struct text *t) {
	snprintf(t->needle, sizeof(t->needle), "%.255s", t->field.text);
	t->matched = false;
	find_next(t, false);
}

bool find_clear(struct text *t) {
	if (t->needle[0] == '\0') {
		return false;
	}
	t->needle[0] = '\0';
	t->matched = false;
	if (t->md != NULL) {
		mdview_find_clear(t->md);
	}
	return true;
}

void find_next(struct text *t, bool backward) {
	if (text_rendering(t)) {
		if (t->needle[0] != '\0') {
			t->matched = mdview_find(t->md, t->needle, backward, !t->matched);
			say(t->matched ? "found page" : "not found page");
		}
		return;
	}
	if (t->buf != NULL) {
		edit_search(t, backward);
		return;
	}
	find_stop(t);
	if (t->needle[0] == '\0' || t->size == 0) {
		return;
	}
	size_t from = t->matched ? t->match : (t->hex ? t->top * hex_per_row : (t->top < t->line_count ? t->lines[t->top] : 0));
	size_t length = strlen(t->needle);
	t->work_backward = backward;
	t->work_wrapped = backward && from == 0;
	if (!backward) {
		t->work_at = MIN(t->matched ? from + 1 : from, t->size);
	} else {
		t->work_at = t->work_wrapped ? t->size : MIN(from + length - 1, t->size);
	}
	t->matched = false;
	work_start(t, WORK_FIND);
}

void find_line(struct text *t, size_t number) {
	if (number == 0) {
		number = 1;
	}
	find_stop(t);
	if (t->hex) {
		t->top = MIN(number - 1, text_total_rows(t) > 0 ? text_total_rows(t) - 1 : 0);
		t->sub = 0;
		return;
	}
	if (t->buf != NULL) {
		show_line(t, number);
		return;
	}
	t->work_goal = number;
	work_start(t, WORK_LINE);
}

/* --- Search and replace in the text --- */

void edit_search(struct text *t, bool backward) {
	if (t->needle[0] == '\0') {
		return;
	}
	size_t from, to;
	edit_selection(t, &from, &to);
	size_t start = t->matched ? (backward ? from : to) : t->search_origin, at;
	bool fold = text_needle_fold(t);
	bool found = buffer_find(t->buf, t->needle, start, backward, fold, &at) ||
		buffer_find(t->buf, t->needle, backward ? buffer_length(t->buf) : 0, backward, fold, &at);
	if (!found) {
		t->matched = false;
		edit_notice(t, "Not found");
		return;
	}
	t->matched = true;
	t->match = at;
	t->anchor = at;
	t->caret = at + strlen(t->needle);
	buffer_break(t->buf);
	edit_reveal(t);
	core_redraw();
}

void edit_replace_all(struct text *t) {
	size_t length = strlen(t->needle), with = strlen(t->replacement), count = 0, at, from = 0;
	bool fold = text_needle_fold(t);
	if (length == 0) {
		return;
	}
	size_t *places = NULL, room = 0;
	while (buffer_find(t->buf, t->needle, from, false, fold, &at)) {
		if (count == room) {
			room = room == 0 ? 64 : room * 2;
			size_t *grown = realloc(places, room * sizeof(*places));
			if (grown == NULL) {
				break;
			}
			places = grown;
		}
		places[count++] = at;
		from = at + length;
	}
	/* From the first match to the end of the last is put in the text once, with each replaced:
	 * one change moves what follows it once, a change for each would do so every time. */
	if (count > 0) {
		size_t start = places[0], end = places[count - 1] + length, used = 0, copied = start, caret;
		char *changed = malloc(end - start - count * length + count * with + 1);
		for (size_t i = 0; changed != NULL && i < count; i++) {
			used += buffer_copy(t->buf, copied, places[i] - copied, changed + used);
			memcpy(changed + used, t->replacement, with);
			used += with;
			copied = places[i] + length;
		}
		buffer_break(t->buf);
		bool done = changed != NULL && buffer_replace(t->buf, start, end - start, changed, used, &caret);
		buffer_break(t->buf);
		free(changed);
		free(places);
		if (!done) {
			edit_notice(t, "That cannot be put in the text");
			return;
		}
		t->caret = t->anchor = start + with; /* after the first */
		edit_changed(t, start);
		edit_reveal(t);
	}
	edit_notice(t, count == 0 ? "Not found" : count == 1 ? "Replaced 1 match" : "Replaced %zu matches", count);
}

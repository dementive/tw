/*
 * The block of a Markdown page that is being edited, shown as it is written: which lines it is (md_region), what
 * in them is a mark and what is words (md_styles), and the lines set out in a column, in the prose font with the
 * marks dim or, for code and tables, as they are (md_live_box). The rest of the page is markdown.c's.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "highlight.h"
#include "markdown.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

/* --- Which lines ------------------------------------------------------------------------------------ */

struct line {
	size_t start, end;   /* end: before the line break, or the end of the text */
};

static struct line line_at(const char *text, size_t length, size_t offset) {
	size_t start = offset;
	while (start > 0 && text[start - 1] != '\n') {
		start--;
	}
	size_t end = offset;
	while (end < length && text[end] != '\n') {
		end++;
	}
	return (struct line){start, end};
}

static bool blank(const char *text, struct line line) {
	for (size_t i = line.start; i < line.end; i++) {
		if (text[i] != ' ' && text[i] != '\t' && text[i] != '\r') {
			return false;
		}
	}
	return true;
}

static size_t skip_blanks(const char *text, struct line line, size_t limit) {
	size_t at = line.start;
	while (at < line.end && at - line.start < limit && text[at] == ' ') {
		at++;
	}
	return at;
}

/* How many of the character begin a fence ("```" or "~~~", three or more), or 0. */
static int fence_of(const char *text, struct line line, char *mark) {
	size_t at = skip_blanks(text, line, 3);
	if (at >= line.end || (text[at] != '`' && text[at] != '~')) {
		return 0;
	}
	char c = text[at];
	size_t n = 0;
	while (at + n < line.end && text[at + n] == c) {
		n++;
	}
	if (n < 3) {
		return 0;
	}
	*mark = c;
	return (int)n;
}

static bool is_heading(const char *text, struct line line) {
	size_t at = skip_blanks(text, line, 3), n = 0;
	while (at + n < line.end && text[at + n] == '#') {
		n++;
	}
	return n >= 1 && n <= 6 && (at + n == line.end || text[at + n] == ' ' || text[at + n] == '\t');
}

static bool is_quote(const char *text, struct line line) {
	size_t at = skip_blanks(text, line, 3);
	return at < line.end && text[at] == '>';
}

/* A list item's first line: its mark, a space (or the end of the line) after it. Where the mark ends, or 0. */
static size_t is_marker(const char *text, struct line line) {
	size_t at = line.start;
	while (at < line.end && (text[at] == ' ' || text[at] == '\t')) {
		at++;
	}
	if (at < line.end && (text[at] == '-' || text[at] == '*' || text[at] == '+')) {
		return at + 1 == line.end || text[at + 1] == ' ' ? at + 1 : 0;
	}
	size_t digits = at;
	while (digits < line.end && isdigit((unsigned char)text[digits]) && digits - at < 9) {
		digits++;
	}
	return digits > at && digits < line.end && (text[digits] == '.' || text[digits] == ')') &&
		(digits + 1 == line.end || text[digits + 1] == ' ') ? digits + 1 : 0;
}

/* Whether a line closes a fence of `length` of `mark` that was opened `column` into a list item (0 for
 * one on its own line). */
static bool closes_fence(const char *text, struct line line, size_t column, char mark, int length) {
	line.start = skip_blanks(text, line, column);
	char found = 0; /* (set whenever there is a fence, which the compiler cannot tell) */
	int n = fence_of(text, line, &found);
	return n >= length && found == mark && blank(text, (struct line){skip_blanks(text, line, 3) + (size_t)n, line.end});
}

static bool has_bar(const char *text, struct line line) {
	return memchr(text + line.start, '|', line.end - line.start) != NULL;
}

/* A row of dashes and colons between pipes: the line under a table's head. */
static bool is_delimiter_row(const char *text, struct line line) {
	bool dash = false;
	for (size_t i = line.start; i < line.end; i++) {
		char c = text[i];
		if (c == '-') {
			dash = true;
		} else if (c != '|' && c != ':' && c != ' ' && c != '\t') {
			return false;
		}
	}
	return dash;
}

static struct line previous_line(const char *text, struct line line, bool *ok) {
	*ok = line.start > 0;
	return *ok ? line_at(text, line.start, line.start - 1) : line;
}

static struct line next_line(const char *text, size_t length, struct line line, bool *ok) {
	*ok = line.end < length;
	return *ok ? line_at(text, length, line.end + 1) : line;
}

/* A line that a paragraph of text stops at, without it being a part of it. */
static bool stops_paragraph(const char *text, struct line line) {
	char mark;
	return blank(text, line) || is_heading(text, line) || fence_of(text, line, &mark) > 0;
}

bool md_region(const char *text, size_t length, size_t caret, size_t *start, size_t *end, enum md_live_kind *kind) {
	if (text == NULL) {
		return false;
	}
	caret = MIN(caret, length);
	struct line here = line_at(text, length, caret);
	*kind = ML_PROSE;
	/* A fenced code block: from its first fence to its last (or the end of the text). */
	bool in_fence = false, was_close = false;
	char fence_mark = 0;
	int fence_length = 0;
	size_t fence_start = 0, fence_column = 0;
	for (size_t at = 0;;) {
		struct line line = line_at(text, length, at);
		char mark;
		int n = fence_of(text, line, &mark);
		was_close = false;
		size_t column = 0, item = !in_fence && n == 0 ? is_marker(text, line) : 0;
		if (item > 0) {
			/* "- ```": the fence opens on the item's own line. */
			struct line rest = {item, line.end};
			n = fence_of(text, rest, &mark);
			column = skip_blanks(text, rest, 3) - line.start;
		}
		if (!in_fence && n > 0) {
			in_fence = true;
			fence_mark = mark;
			fence_length = n;
			fence_start = line.start;
			fence_column = column;
		} else if (in_fence && closes_fence(text, line, fence_column, fence_mark, fence_length) &&
				line.start > fence_start) {
			in_fence = false;
			was_close = true;
		}
		if (line.start == here.start) {
			break;
		}
		at = line.end + 1;
	}
	if (in_fence || was_close) {
		size_t close = here.end;
		if (!was_close) {
			/* Down to the closing fence. */
			size_t pos = here.end;
			while (pos < length) {
				struct line line = line_at(text, length, pos + 1);
				close = line.end;
				if (closes_fence(text, line, fence_column, fence_mark, fence_length)) {
					break;
				}
				pos = line.end;
			}
		}
		*start = fence_start;
		*end = close;
		*kind = ML_MONO;
		return true;
	}
	if (blank(text, here)) {
		*start = here.start;
		*end = here.end;
		return true;
	}
	if (is_heading(text, here)) {
		*start = here.start;
		*end = here.end;
		return true;
	}
	/* The run of lines this one is in, not crossing a blank one, a heading or a fence. */
	struct line first = here, last = here;
	bool ok;
	for (;;) {
		struct line before = previous_line(text, first, &ok);
		if (!ok || stops_paragraph(text, before)) {
			break;
		}
		first = before;
	}
	for (;;) {
		struct line after = next_line(text, length, last, &ok);
		if (!ok || stops_paragraph(text, after)) {
			break;
		}
		last = after;
	}
	/* A table: lines with bars, the second a row of dashes. */
	if (has_bar(text, here)) {
		struct line top = here, bottom = here;
		for (;;) {
			struct line before = previous_line(text, top, &ok);
			if (!ok || before.start < first.start || !has_bar(text, before)) {
				break;
			}
			top = before;
		}
		for (;;) {
			struct line after = next_line(text, length, bottom, &ok);
			if (!ok || after.end > last.end || !has_bar(text, after)) {
				break;
			}
			bottom = after;
		}
		struct line second = next_line(text, length, top, &ok);
		if (ok && second.end <= bottom.end && is_delimiter_row(text, second)) {
			*start = top.start;
			*end = bottom.end;
			*kind = ML_MONO;
			return true;
		}
	}
	/* A quote: its lines that begin with the mark. */
	if (is_quote(text, here)) {
		struct line top = here, bottom = here;
		for (;;) {
			struct line before = previous_line(text, top, &ok);
			if (!ok || before.start < first.start || !is_quote(text, before)) {
				break;
			}
			top = before;
		}
		for (;;) {
			struct line after = next_line(text, length, bottom, &ok);
			if (!ok || after.end > last.end || !is_quote(text, after)) {
				break;
			}
			bottom = after;
		}
		*start = top.start;
		*end = bottom.end;
		return true;
	}
	/* A list item: from the line with its mark to the line before the next mark. */
	struct line item = here;
	bool found_marker = is_marker(text, item);
	while (!found_marker) {
		struct line before = previous_line(text, item, &ok);
		if (!ok || before.start < first.start || is_quote(text, before)) {
			break;
		}
		item = before;
		found_marker = is_marker(text, item);
	}
	if (found_marker) {
		struct line bottom = here;
		for (;;) {
			struct line after = next_line(text, length, bottom, &ok);
			if (!ok || after.end > last.end || is_marker(text, after) || is_quote(text, after)) {
				break;
			}
			bottom = after;
		}
		*start = item.start;
		*end = bottom.end;
		return true;
	}
	/* A paragraph: but a list or a quote begun in the middle of it is not part of it. */
	struct line top = here, bottom = here;
	for (;;) {
		struct line before = previous_line(text, top, &ok);
		if (!ok || before.start < first.start || is_marker(text, before) || is_quote(text, before)) {
			break;
		}
		top = before;
	}
	for (;;) {
		struct line after = next_line(text, length, bottom, &ok);
		if (!ok || after.end > last.end || is_marker(text, after) || is_quote(text, after)) {
			break;
		}
		bottom = after;
	}
	*start = top.start;
	*end = bottom.end;
	return true;
}

/* --- Marks and words ---------------------------------------------------------------------------------- */

static bool punctuation(char c) {
	return c != '\0' && strchr("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~", c) != NULL;
}

/* For each "[" of the line where the "]" that closes it is, and for each "(" after a "]" where the first ")" after
 * it is; 0 for none. In a new array. */
static uint32_t *closings_find(const char *s, size_t from, size_t n, const bool *literal) {
	uint32_t *closing = n < UINT32_MAX ? calloc(n + 1, sizeof(*closing)) : NULL;
	if (closing == NULL) {
		return NULL;
	}
	/* The ones still open are a list through their own places, the last first (one higher than it is: 0 ends it). */
	uint32_t open = 0;
	for (size_t k = from; k < n; k++) {
		if (literal[k]) {
			continue;
		}
		if (s[k] == '[') {
			closing[k] = open;
			open = (uint32_t)k + 1;
		} else if (s[k] == ']' && open > 0) {
			uint32_t was = open - 1;
			open = closing[was];
			closing[was] = (uint32_t)k;
		}
	}
	while (open > 0) {
		uint32_t was = open - 1;
		open = closing[was];
		closing[was] = 0;
	}
	uint32_t paren = 0;
	for (size_t k = n; k-- > from;) {
		if (s[k] == ')' && !literal[k]) {
			paren = (uint32_t)k;
		} else if (s[k] == '(' && k > from && s[k - 1] == ']') {
			closing[k] = paren;
		}
	}
	return closing;
}

/* The emphasis and strike marks of the text of a line from `from` to `to`. */
static void emphasis(const char *s, size_t from, size_t to, uint16_t *st, const bool *literal) {
	struct delim {
		size_t at;
		size_t length;
		char mark;
	} stack[64];
	int depth = 0;
	for (size_t i = from; i < to;) {
		char c = s[i];
		if ((c != '*' && c != '_' && c != '~') || literal[i]) {
			i++;
			continue;
		}
		size_t n = 0;
		while (i + n < to && s[i + n] == c && !literal[i + n]) {
			n++;
		}
		char before = i > from ? s[i - 1] : ' ', after = i + n < to ? s[i + n] : ' ';
		bool white_before = before == ' ' || before == '\t', white_after = after == ' ' || after == '\t';
		bool left = !white_after && (!punctuation(after) || white_before || punctuation(before));
		bool right = !white_before && (!punctuation(before) || white_after || punctuation(after));
		bool open = left, close = right;
		if (c == '_') {
			open = left && (!right || punctuation(before));
			close = right && (!left || punctuation(after));
		}
		if (c == '~' && n != 2) {
			i += n;
			continue;
		}
		size_t remaining = n, at = i;
		while (close && remaining > 0 && depth > 0) {
			int found = -1;
			for (int k = depth - 1; k >= 0; k--) {
				if (stack[k].mark == c) {
					found = k;
					break;
				}
			}
			if (found < 0) {
				break;
			}
			size_t use = MIN(remaining, stack[found].length);
			if (c == '~') {
				use = 2;
			} else if (use > 3) {
				use = 3;
			}
			uint16_t flags = c == '~' ? MS_STRIKE : use >= 3 ? MS_BOLD | MS_ITALIC : use == 2 ? MS_BOLD : MS_ITALIC;
			size_t open_inner = stack[found].at + stack[found].length;   /* the marks used are the ones nearest the words */
			size_t open_marks = open_inner - use;
			for (size_t k = open_marks; k < open_inner; k++) {
				st[k] |= MS_MARK;
			}
			for (size_t k = open_inner; k < at; k++) {
				st[k] |= flags;
			}
			for (size_t k = at; k < at + use; k++) {
				st[k] |= MS_MARK;
			}
			stack[found].length -= use;
			remaining -= use;
			at += use;
			/* What was opened since and is not closed is not an emphasis any more. */
			depth = stack[found].length > 0 ? found + 1 : found;
		}
		if (open && remaining > 0 && depth < 64) {
			stack[depth++] = (struct delim){at, remaining, c};
		}
		i += n;
	}
}

static void style_line(const char *s, size_t n, uint16_t *st) {
	bool *literal = calloc(n + 1, sizeof(bool));
	if (literal == NULL) {
		return;
	}
	size_t at = 0;
	while (at < n && (s[at] == ' ' || s[at] == '\t')) {
		at++;
	}
	uint16_t base = 0;
	/* What the line begins with: a heading, a quote, a list item and its box. */
	size_t hashes = 0;
	while (at + hashes < n && s[at + hashes] == '#') {
		hashes++;
	}
	if (hashes >= 1 && hashes <= 6 && (at + hashes == n || s[at + hashes] == ' ' || s[at + hashes] == '\t')) {
		for (size_t k = at; k < at + hashes; k++) {
			st[k] |= MS_MARK;
		}
		for (size_t k = 0; k < n; k++) {
			st[k] |= (uint16_t)(hashes << 8);
		}
		at += hashes;
	} else {
		size_t quote_end = at;
		while (quote_end < n && s[quote_end] == '>') {
			quote_end++;
			if (quote_end < n && s[quote_end] == ' ') {
				quote_end++;
			}
		}
		if (quote_end > at) {
			for (size_t k = at; k < quote_end; k++) {
				st[k] |= MS_MARK;
			}
			base |= MS_QUOTE;
			at = quote_end;
			while (at < n && s[at] == ' ') {
				at++;
			}
		}
		size_t m = at;
		if (m < n && (s[m] == '-' || s[m] == '*' || s[m] == '+') && (m + 1 == n || s[m + 1] == ' ')) {
			m++;
		} else {
			size_t d = m;
			while (d < n && isdigit((unsigned char)s[d]) && d - m < 9) {
				d++;
			}
			if (d > m && d < n && (s[d] == '.' || s[d] == ')') && (d + 1 == n || s[d + 1] == ' ')) {
				m = d + 1;
			}
		}
		if (m > at) {
			for (size_t k = at; k < m; k++) {
				st[k] |= MS_MARK;
			}
			at = m;
			while (at < n && s[at] == ' ') {
				at++;
			}
			if (at + 2 < n + 0 && s[at] == '[' && at + 2 < n && s[at + 2] == ']' &&
					(s[at + 1] == ' ' || s[at + 1] == 'x' || s[at + 1] == 'X')) {
				for (size_t k = at; k < at + 3; k++) {
					st[k] |= MS_MARK;
				}
				at += 3;
			}
		}
		/* A rule: three or more of one mark and nothing else. */
		size_t r = at;
		while (r < n && (s[r] == '-' || s[r] == '*' || s[r] == '_') && s[r] == s[at]) {
			r++;
		}
		if (r - at >= 3 && r == n && at == 0) {
			for (size_t k = at; k < n; k++) {
				st[k] |= MS_MARK;
			}
		}
	}
	for (size_t k = 0; k < n; k++) {
		st[k] |= base;
	}
	/* Code spans first: nothing inside them is a mark; then links; then emphasis. */
	for (size_t i = at; i < n;) {
		if (s[i] == '\\' && i + 1 < n) {
			st[i] |= MS_MARK;
			literal[i + 1] = true;
			i += 2;
			continue;
		}
		if (s[i] == '`') {
			size_t run = 0;
			while (i + run < n && s[i + run] == '`') {
				run++;
			}
			size_t j = i + run;
			bool closed = false;
			while (j < n) {
				size_t k = 0;
				while (j + k < n && s[j + k] == '`') {
					k++;
				}
				if (k == run) {
					closed = true;
					break;
				}
				j += k > 0 ? k : 1;
			}
			if (closed) {
				for (size_t k = i; k < i + run; k++) {
					st[k] |= MS_MARK;
					literal[k] = true;
				}
				for (size_t k = i + run; k < j; k++) {
					st[k] |= MS_CODE;
					literal[k] = true;
				}
				for (size_t k = j; k < j + run; k++) {
					st[k] |= MS_MARK;
					literal[k] = true;
				}
				i = j + run;
				continue;
			}
			i += run;
			continue;
		}
		i++;
	}
	uint32_t *closing = NULL;
	for (size_t i = at; i < n; i++) {
		bool image = s[i] == '!' && i + 1 < n && s[i + 1] == '[' && !literal[i];
		if ((s[i] != '[' && !image) || literal[i]) {
			continue;
		}
		if (closing == NULL) {
			/* Looked for once for all of them: a line of brackets alone would have each look to its end. */
			closing = closings_find(s, at, n, literal);
			if (closing == NULL) {
				break;
			}
		}
		size_t open = image ? i + 1 : i, close = closing[open];
		if (close == 0 || close + 1 >= n || s[close + 1] != '(') {
			continue;
		}
		size_t paren = close + 2 < n ? closing[close + 1] : 0;
		if (paren == 0) {
			continue;
		}
		for (size_t k = i; k <= open; k++) {
			st[k] |= MS_MARK;
		}
		for (size_t k = open + 1; k < close; k++) {
			st[k] |= MS_LINK;
		}
		st[close] |= MS_MARK;
		st[close + 1] |= MS_MARK;
		for (size_t k = close + 2; k < paren; k++) {
			st[k] |= MS_URL;
			literal[k] = true;
		}
		st[paren] |= MS_MARK;
		i = paren;
	}
	free(closing);
	emphasis(s, at, n, st, literal);
	free(literal);
}

void md_styles(const char *text, size_t length, uint16_t *styles) {
	memset(styles, 0, length * sizeof(*styles));
	for (size_t at = 0; at <= length;) {
		struct line line = line_at(text, length, at);
		style_line(text + line.start, line.end - line.start, styles + line.start);
		if (line.end >= length) {
			break;
		}
		at = line.end + 1;
	}
}

/* --- Setting the block out ------------------------------------------------------------------------------ */

void md_box_free(struct md_box *box) {
	free(box->items);
	memset(box, 0, sizeof(*box));
}

static bool box_push(struct md_box *box, const struct md_item *item) {
	if (box->item_count == box->item_room) {
		size_t room = box->item_room == 0 ? 64 : box->item_room * 2;
		struct md_item *bigger = realloc(box->items, room * sizeof(*bigger));
		if (bigger == NULL) {
			return false;
		}
		box->items = bigger;
		box->item_room = room;
	}
	box->items[box->item_count++] = *item;
	return true;
}

#define NOT_PLAIN (((size_t)-1) >> 1)

struct piece {
	size_t from, length;   /* in the block's text */
	enum md_face face;
	int size;
	uint32_t colour;
	unsigned flags;
	int width64;
	bool space, newline;
	int x64;
};

static struct piece piece_style(const struct md_metrics *m, uint16_t style, uint32_t colour) {
	static const int factor[] = {190, 155, 130, 115, 105, 100};
	int head = (style >> 8) & 7;
	struct piece p = {.colour = colour, .size = m->text_size};
	bool bold = (style & MS_BOLD) != 0, italic = (style & MS_ITALIC) != 0;
	if (head >= 1 && head <= 6) {
		p.size = m->text_size * factor[head - 1] / 100;
		bold = true;
		p.colour = md_colour_heading;
	}
	if ((style & MS_QUOTE) != 0) {
		p.colour = md_colour_quote;
	}
	p.face = bold ? (italic ? MF_BOLD_ITALIC : MF_BOLD) : (italic ? MF_ITALIC : MF_TEXT);
	if ((style & MS_CODE) != 0) {
		p.face = MF_CODE;
		p.size = MAX(6, m->code_size * p.size / MAX(1, m->text_size));
		p.colour = md_colour_code_text;
	}
	if ((style & MS_LINK) != 0) {
		p.colour = md_colour_link;
		p.flags |= MI_UNDERLINE;
	}
	if ((style & MS_STRIKE) != 0) {
		p.flags |= MI_STRIKE;
	}
	if ((style & (MS_MARK | MS_URL)) != 0) {
		p.colour = md_colour_dim;
	}
	return p;
}

/* A row of pieces put on the page at height *y, and *y moved down past it. */
static bool row_emit(struct md_box *box, const struct md_metrics *m, const struct md_live *live, const char *text,
		struct piece *row, size_t count, int *y) {
	int max_h = 0, max_a = 0;
	for (size_t i = 0; i < count; i++) {
		max_h = MAX(max_h, m->line_height(m->context, row[i].face, row[i].size));
		max_a = MAX(max_a, m->ascent(m->context, row[i].face, row[i].size));
	}
	int line_h = max_h + max_h * 18 / 100, baseline = *y + (line_h - max_h) / 2 + max_a;
	bool ok = true;
	for (size_t i = 0; i < count; i++) {
		const struct piece *q = &row[i];
		struct md_item item = {.kind = MI_TEXT, .x = (q->x64 + 32) >> 6, .y = baseline - m->ascent(m->context, q->face, q->size),
			.width = (q->width64 + 32) >> 6, .height = m->line_height(m->context, q->face, q->size), .text = text + q->from,
			.length = q->length, .face = q->face, .size = q->size, .colour = q->colour, .flags = q->flags | MI_EXACT | MI_EDIT,
			.link = -1, .plain = NOT_PLAIN, .source = live->start + q->from};
		ok = box_push(box, &item) && ok;
	}
	*y += line_h;
	return ok;
}

static bool row_add(struct piece **row, size_t *count, size_t *room, const struct piece *p) {
	if (*count == *room) {
		size_t more = *room == 0 ? 16 : *room * 2;
		struct piece *bigger = realloc(*row, more * sizeof(**row));
		if (bigger == NULL) {
			return false;
		}
		*row = bigger;
		*room = more;
	}
	(*row)[(*count)++] = *p;
	return true;
}

/* Whether the byte at `at` of the block is the CR of a CR LF break: it is not set
 * out, so that there is no place for the caret between the two. */
static bool break_cr(const struct md_live *live, size_t at) {
	at += live->start;
	return at + 1 < live->length && live->source[at] == '\r' && live->source[at + 1] == '\n';
}

/* The block as prose: words wrapped at spaces, every blank kept, the marks dim. */
static bool prose_box(const struct md_live *live, const struct md_metrics *m, int width, uint32_t colour, struct md_box *box) {
	const char *text = live->source + live->start;
	size_t n = live->end - live->start;
	uint16_t *styles = calloc(n + 1, sizeof(*styles));
	if (styles == NULL) {
		return false;
	}
	md_styles(text, n, styles);
	struct piece *row = NULL;
	size_t row_count = 0, row_room = 0;
	int y = 0, avail64 = MAX(1, width) * 64, pen64 = 0;
	bool has_word = false, ok = true;
	for (size_t at = 0; ok;) {
		struct piece p;
		bool end = at >= n;
		if (!end && break_cr(live, at)) {
			at++;
			continue;
		}
		if (!end && text[at] == '\n') {
			p = (struct piece){.from = at, .length = 1, .newline = true};
			at++;
		} else if (!end) {
			/* The next piece: a run of blanks or a word, in one style. */
			bool blank_run = text[at] == ' ' || text[at] == '\t';
			size_t j = at + 1;
			while (j < n && text[j] != '\n' && !break_cr(live, j) &&
					((text[j] == ' ' || text[j] == '\t') == blank_run) && styles[j] == styles[at]) {
				j++;
			}
			while (j < n && ((unsigned char)text[j] & 0xc0) == 0x80) {
				j++;
			}
			p = piece_style(m, styles[at], colour);
			p.from = at;
			p.length = j - at;
			p.space = blank_run;
			p.width64 = m->width64(m->context, p.face, p.size, text + at, j - at);
			at = j;
		}
		if (end || p.newline) {
			if (row_count == 0) {
				/* A row with nothing in it still has a place for the caret, as high as the text. */
				size_t where = end ? n : at - 1;
				where -= where > 0 && break_cr(live, where - 1);
				struct piece empty = piece_style(m, n > 0 ? styles[MIN(where, n - 1)] : 0, colour);
				empty.from = where;
				ok = row_add(&row, &row_count, &row_room, &empty) && ok;
			}
			ok = row_emit(box, m, live, text, row, row_count, &y) && ok;
			row_count = 0;
			pen64 = 0;
			has_word = false;
			if (end) {
				break;
			}
			continue;
		}
		if (!p.space && has_word && pen64 + p.width64 > avail64) {
			/* The word does not fit: the row ends before it (the blanks before it stay at its end). */
			ok = row_emit(box, m, live, text, row, row_count, &y) && ok;
			row_count = 0;
			pen64 = 0;
			has_word = false;
		}
		/* A word wider than the column is cut where the row ends. */
		while (ok && !p.space && p.width64 > avail64 - pen64 && p.length > 1) {
			size_t cut = 0;
			int used = 0;
			for (size_t k = 0; k < p.length;) {
				size_t next = k + 1;
				while (next < p.length && ((unsigned char)text[p.from + next] & 0xc0) == 0x80) {
					next++;
				}
				int w = m->width64(m->context, p.face, p.size, text + p.from, next);
				if (w > avail64 - pen64 && cut > 0) {
					break;
				}
				cut = next;
				used = w;
				k = next;
				if (w > avail64 - pen64) {
					break;
				}
			}
			if (cut >= p.length) {
				break;
			}
			struct piece head = p;
			head.length = cut;
			head.width64 = used;
			head.x64 = pen64;
			ok = row_add(&row, &row_count, &row_room, &head) && row_emit(box, m, live, text, row, row_count, &y) && ok;
			row_count = 0;
			pen64 = 0;
			has_word = false;
			p.from += cut;
			p.length -= cut;
			p.width64 = p.width64 > used ? p.width64 - used : 1; /* not measured again: it may be long */
		}
		p.x64 = pen64;
		ok = row_add(&row, &row_count, &row_room, &p) && ok;
		pen64 += p.width64;
		has_word = has_word || !p.space;
	}
	box->height = y;
	free(row);
	free(styles);
	return ok;
}

/* The block as it is, in the code font: the lines cut at the width, a fence's lines dim, code coloured. */
static bool mono_box(const struct md_live *live, const struct md_metrics *m, int width, struct md_box *box) {
	const char *text = live->source + live->start;
	size_t n = live->end - live->start;
	enum md_face face = MF_CODE;
	int size = m->code_size, cell64 = MAX(1, m->width64(m->context, face, size, "0", 1));
	int pad = m->text_size * 7 / 10, columns = MAX(1, ((width - 2 * pad) * 64) / cell64);
	int line_h = m->line_height(m->context, face, size), ascent = m->ascent(m->context, face, size);
	line_h += line_h * 12 / 100;
	int y = pad;
	/* The language, from the opening fence. */
	const struct lang *lang = NULL;
	char mark;
	struct line first = line_at(text, n, 0);
	bool fenced = n > 0 && fence_of(text, first, &mark) > 0;
	if (fenced) {
		char info[40];
		size_t k = 0, at = skip_blanks(text, first, 3);
		while (at < first.end && (text[at] == '`' || text[at] == '~')) {
			at++;
		}
		while (at < first.end && text[at] == ' ') {
			at++;
		}
		for (; at < first.end && k + 1 < sizeof(info); at++) {
			info[k++] = text[at];
		}
		info[k] = '\0';
		lang = md_lang_for_info(info);
	}
	if (!box_push(box, &(struct md_item){.kind = MI_RECT, .x = 0, .y = 0, .width = width, .height = 0,
			.colour = md_colour_code_back, .flags = MI_ROUND | MI_EDIT, .link = -1, .plain = NOT_PLAIN, .source = live->start})) {
		return false;
	}
	uint8_t state = 0;
	size_t line_number = 0, last_line = 0;
	for (size_t at = 0; at <= n; line_number++) {
		struct line line = line_at(text, n, at);
		size_t line_length = line.end - line.start;
		line_length -= line_length > 0 && break_cr(live, line.end - 1);
		bool is_fence_line = fenced && (line_number == 0 || (line.end >= n && fence_of(text, line, &mark) > 0));
		/* Zeroed: C_NORMAL is 0, and past line_max nothing is coloured. */
		uint8_t *classes = line_length > 0 ? calloc(line_length, 1) : NULL;
		if (lang != NULL && !is_fence_line && classes != NULL) {
			state = lang_line(lang, state, text + line.start, MIN(line_length, (size_t)line_max), classes);
		}
		size_t done = 0;
		do {
			size_t row_end = done, cols = 0;
			while (row_end < line_length && cols < (size_t)columns) {
				row_end++;
				while (row_end < line_length && ((unsigned char)text[line.start + row_end] & 0xc0) == 0x80) {
					row_end++;
				}
				cols++;
			}
			int x64 = pad * 64;
			if (row_end == done) {
				/* An empty line: a place for the caret. */
				box_push(box, &(struct md_item){.kind = MI_TEXT, .x = pad, .y = y, .width = 0, .height = line_h, .text = "",
					.length = 0, .face = face, .size = size, .colour = md_colour_dim, .flags = MI_EXACT | MI_EDIT, .link = -1,
					.plain = NOT_PLAIN, .source = live->start + line.start + done});
			}
			for (size_t i = done; i < row_end;) {
				size_t j = i;
				uint8_t class = classes != NULL ? classes[i] : C_NORMAL;
				size_t chars = 0;
				while (j < row_end && (classes != NULL ? classes[line.start == 0 ? j : j] : C_NORMAL) == class) {
					j++;
					chars += ((unsigned char)text[line.start + j - 1] & 0xc0) != 0x80;
				}
				struct md_item item = {.kind = MI_TEXT, .x = (x64 + 32) >> 6, .y = y + (line_h - m->line_height(m->context, face, size)) / 2,
					.width = (int)((chars * (size_t)cell64 + 32) >> 6), .height = m->line_height(m->context, face, size),
					.text = text + line.start + i, .length = j - i, .face = face, .size = size,
					.colour = is_fence_line ? md_colour_dim : lang != NULL ? token_colour[class] : colour_text,
					.flags = MI_EXACT | MI_EDIT, .link = -1, .plain = NOT_PLAIN, .source = live->start + line.start + i};
				box_push(box, &item);
				x64 += (int)chars * cell64;
				i = j;
			}
			y += line_h;
			done = row_end;
		} while (done < line_length);
		free(classes);
		(void)ascent;
		last_line = line.end;
		if (line.end >= n) {
			break;
		}
		at = line.end + 1;
	}
	(void)last_line;
	y += pad;
	box->items[0].height = y;
	box->height = y;
	return true;
}

bool md_live_box(const struct md_live *live, const struct md_metrics *metrics, int width, uint32_t colour,
		struct md_box *box) {
	memset(box, 0, sizeof(*box));
	bool ok = live->kind == ML_MONO ? mono_box(live, metrics, width, box) : prose_box(live, metrics, width, colour, box);
	if (!ok) {
		md_box_free(box);
	}
	return ok;
}

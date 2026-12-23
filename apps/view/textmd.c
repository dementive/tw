/*
 * A Markdown file as a page: beside the text being edited, or edited on the
 * page itself, and the help with writing one (lists, marks, links).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "say.h"
#include "text_parts.h"

/* --- Markdown: the page beside the text, and help with the writing --- */

/* The line a place in the page's text is in, and where a line begins in it. */
size_t textmd_line_of(const struct text *t, size_t offset) {
	size_t line = 0;
	for (size_t i = 0; i < offset && i < t->md_text_length; i++) {
		line += t->md_text[i] == '\n';
	}
	return line;
}

size_t textmd_offset_of_line(const struct text *t, size_t line) {
	size_t at = 0;
	for (; line > 0 && at < t->md_text_length; at++) {
		line -= t->md_text[at] == '\n';
	}
	return at;
}

/* A Markdown file is read whole and set out as a page (not beyond md_max). The text is kept as the editor
 * will have it, so that a line of one is a line of the other. */
void textmd_attach(struct text *t) {
	bool markdown = !t->hex && t->lang != NULL && strcmp(lang_name(t->lang), "Markdown") == 0 && t->size <= (size_t)md_max;
	char *data = markdown ? malloc(t->size + 1) : NULL;
	size_t got = data != NULL ? text_read(t, 0, data, t->size) : 0;
	if (data == NULL || got != t->size) {
		free(data);
		mdview_close(t->md);
		t->md = NULL;
		free(t->md_text);
		t->md_text = NULL;
		return;
	}
	size_t from = t->bom, used = 0, breaks = 0, crlf = 0;
	for (size_t i = from; i < got; i++) {
		if (data[i] == '\n') {
			breaks++;
			crlf += i > from && data[i - 1] == '\r';
		}
	}
	bool strip = breaks > 0 && crlf == breaks;
	char *plain = malloc(got + 1);
	for (size_t i = from; plain != NULL && i < got; i++) {
		if (!(strip && data[i] == '\r' && i + 1 < got && data[i + 1] == '\n')) {
			plain[used++] = data[i];
		}
	}
	free(data);
	if (plain == NULL) {
		return;
	}
	plain[used] = '\0';
	bool ok = t->md != NULL ? mdview_reload(t->md, plain, used) : (t->md = mdview_open(t->path, plain, used)) != NULL;
	if (!ok) {
		free(plain);
		mdview_close(t->md);
		t->md = NULL;
		free(t->md_text);
		t->md_text = NULL;
		return;
	}
	free(t->md_text);
	t->md_text = plain;
	t->md_text_length = used;
}

bool textmd_is(const struct text *t) {
	return t->lang != NULL && strcmp(lang_name(t->lang), "Markdown") == 0;
}

/* Makes the page from what is in the buffer now, and shows the block the caret is in. */
void textmd_preview_sync(struct text *t) {
	if (t->buf == NULL || t->md == NULL) {
		return;
	}
	if (t->preview_rev != buffer_revision(t->buf)) {
		size_t length = buffer_length(t->buf);
		char *text = length <= (size_t)md_max ? buffer_text(t->buf, 0, length) : NULL;
		if (text != NULL) {
			mdview_reload(t->md, text, length);
			free(text);
			t->preview_line = (size_t)-1;
			t->preview_rev = buffer_revision(t->buf);
		}
		/* Else it stays as it was, too much for a page: a task's box is where it was then (textmd_task_toggle()). */
	}
	size_t line = buffer_line_of(t->buf, t->caret);
	if (line != t->preview_line) {
		t->preview_line = line;
		mdview_reveal_source(t->md, t->caret);
	}
}

/* A click on the box of a task in the page: the box in the text is ticked or not. */
void textmd_task_toggle(struct text *t, size_t offset) {
	char now = buffer_at(t->buf, offset);
	/* The page may be of an earlier text: only what is still a box is one. */
	if (t->preview_rev != buffer_revision(t->buf) || offset == 0 ||
			buffer_at(t->buf, offset - 1) != '[' || buffer_at(t->buf, offset + 1) != ']' ||
			(now != ' ' && now != 'x' && now != 'X')) {
		return;
	}
	size_t caret;
	buffer_break(t->buf);
	if (buffer_replace(t->buf, offset, 1, now == ' ' ? "x" : " ", 1, &caret)) {
		edit_changed(t, offset);
	}
	buffer_break(t->buf);
	core_redraw();
}

/* The page made from the buffer, with the block the caret is in as it is written. */
void textmd_live_sync(struct text *t) {
	if (t->buf == NULL || t->md == NULL) {
		return;
	}
	if (t->preview_rev != buffer_revision(t->buf)) {
		size_t length = buffer_length(t->buf);
		char *text = length <= (size_t)md_max * 2 ? buffer_text(t->buf, 0, length) : NULL;
		bool made = text != NULL && mdview_live_set(t->md, text, length, t->caret, t->anchor);
		free(text);
		if (made) {
			t->preview_rev = buffer_revision(t->buf);
		} else {
			/* The source instead: a page left as it was would not show what is typed. */
			t->source_mode = true;
			mdview_live_off(t->md);
			edit_notice(t, "Too much for a page: showing the source");
			say("edit source");
		}
	} else {
		mdview_live_set(t->md, NULL, 0, t->caret, t->anchor);
	}
}

/* Up and Down by a row of the page, or by a screenful. */
void textmd_live_vertical(struct text *t, int direction, int distance, bool extend) {
	textmd_live_sync(t);
	size_t to;
	if (mdview_live_vertical(t->md, direction, distance, &to)) {
		t->caret = to;
	} else {
		t->caret = direction < 0 ? 0 : buffer_length(t->buf);
		mdview_live_column_reset(t->md);
	}
	if (!extend) {
		t->anchor = t->caret;
	}
	buffer_break(t->buf);
	edit_reveal(t);
	core_redraw();
}

/* Home and End: the start and the end of the row of the page the caret is on. */
void textmd_live_row_edge(struct text *t, bool end, bool extend) {
	textmd_live_sync(t);
	size_t start, stop;
	if (mdview_live_row_bounds(t->md, &start, &stop)) {
		t->caret = end ? stop : start;
		if (!extend) {
			t->anchor = t->caret;
		}
	}
	buffer_break(t->buf);
	edit_reveal(t);
	core_redraw();
}

bool textmd_live_button(struct text *t, int x, int y, unsigned button, bool pressed, unsigned mods) {
	if (button != BTN_LEFT) {
		return false;
	}
	if (!pressed) {
		t->selecting = false;
		return true;
	}
	textmd_live_sync(t);
	if ((mods & WIN_CTRL) != 0 && mdview_follow_link_at(t->md, x, y)) {
		return true;
	}
	size_t task;
	if (mdview_task_at(t->md, x, y, &task)) {
		textmd_task_toggle(t, task);
		return true;
	}
	size_t at = mdview_live_offset_at(t->md, x, y);
	long long now = text_now_ms();
	bool again = t->click_time != 0 && now - t->click_time < 450;
	t->clicks = again && at == t->click_at ? MIN(t->clicks + 1, 3) : 1;
	t->click_time = now;
	t->click_at = at;
	if (t->clicks == 2) {
		edit_select_word(t, at);
	} else if (t->clicks == 3) {
		edit_select_line(t, at);
	} else if ((mods & WIN_SHIFT) != 0) {
		t->caret = at;
	} else {
		t->caret = t->anchor = at;
	}
	t->selecting = true;
	t->want_col = -1;
	mdview_live_column_reset(t->md);
	buffer_break(t->buf);
	edit_reveal(t);
	core_redraw();
	return true;
}

void textmd_live_motion(struct text *t, int x, int y) {
	if (!t->text_cursor) {
		t->text_cursor = true;
		core_cursor(WIN_CURSOR_TEXT);
	}
	if (t->selecting) {
		textmd_live_sync(t);
		if (y < 0) {
			mdview_scroll(t->md, -40, false);
		} else if (y > t->last_height - status_height) {
			mdview_scroll(t->md, 40, false);
		}
		t->caret = mdview_live_offset_at(t->md, x, y);
		core_redraw();
	}
}

/* What begins a line of a list or a quote: how far in, how long it is, what it is. */
struct marker {
	size_t indent;       /* blanks before it */
	size_t length;       /* from the start of the line to where the words begin */
	bool ordered, task, quote, empty;
	long number;
	char bullet;         /* - * + or the ) . of a number */
};

static bool line_marker(struct text *t, size_t line, struct marker *m) {
	size_t start = buffer_line_start(t->buf, line), end = buffer_line_end(t->buf, line), at = start;
	*m = (struct marker){0};
	while (at < end && (buffer_at(t->buf, at) == ' ' || buffer_at(t->buf, at) == '\t')) {
		at++;
	}
	m->indent = at - start;
	size_t after_indent = at;
	while (at < end && buffer_at(t->buf, at) == '>') {
		m->quote = true;
		at++;
		if (at < end && buffer_at(t->buf, at) == ' ') {
			at++;
		}
	}
	size_t quote_end = at;
	char c = at < end ? buffer_at(t->buf, at) : 0;
	if ((c == '-' || c == '*' || c == '+') && at + 1 < end + 1 && (at + 1 == end || buffer_at(t->buf, at + 1) == ' ')) {
		m->bullet = c;
		at++;
		if (at < end) {
			at++;
		}
	} else if (isdigit((unsigned char)c)) {
		size_t digits = at;
		long number = 0;
		while (digits < end && isdigit((unsigned char)buffer_at(t->buf, digits)) && digits - at < 9) {
			number = number * 10 + (buffer_at(t->buf, digits) - '0');
			digits++;
		}
		char d = digits < end ? buffer_at(t->buf, digits) : 0;
		if ((d == '.' || d == ')') && (digits + 1 == end || buffer_at(t->buf, digits + 1) == ' ')) {
			m->ordered = true;
			m->number = number;
			m->bullet = d;
			at = digits + 1;
			if (at < end) {
				at++;
			}
		}
	}
	if (m->bullet == 0 && !m->quote) {
		return false;
	}
	if (m->bullet == 0) {
		at = quote_end; /* only a quote */
	} else if (at + 2 < end + 1 && buffer_at(t->buf, at) == '[' && at + 2 < end && buffer_at(t->buf, at + 2) == ']' &&
			(buffer_at(t->buf, at + 1) == ' ' || buffer_at(t->buf, at + 1) == 'x' || buffer_at(t->buf, at + 1) == 'X') &&
			(at + 3 == end || buffer_at(t->buf, at + 3) == ' ')) {
		m->task = true;
		at += 3;
		if (at < end) {
			at++;
		}
	}
	(void)after_indent;
	m->length = at - start;
	m->empty = at >= end;
	return true;
}

/* Return in a list or a quote: the next line has its marker (a number one more, a box not ticked); Return on a marker
 * with nothing after it takes the marker away. False if the line is not one, or the caret is not after its marker. */
bool textmd_continue_list(struct text *t) {
	size_t from, to;
	edit_selection(t, &from, &to);
	if (from != to) {
		return false;
	}
	size_t line = buffer_line_of(t->buf, from), start = buffer_line_start(t->buf, line);
	struct marker m;
	if (!line_marker(t, line, &m) || from < start + m.length) {
		return false;
	}
	if (m.empty && from == buffer_line_end(t->buf, line)) {
		buffer_break(t->buf);
		edit_delete_range(t, start, from);
		buffer_break(t->buf);
		return true;
	}
	char text[400];
	size_t used = 0;
	text[used++] = '\n';
	for (size_t i = 0; i < m.indent && used < 120; i++) {
		text[used++] = buffer_at(t->buf, start + i);
	}
	size_t at = start + m.indent;
	while (at < start + m.length && buffer_at(t->buf, at) == '>' && used < 200) {
		text[used++] = '>';
		at++;
		if (buffer_at(t->buf, at) == ' ') {
			text[used++] = ' ';
			at++;
		}
	}
	if (m.bullet != 0) {
		if (m.ordered) {
			used += (size_t)snprintf(text + used, sizeof(text) - used, "%ld%c ", m.number + 1, m.bullet);
		} else {
			used += (size_t)snprintf(text + used, sizeof(text) - used, "%c ", m.bullet);
		}
		if (m.task) {
			used += (size_t)snprintf(text + used, sizeof(text) - used, "[ ] ");
		}
	}
	buffer_break(t->buf);
	edit_insert(t, text, used);
	buffer_break(t->buf);
	return true;
}

/* Tab and Shift+Tab on a line of a list: the whole line one level in or out, the caret staying where it is in its words. */
bool textmd_indent_list_line(struct text *t, bool back) {
	size_t from, to;
	edit_selection(t, &from, &to);
	if (from != to) {
		return false;
	}
	size_t line = buffer_line_of(t->buf, from), start = buffer_line_start(t->buf, line);
	struct marker m;
	if (!line_marker(t, line, &m) || m.bullet == 0) {
		return false;
	}
	size_t caret;
	char unit[16];
	size_t used = edit_indent_unit(t, unit, 0);
	if (!back) {
		if (buffer_replace(t->buf, start, 0, unit, used, &caret)) {
			t->caret = t->anchor = from + used;
		}
	} else {
		size_t take = 0;
		if (buffer_at(t->buf, start) == '\t') {
			take = 1;
		} else {
			while (take < (size_t)t->indent_width && buffer_at(t->buf, start + take) == ' ') {
				take++;
			}
		}
		if (take == 0 || !buffer_replace(t->buf, start, take, "", 0, &caret)) {
			return true;
		}
		t->caret = t->anchor = from >= start + take ? from - take : start;
	}
	buffer_break(t->buf);
	edit_changed(t, start);
	edit_reveal(t);
	core_redraw();
	return true;
}

/* Ctrl+B, Ctrl+I: the selection between marks (or taken out of them); with none, a pair of marks and the caret between. */
void textmd_wrap_selection(struct text *t, const char *mark) {
	size_t from, to, caret, n = strlen(mark);
	edit_selection(t, &from, &to);
	if (from == to) {
		char pair[16];
		snprintf(pair, sizeof(pair), "%s%s", mark, mark);
		buffer_break(t->buf);
		if (buffer_replace(t->buf, from, 0, pair, 2 * n, &caret)) {
			t->caret = t->anchor = from + n;
			edit_changed(t, from);
		}
		buffer_break(t->buf);
		return;
	}
	bool wrapped = from >= n && to + n <= buffer_length(t->buf);
	for (size_t i = 0; wrapped && i < n; i++) {
		wrapped = buffer_at(t->buf, from - n + i) == mark[i] && buffer_at(t->buf, to + i) == mark[i];
	}
	char *chosen = buffer_text(t->buf, from, to - from);
	if (chosen == NULL) {
		return;
	}
	buffer_break(t->buf);
	buffer_group_begin(t->buf);
	if (wrapped) {
		buffer_replace(t->buf, to, n, "", 0, &caret);
		buffer_replace(t->buf, from - n, n, "", 0, &caret);
		t->anchor = from - n;
		t->caret = to - n;
	} else {
		char *joined = NULL;
		if (asprintf(&joined, "%s%s%s", mark, chosen, mark) >= 0) {
			buffer_replace(t->buf, from, to - from, joined, strlen(joined), &caret);
			free(joined);
			t->anchor = from + n;
			t->caret = to + n;
		}
	}
	buffer_group_end(t->buf);
	free(chosen);
	edit_changed(t, from);
	buffer_break(t->buf);
	edit_reveal(t);
	core_redraw();
}

/* Ctrl+K: the selection (or nothing) as the words of a link, the address ready to be typed over. */
void textmd_make_link(struct text *t, const char *url, bool select_url) {
	size_t from, to, caret;
	edit_selection(t, &from, &to);
	char *chosen = buffer_text(t->buf, from, to - from);
	char *joined = NULL;
	if (chosen == NULL || asprintf(&joined, "[%s](%s)", chosen, url) < 0) {
		free(chosen);
		return;
	}
	buffer_break(t->buf);
	if (buffer_replace(t->buf, from, to - from, joined, strlen(joined), &caret)) {
		size_t words = to - from, address = from + 1 + words + 2;
		if (select_url) {
			t->anchor = address;
			t->caret = address + strlen(url);
		} else {
			t->anchor = t->caret = from + 1 + words;
		}
		edit_changed(t, from);
	}
	buffer_break(t->buf);
	free(chosen);
	free(joined);
	edit_reveal(t);
	core_redraw();
}

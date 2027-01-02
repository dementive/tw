#include <stdlib.h>
#include <string.h>

#include "row.h"

struct dot {
	uint32_t code;
	struct VTermPen pen;
	uint32_t extra[2];
	uint32_t *tail;
};

static size_t stride(enum layout kind) {
	return kind == ascii ? 1 : kind == unicode ? sizeof(uint32_t) : sizeof(struct dot);
}

static struct text_run *styles(const struct line *l) {
	return (struct text_run *)(l->data + l->capacity * stride(l->layout));
}

const struct text_run *line_styles(const struct line *l) {
	return l && l->runs ? styles(l) : NULL;
}

size_t line_bytes(const struct line *l) {
	size_t size = sizeof(*l) + l->capacity * stride(l->layout) + l->reserved * sizeof(struct text_run);
	if (l->tails) {
		const struct dot *cells = (const struct dot *)l->data;
		for (int i = 0; i < l->cols; i++) {
			if (cells[i].tail) {
				size += (VTERM_MAX_CHARS_PER_CELL - 3) * sizeof(uint32_t);
			}
		}
	}
	return size;
}

static void release(struct line *l, int from) {
	if (l->tails) {
		struct dot *cells = (struct dot *)l->data;
		for (int i = from; i < l->cols; i++) {
			free(cells[i].tail);
			cells[i].tail = NULL;
		}
	}
}

void line_free(struct line *l) {
	if (l) {
		release(l, 0);
		free(l);
	}
}

void line_clear(struct line **slot) {
	struct line *l = *slot;
	if (!l) {
		return;
	}
	/* Don't let one big or richly formatted line pin storage as it
	 * circles through a history of short lines. */
	if (l->layout == rich || (l->reserved > 8 && l->runs < l->reserved / 4) ||
			l->capacity > 1024 || (l->cols < l->capacity / 4 && l->capacity > 64)) {
		line_free(l);
		*slot = NULL;
	} else {
		l->cols = l->runs = 0;
		l->wraps = l->prompt = false;
	}
}

static uint32_t code(const struct line *l, int i) {
	if (l->layout == ascii) {
		return l->data[i];
	}
	if (l->layout == unicode) {
		return ((const uint32_t *)l->data)[i];
	}
	return ((const struct dot *)l->data)[i].code;
}

void line_cut(struct line *l, int cols) {
	if (!l || l->cols <= cols) {
		return;
	}
	if (cols && code(l, cols) == UINT32_MAX) {
		cols--;
	}
	release(l, cols);
	l->cols = cols;
	while (l->runs && styles(l)[l->runs - 1].start >= cols) {
		l->runs--;
	}
	if (l->runs && styles(l)[l->runs - 1].end > cols) {
		styles(l)[l->runs - 1].end = cols;
	}
}

VTermScreenCell line_cell(const struct line *l, int col, const struct VTermPen *normal) {
	VTermScreenCell c = {.width = 1};
	const struct VTermPen *p = normal;
	if (l && col < l->cols) {
		c.chars[0] = code(l, col);
		if (col + 1 < l->cols && code(l, col + 1) == UINT32_MAX) {
			c.width = 2;
		}
		if (l->layout == rich) {
			const struct dot *d = (const struct dot *)l->data + col;
			p = &d->pen;
			memcpy(c.chars + 1, d->extra, sizeof(d->extra));
			if (d->tail) {
				memcpy(c.chars + 3, d->tail, sizeof(c.chars) - 3 * sizeof(uint32_t));
			}
		} else if (l->runs) {
			const struct text_run *r = styles(l);
			for (int i = 0; i < l->runs; i++) {
				if (col >= r[i].start && col < r[i].end) {
					p = &r[i].pen;
					break;
				}
			}
		}
	}
	c.fg = p->fg;
	c.bg = p->bg;
	c.attrs = p->attrs;
	return c;
}

/* Keep the tail aligned, including after a gap. Grow by at least half
 * on fragmented writes, while a complete run needs just one allocation. */
static struct line *reserve(struct line **slot, int end, enum layout kind, int runs) {
	struct line *l = *slot;
	int old = l ? l->capacity : 0;
	int cap = old;
	if (end > old) {
		cap = end > old + old / 2 ? end : old + old / 2;
		cap = cap > UINT16_MAX - 3 ? UINT16_MAX : (cap + 3) & ~3;
	}
	if (kind == ascii && cap == UINT16_MAX) {
		kind = unicode;
	}
	int count = l ? l->reserved : 0;
	if (runs > count) {
		count = count ? count * 2 : 2;
	}
	size_t bytes = sizeof(*l) + cap * stride(kind) + count * sizeof(struct text_run);
	struct line *next = realloc(l, bytes);
	if (!next) {
		abort();
	}
	if (!old) {
		*next = (struct line){0};
	}
	*slot = next;
	if (next->runs) {
		memmove(next->data + cap * stride(kind), styles(next), next->runs * sizeof(struct text_run));
	}
	if (next->layout == ascii && kind == unicode) {
		for (int i = next->cols - 1; i >= 0; i--) {
			((uint32_t *)next->data)[i] = next->data[i];
		}
	}
	next->capacity = cap;
	next->reserved = count;
	next->layout = kind;
	return next;
}

static struct dot *expand(struct line **slot, int end, const struct VTermPen *normal) {
	struct line *l = *slot;
	if (!l || l->layout != rich) {
		struct line *next = NULL;
		int n = l ? l->cols : 0;
		reserve(&next, n > end ? n : end, rich, 0);
		struct dot *cells = (struct dot *)next->data;
		for (int i = 0; i < n; i++) {
			VTermScreenCell c = line_cell(l, i, normal);
			cells[i] = (struct dot){.code = c.chars[0], .pen = {c.attrs, c.fg, c.bg}};
		}
		next->cols = n;
		if (l) {
			next->wraps = l->wraps;
			next->prompt = l->prompt;
			free(l);
		}
		*slot = l = next;
	} else if (end > l->capacity) {
		l = reserve(slot, end, rich, 0);
	}
	struct dot *cells = (struct dot *)l->data;
	return cells;
}

static void clear_code(struct line *l, int col) {
	if (l->layout == rich) {
		struct dot *d = (struct dot *)l->data + col;
		free(d->tail);
		*d = (struct dot){.pen = d->pen};
	} else {
		((uint32_t *)l->data)[col] = 0;
	}
}

/* Only overlapping style edits need random access. Adjacent writes with
 * the same pen extend one run, even across input buffers. */
static struct line *prepare(struct line **slot, int col, int end, enum layout kind,
		const struct VTermPen *pen, const struct VTermPen *normal) {
	struct line *l = *slot;
	if (l && l->layout != ascii) {
		if (col && col < l->cols && code(l, col) == UINT32_MAX) {
			clear_code(l, col - 1);
		}
		if (end < l->cols && code(l, end) == UINT32_MAX) {
			clear_code(l, end);
		}
		if (l->layout > kind) {
			kind = l->layout;
		}
	}
	int runs = l ? l->runs : 0;
	bool styled = memcmp(pen, normal, sizeof(*pen)) != 0;
	const struct text_run *last = runs ? styles(l) + runs - 1 : NULL;
	bool extend = styled && last && last->end == col && !memcmp(&last->pen, pen, sizeof(*pen));
	if (kind == rich || (last && col < last->end) || (styled && !extend && runs == 32)) {
		struct dot *cells = expand(slot, end, normal);
		l = *slot;
		if (l->tails) {
			for (int i = col; i < end && i < l->cols; i++) {
				free(cells[i].tail);
			}
		}
		while (l->cols < col) {
			cells[l->cols++] = (struct dot){.pen = *normal};
		}
		for (int i = col; i < end; i++) {
			cells[i] = (struct dot){.pen = *pen};
		}
		if (l->cols < end) {
			l->cols = end;
		}
		return l;
	}
	int needed = runs + (styled && !extend);
	if (!l || end > l->capacity || kind != l->layout || needed > l->reserved) {
		l = reserve(slot, end, kind, needed);
	}
	if (col > l->cols) {
		size_t step = stride(l->layout);
		memset(l->data + l->cols * step, 0, (col - l->cols) * step);
	}
	if (extend) {
		styles(l)[runs - 1].end = end;
	} else if (styled) {
		styles(l)[l->runs++] = (struct text_run){col, end, *pen};
	}
	if (end > l->cols) {
		l->cols = end;
	}
	return l;
}

/* A plain insert or delete shifts just the written part of the row.
 * Columns after it are already blank, including the vacated suffix. */
bool line_shift(struct line **slot, int col, int cols, int right) {
	struct line *l = *slot;
	if (!l || col >= l->cols) {
		return true;
	}
	if (l->layout != ascii || l->runs) {
		return false;
	}
	if (right > 0) {
		int n = l->cols - col - right;
		if (n > 0) {
			memmove(l->data + col, l->data + col + right, n);
		}
		l->cols = col + (n > 0 ? n : 0);
	} else {
		int end = l->cols - right;
		if (end > cols) {
			end = cols;
		}
		if (end > l->capacity) {
			l = reserve(slot, end, ascii, 0);
		}
		size_t step = stride(l->layout);
		memmove(l->data + (col - right) * step, l->data + col * step, (end - col + right) * step);
		memset(l->data + col * step, 0, -right * step);
		l->cols = end;
	}
	return true;
}

void line_blank(struct line **slot, int col, int end, const struct VTermPen *pen,
		const struct VTermPen *normal) {
	struct line *l = prepare(slot, col, end, ascii, pen, normal);
	if (l->layout != rich) {
		size_t step = stride(l->layout);
		memset(l->data + col * step, 0, (end - col) * step);
	}
}

void line_write(struct line **slot, int col, const char *bytes, int n, const struct VTermPen *pen,
		const struct VTermPen *normal) {
	struct line *l = *slot;
	/* A recycled row usually has room for the entire next line. */
	if (l && !l->runs && l->layout == ascii && col <= l->cols && col + n <= l->capacity &&
			!memcmp(pen, normal, sizeof(*pen))) {
		memcpy(l->data + col, bytes, n);
		if (col + n > l->cols) {
			l->cols = col + n;
		}
		return;
	}
	l = prepare(slot, col, col + n, ascii, pen, normal);
	if (l->layout == ascii) {
		memcpy(l->data + col, bytes, n);
	} else if (l->layout == unicode) {
		uint32_t *text = (uint32_t *)l->data + col;
		for (int i = 0; i < n; i++) {
			text[i] = bytes[i];
		}
	} else {
		struct dot *cells = (struct dot *)l->data + col;
		for (int i = 0; i < n; i++) {
			cells[i].code = bytes[i];
		}
	}
}

void line_codes(struct line **slot, int col, const uint32_t *chars, int n, int width,
		const struct VTermPen *pen, const struct VTermPen *normal) {
	struct line *l = prepare(slot, col, col + n * width, unicode, pen, normal);
	if (l->layout == rich) {
		struct dot *cells = (struct dot *)l->data + col;
		for (int i = 0; i < n; i++) {
			cells[i * width].code = chars[i];
			if (width == 2) {
				cells[i * width + 1].code = UINT32_MAX;
			}
		}
	} else {
		uint32_t *text = (uint32_t *)l->data + col;
		if (width == 1) {
			memcpy(text, chars, n * sizeof(*text));
		} else {
			for (int i = 0; i < n; i++) {
				text[2 * i] = chars[i];
				text[2 * i + 1] = UINT32_MAX;
			}
		}
	}
}

void line_put(struct line **slot, int col, const VTermScreenCell *c, const struct VTermPen *normal) {
	struct VTermPen pen = {c->attrs, c->fg, c->bg};
	enum layout kind = c->chars[1] ? rich : (c->width == 2 || c->chars[0] > 127) ? unicode : ascii;
	struct line *l = *slot;
	/* Appending a cluster touches no old glyph or style boundary. */
	if (l && l->layout == rich && col == l->cols && !c->chars[3] && col + c->width <= l->capacity) {
		struct dot *d = (struct dot *)l->data + col;
		*d = (struct dot){.code = c->chars[0], .pen = pen, .extra = {c->chars[1], c->chars[2]}};
		if (c->width == 2) {
			d[1] = (struct dot){.code = UINT32_MAX, .pen = pen};
		}
		l->cols += c->width;
		return;
	}
	l = prepare(slot, col, col + c->width, kind, &pen, normal);
	if (l->layout == ascii) {
		l->data[col] = c->chars[0];
	} else if (l->layout == unicode) {
		uint32_t *text = (uint32_t *)l->data + col;
		text[0] = c->chars[0];
		if (c->width == 2) {
			text[1] = UINT32_MAX;
		}
	} else {
		struct dot *d = (struct dot *)l->data + col;
		d->code = c->chars[0];
		if (c->width == 2) {
			d[1].code = UINT32_MAX;
		}
		memcpy(d->extra, c->chars + 1, sizeof(d->extra));
		if (c->chars[3]) {
			l->tails = true;
			size_t size = sizeof(c->chars) - 3 * sizeof(uint32_t);
			d->tail = malloc(size);
			if (!d->tail) {
				abort();
			}
			memcpy(d->tail, c->chars + 3, size);
		}
	}
}

bool line_equal(const struct line *a, const struct line *b) {
	if (!a || !b) {
		return a == b;
	}
	return !a->tails && !b->tails && a->layout == b->layout && a->cols == b->cols &&
		a->runs == b->runs && !memcmp(a->data, b->data, a->cols * stride(a->layout)) &&
		(!a->runs || !memcmp(styles(a), styles(b), a->runs * sizeof(struct text_run)));
}

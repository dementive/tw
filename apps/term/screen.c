#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "row.h"
#include "utf8.h"

static void *allocate(size_t count, size_t size) {
	void *p = calloc(count, size);
	if (!p) {
		perror("tw-term");
		exit(EXIT_FAILURE);
	}
	return p;
}

static void changed(struct terminal *t, int first, int end) {
	if (first >= t->rows || end <= 0) {
		return;
	}
	if (!t->end_dirty || first < t->first_dirty) {
		t->first_dirty = first;
	}
	if (end > t->end_dirty) {
		t->end_dirty = end > t->rows ? t->rows : end;
	}
}

static int cursor(VTermPos pos, VTermPos old, int visible, void *data) {
	struct terminal *t = data;
	t->cursor = pos;
	t->visible = visible;
	if (visible && !t->offset) {
		changed(t, old.row, old.row + 1);
		if (old.row != pos.row) {
			changed(t, pos.row, pos.row + 1);
		}
	}
	return 1;
}

static int property(VTermProp prop, VTermValue *value, void *data) {
	struct terminal *t = data;
	switch (prop) {
	case VTERM_PROP_REVERSE:
		t->reverse = value->boolean;
		changed(t, 0, t->rows);
		break;
	case VTERM_PROP_ALTSCREEN:
		if (value->boolean && !t->alt.lines) {
			t->alt.lines = allocate(t->rows, sizeof(struct line *));
		}
		t->anchor = -1;
		t->alternate = value->boolean;
		t->offset = 0;
		changed(t, 0, t->rows);
		break;
	case VTERM_PROP_CURSORVISIBLE:
		t->visible = value->boolean;
		changed(t, t->cursor.row, t->cursor.row + 1);
		break;
	case VTERM_PROP_CURSORSHAPE:
		t->shape = value->number;
		changed(t, t->cursor.row, t->cursor.row + 1);
		break;
	case VTERM_PROP_MOUSE:
		t->mouse = value->number;
		break;
	case VTERM_PROP_TITLE: {
		VTermStringFragment s = value->string;
		if (s.initial) {
			t->used = 0;
			t->title_dirty = !t->title_sent;
		}
		size_t room = sizeof(t->title) - 1 - t->used;
		size_t n = s.len < room ? s.len : room;
		if (n) {
			t->title_dirty |= memcmp(t->title + t->used, s.str, n) != 0;
			memcpy(t->title + t->used, s.str, n);
			t->used += n;
		}
		if (s.final && t->title_changed && (t->title_dirty || t->title[t->used])) {
			t->title_sent = true;
			t->title[t->used] = 0;
			t->title_changed(t->title);
		}
		break;
	}
	default:
		return 0;
	}
	return 1;
}

static struct grid *active(struct terminal *t) {
	return t->alternate ? &t->alt : &t->primary;
}

static struct line **slot(struct grid *g, int rows, int row) {
	int i = g->first + row;
	return &g->lines[i < rows ? i : i - rows];
}

static struct line **live(struct terminal *t, int row) {
	return slot(active(t), t->rows, row);
}

static struct line *history(struct terminal *t, int row) {
	return t->lines[(t->head + row) % history_lines];
}

static struct line *view(struct terminal *t, int row) {
	row -= t->offset;
	return row < 0 ? history(t, t->count + row) : *live(t, row);
}

static void drop_grid(struct grid *g, int rows) {
	if (g->lines) {
		for (int i = 0; i < rows; i++) {
			line_free(g->lines[i]);
		}
		free(g->lines);
		*g = (struct grid){0};
	}
}

static int clear(void *data) {
	struct terminal *t = data;
	t->anchor = -1;
	for (int i = 0; i < t->count; i++) {
		line_free(history(t, i));
	}
	t->head = t->count = t->bytes = 0;
	term_scroll(t, -t->offset);
	return 1;
}

/* The outgoing row keeps its allocation. The incoming row can reuse the
 * oldest allocation once history fills. Both limits apply to storage
 * actually reserved, including spare columns and combining characters. */
static struct line *append(struct terminal *t, struct line *line) {
	size_t size = line_bytes(line);
	if (size > history_bytes) {
		line_free(line);
		return NULL;
	}
	struct line *reuse = NULL;
	while (t->count == history_lines || t->bytes + size > history_bytes) {
		line_free(reuse);
		reuse = t->lines[t->head];
		t->bytes -= line_bytes(reuse);
		t->head = (t->head + 1) % history_lines;
		t->count--;
		if (t->anchor >= 0) {
			t->anchor -= t->cols;
			t->tip -= t->cols;
			if (t->anchor < 0 || t->tip < 0) {
				t->anchor = -1;
			}
		}
	}
	t->lines[(t->head + t->count++) % history_lines] = line;
	t->bytes += size;
	return reuse;
}

static struct line *marked(struct line *l, bool wrap, bool prompt) {
	if (!l) {
		l = allocate(1, sizeof(*l));
	}
	l->wraps = wrap;
	l->prompt = prompt;
	return l;
}

static void save(struct terminal *t, struct line **out, const VTermLineInfo *info, int row) {
	bool wraps = row + 1 < t->rows && info[row + 1].continuation;
	bool prompt = row < t->rows && info[row].prompt;
	*out = append(t, marked(*out, wraps, prompt));
	t->pushed++;
	if (t->offset || t->anchor >= 0) {
		if (t->offset < t->count) {
			t->offset++;
		} else {
			t->offset = t->count;
			changed(t, 0, t->rows);
		}
	}
}

/* Each line follows a full scroll. Metadata still describes the original
 * grid, so only the first screenful can carry a prompt or soft wrap. */
static void putlines(const char *text, const int *lengths, int count,
		const VTermLineInfo *info, void *data) {
	struct terminal *t = data;
	struct grid *g = active(t);
	for (int i = 0; i < count; i++) {
		struct line **out = &g->lines[g->first];
		if (!t->alternate) {
			save(t, out, info, i);
		}
		if (++g->first == t->rows) {
			g->first = 0;
		}
		line_clear(out);
		int n = lengths[i];
		if (n) {
			line_write(out, 0, text, n, t->pen, &t->normal);
		}
		text += n + 2;
	}
	changed(t, t->offset, t->rows);
}

static void putrun(const char *bytes, int n, VTermPos pos, void *data) {
	struct terminal *t = data;
	if (pos.row < 0 || pos.row >= t->rows || pos.col < 0 || n > t->cols - pos.col) {
		return;
	}
	line_write(live(t, pos.row), pos.col, bytes, n, t->pen, &t->normal);
	changed(t, pos.row + t->offset, pos.row + t->offset + 1);
}

static void putcodes(const uint32_t *chars, int n, int width, VTermPos pos, void *data) {
	struct terminal *t = data;
	if (pos.row < 0 || pos.row >= t->rows || pos.col < 0 || n * width > t->cols - pos.col) {
		return;
	}
	line_codes(live(t, pos.row), pos.col, chars, n, width, t->pen, &t->normal);
	changed(t, pos.row + t->offset, pos.row + t->offset + 1);
}

static int putglyph(VTermGlyphInfo *info, VTermPos pos, void *data) {
	struct terminal *t = data;
	if (pos.row < 0 || pos.row >= t->rows || pos.col < 0 || info->width > t->cols - pos.col) {
		return 0;
	}
	VTermScreenCell c = {.attrs = t->pen->attrs, .fg = t->pen->fg, .bg = t->pen->bg, .width = info->width};
	c.attrs.protected_cell = info->protected_cell;
	for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && info->chars[i]; i++) {
		c.chars[i] = info->chars[i];
	}
	line_put(live(t, pos.row), pos.col, &c, &t->normal);
	changed(t, pos.row + t->offset, pos.row + t->offset + 1);
	return 1;
}

static void erase_line(struct terminal *t, int row, int first, int end, bool selective) {
	if (first >= end) {
		return;
	}
	struct line **p = live(t, row);
	VTermScreenCell blank = {.width = 1, .fg = t->normal.fg, .bg = t->pen->bg};
	if (!selective && end == t->cols) {
		if (!first) {
			line_clear(p);
		} else {
			line_cut(*p, first);
		}
		if (VTERM_COLOR_IS_DEFAULT_BG(&blank.bg)) {
			return;
		}
	}
	if (!selective) {
		struct VTermPen pen = {.fg = blank.fg, .bg = blank.bg};
		line_blank(p, first, end, &pen, &t->normal);
		return;
	}
	for (int i = first; i < end; i++) {
		if (!line_cell(*p, i, &t->normal).attrs.protected_cell) {
			line_put(p, i, &blank, &t->normal);
		}
	}
}

static int erase(VTermRect r, int selective, void *data) {
	struct terminal *t = data;
	if (r.start_row < 0 || r.start_col < 0) {
		return 0;
	}
	bool clear_rows = !selective && !r.start_col && r.end_col >= t->cols &&
		VTERM_COLOR_IS_DEFAULT_BG(&t->pen->bg);
	for (int y = r.start_row; y < r.end_row && y < t->rows; y++) {
		if (clear_rows) {
			line_clear(live(t, y));
		} else {
			erase_line(t, y, r.start_col, r.end_col < t->cols ? r.end_col : t->cols, selective);
		}
	}
	changed(t, r.start_row + t->offset, r.end_row + t->offset);
	return 1;
}

static int lineinfo(int row, const VTermLineInfo *next, const VTermLineInfo *old, void *data) {
	struct terminal *t = data;
	if (next->doublewidth != old->doublewidth || next->doubleheight != old->doubleheight) {
		if (next->doublewidth) {
			erase_line(t, row, t->cols / 2, t->cols, false);
		}
		changed(t, row + t->offset, row + t->offset + 1);
	}
	return 1;
}

/* Only rectangular edits with a horizontal boundary need cell copies.
 * Read a row before changing it, including both halves of a wide glyph. */
static int move(VTermRect dest, VTermRect src, void *data) {
	struct terminal *t = data;
	int width = dest.end_col - dest.start_col;
	int height = dest.end_row - dest.start_row;
	VTermScreenCell *cells = allocate(width, sizeof(*cells));
	for (int i = 0; i < height; i++) {
		int y = dest.start_row > src.start_row ? height - i - 1 : i;
		struct line *from = *live(t, src.start_row + y);
		struct line **to = live(t, dest.start_row + y);
		for (int x = 0; x < width; x++) {
			cells[x] = line_cell(from, src.start_col + x, &t->normal);
		}
		for (int x = 0; x < width; x += cells[x].width) {
			if (cells[x].chars[0] == UINT32_MAX || x + cells[x].width > width) {
				cells[x].width = 1;
				cells[x].chars[0] = 0;
			}
			line_put(to, dest.start_col + x, &cells[x], &t->normal);
		}
	}
	free(cells);
	return 1;
}

static int scroll(VTermRect r, int down, int right, void *data) {
	struct terminal *t = data;
	int start = r.start_row, end = r.end_row;
	if (start < 0 || end > t->rows || r.start_col < 0 || r.end_col > t->cols ||
			start >= end || r.start_col >= r.end_col) {
		return 1;
	}
	if (right && !down && end == start + 1 && r.end_col == t->cols &&
			VTERM_COLOR_IS_DEFAULT_BG(&t->pen->bg) &&
			line_shift(live(t, start), r.start_col, t->cols, right)) {
		changed(t, start + t->offset, end + t->offset);
		return 1;
	}
	if (right || r.start_col || r.end_col != t->cols) {
		vterm_scroll_rect(r, down, right, move, erase, t);
	} else {
		int n = abs(down);
		if (!start && down > 0 && !t->alternate) {
			for (int i = 0; i < n; i++) {
				save(t, live(t, i), vterm_state_get_lineinfo(t->state, 0), i);
			}
		}
		if (!start && end == t->rows) {
			struct grid *g = active(t);
			g->first += down;
			if (g->first < 0) {
				g->first += t->rows;
			} else if (g->first >= t->rows) {
				g->first -= t->rows;
			}
		} else {
			for (int i = 0; i < end - start - n; i++) {
				int y = down > 0 ? start + i : end - 1 - i;
				struct line **a = live(t, y), **b = live(t, y + down);
				struct line *tmp = *a;
				*a = *b;
				*b = tmp;
			}
		}
		int first = down > 0 ? end - n : start;
		for (int i = 0; i < n; i++) {
			erase_line(t, first + i, 0, t->cols, false);
		}
	}
	changed(t, start + t->offset, end + t->offset);
	return 1;
}

static int resize(int rows, int cols, VTermStateFields *fields, void *data);
static int csi(const char *leader, const long args[], int count, const char *inter,
	char command, void *data);

static int bell(void *data) {
	struct terminal *t = data;
	if (t->bell) {
		t->bell();
	}
	return 1;
}

void term_open(struct terminal *t, int rows, int cols) {
	if (rows < 1 || cols < 1 || cols > UINT16_MAX) {
		exit(EXIT_FAILURE);
	}
	static const VTermStateCallbacks callbacks = {
		.putlines = putlines, .putrun = putrun, .putcodes = putcodes, .putglyph = putglyph,
		.movecursor = cursor, .settermprop = property,
		.scrollrect = scroll, .erase = erase, .setlineinfo = lineinfo,
		.resize = resize, .bell = bell, .sb_clear = clear,
	};
	t->anchor = -1;
	t->rows = rows;
	t->cols = cols;
	t->primary.lines = allocate(rows, sizeof(struct line *));
	t->vt = vterm_new(rows, cols);
	vterm_set_utf8(t->vt, 1);
	t->state = vterm_obtain_state(t->vt);
	t->pen = vterm_state_pen(t->state);
	static const VTermStateFallbacks fallback = {.csi = csi};
	vterm_state_set_unrecognised_fallbacks(t->state, &fallback, t);
	vterm_state_set_callbacks(t->state, &callbacks, t);
	vterm_state_get_default_colors(t->state, &t->normal.fg, &t->normal.bg);
	vterm_state_reset(t->state, 1);
	for (int i = 0; i < 16; i++) {
		VTermColor colour;
		vterm_color_rgb(&colour, palette[i] >> 16, palette[i] >> 8, palette[i]);
		vterm_state_set_palette_color(t->state, i, &colour);
	}
	t->end_dirty = 0;
}

void term_close(struct terminal *t) {
	clear(t);
	drop_grid(&t->primary, t->rows);
	drop_grid(&t->alt, t->rows);
	vterm_free(t->vt);
}

void term_resize(struct terminal *t, int rows, int cols) {
	if (rows < 1 || cols < 1 || cols > UINT16_MAX) {
		exit(EXIT_FAILURE);
	}
	t->anchor = -1;
	vterm_set_size(t->vt, rows, cols);
	vterm_state_get_cursorpos(t->state, &t->cursor);
	t->end_dirty = 0;
	if (t->damage) {
		t->damage(0, rows);
	}
}

void term_feed(struct terminal *t, const char *bytes, size_t length) {
	vterm_input_write(t->vt, bytes, length);
	if (t->end_dirty && t->damage) {
		t->damage(t->first_dirty, t->end_dirty);
	}
	t->end_dirty = 0;
}

void term_scroll(struct terminal *t, int lines) {
	long next = (long)t->offset + lines;
	int offset = next < 0 ? 0 : next > t->count ? t->count : (int)next;
	if (!t->alternate && offset != t->offset) {
		t->offset = offset;
		if (t->damage) {
			t->damage(0, t->rows);
		}
	}
}

VTermScreenCell term_cell(struct terminal *t, int row, int col) {
	VTermScreenCell c = line_cell(view(t, row), col, &t->normal);
	if (row >= t->offset) {
		const VTermLineInfo *info = vterm_state_get_lineinfo(t->state, row - t->offset);
		c.attrs.dwl = info->doublewidth;
		c.attrs.dhl = info->doubleheight;
	}
	c.attrs.reverse ^= t->reverse;
	return c;
}

const char *term_ascii(struct terminal *t, int row, int *length,
		const struct text_run **runs, int *count) {
	const struct line *l = view(t, row);
	if (t->reverse || (l && l->layout != ascii)) {
		return NULL;
	}
	*runs = line_styles(l);
	*count = l ? l->runs : 0;
	for (int i = 0; i < *count; i++) {
		const struct VTermPen *p = &(*runs)[i].pen;
		if (memcmp(&p->attrs, &t->normal.attrs, sizeof(p->attrs)) || !VTERM_COLOR_IS_DEFAULT_BG(&p->bg)) {
			return NULL;
		}
	}
	*length = l ? l->cols : 0;
	return l ? (const char *)l->data : "";
}

bool term_same_rows(struct terminal *t, int a, int b) {
	return line_equal(view(t, a), view(t, b));
}

size_t term_text(VTermScreenCell cell, char *out) {
	size_t n = 0;
	for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell.chars[i]; i++) {
		if (cell.chars[i] <= 0x10ffff) {
			n += utf8_encode(cell.chars[i], out + n);
		}
	}
	return n;
}

/* Rows below are numbered from the oldest line, even when out of view. */
static bool wraps(struct terminal *t, int row) {
	if (row < t->count) {
		struct line *line = history(t, row);
		return line->wraps && line->cols <= t->cols;
	}
	int next = row - t->count + 1;
	return next < t->rows && vterm_state_get_lineinfo(t->state, next)->continuation;
}

static VTermScreenCell at(struct terminal *t, int index) {
	return term_cell(t, index / t->cols - t->count + t->offset, index % t->cols);
}

static int group(uint32_t c) {
	if (!c || c == ' ') {
		return 0;
	}
	if (c >= 128 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			(c >= '0' && c <= '9') || c == '_') {
		return 1;
	}
	return 2;
}

void term_select(struct terminal *t, int index, int clicks) {
	int col = index % t->cols;
	int first = index - col, end = first + t->cols;
	if (col && at(t, index).chars[0] == UINT32_MAX) {
		index--;
	}
	t->anchor = t->tip = index;
	if (clicks == 2) {
		int kind = group(at(t, index).chars[0]);
		while (t->anchor > first && group(at(t, t->anchor - 1).chars[0]) == kind) {
			t->anchor--;
		}
		while (t->tip + 1 < end && group(at(t, t->tip + 1).chars[0]) == kind) {
			t->tip++;
		}
	} else if (clicks == 3) {
		t->anchor = first;
		t->tip = end - 1;
	}
}

char *term_copy(struct terminal *t) {
	if (t->anchor < 0) {
		return NULL;
	}
	int first = t->anchor < t->tip ? t->anchor : t->tip;
	int last = t->anchor < t->tip ? t->tip : t->anchor;
	if (first % t->cols && at(t, first).chars[0] == UINT32_MAX) {
		first--;
	}
	/* A row of ASCII costs one byte per column. Grow only for the
	 * characters actually selected, never a worst-case cluster per cell. */
	size_t n = 0, end = 0, room = 0;
	char *text = NULL;
	for (int i = first; i <= last; i++) {
		if (n + 4 * VTERM_MAX_CHARS_PER_CELL + 2 > room) {
			room = room ? room * 2 : 256;
			char *more = realloc(text, room);
			if (!more) {
				free(text);
				return NULL;
			}
			text = more;
		}
		VTermScreenCell cell = at(t, i);
		if (!cell.chars[0]) {
			text[n++] = ' ';
		} else {
			n += term_text(cell, text + n);
			end = n;
		}
		if (i < last && (i + 1) % t->cols == 0) {
			n = end;
			if (!wraps(t, i / t->cols)) {
				text[n++] = '\n';
				end = n;
			}
		}
	}
	text[end] = 0;
	return text;
}

static unsigned char fold(unsigned char c) {
	return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

/* Search the rows in place. The prefix table keeps repeated text linear.
 * Each of the last query-length bytes remembers its cell, so wide and
 * combining characters need no second pass to find the highlight. */
bool term_find(struct terminal *t, const char *query, bool older, bool again) {
	int from = again ? t->anchor : -1;
	t->anchor = -1;
	size_t length = strlen(query);
	if (!length || length > query_limit) {
		return false;
	}
	size_t prefix[query_limit] = {0};
	for (size_t i = 1, k = 0; i < length; i++) {
		while (k && fold(query[k]) != fold(query[i])) {
			k = prefix[k - 1];
		}
		if (fold(query[k]) == fold(query[i])) {
			k++;
		}
		prefix[i] = k;
	}
	int positions[query_limit], fallback = -1, last = -1;
	size_t used = 0, k = 0;
	for (int row = t->alternate ? t->count : 0; row < t->count + t->rows; row++) {
		struct line *line = row < t->count ? history(t, row) : *live(t, row - t->count);
		int cols = line ? line->cols : 0;
		const unsigned char *plain = line && line->layout == ascii ? line->data : NULL;
		while (cols && !(plain ? plain[cols - 1] : at(t, row * t->cols + cols - 1).chars[0])) {
			cols--;
		}
		for (int col = 0; col < cols; col++) {
			int index = row * t->cols + col;
			char bytes[4 * VTERM_MAX_CHARS_PER_CELL];
			size_t n = 1;
			if (plain) {
				bytes[0] = plain[col] ? plain[col] : ' ';
			} else {
				VTermScreenCell cell = at(t, index);
				bytes[0] = ' ';
				if (cell.chars[0]) {
					n = term_text(cell, bytes);
				}
			}
			for (size_t j = 0; j < n; j++) {
				positions[used++ % length] = index;
				while (k && fold(query[k]) != fold(bytes[j])) {
					k = prefix[k - 1];
				}
				if (fold(query[k]) == fold(bytes[j])) {
					k++;
				}
				if (k != length) {
					continue;
				}
				k = prefix[k - 1];
				int start = positions[used % length];
				if (older || fallback < 0) {
					fallback = start;
					last = index;
				}
				if (from < 0 || (older ? start < from : start > from)) {
					t->anchor = start;
					t->tip = index;
					if (!older) {
						goto found;
					}
				}
			}
		}
		if (!wraps(t, row)) {
			k = 0;
		}
	}
	if (t->anchor < 0) {
		t->anchor = fallback;
		t->tip = last;
	}
	if (t->anchor < 0) {
		return false;
	}
found:
	term_scroll(t, t->count - t->anchor / t->cols + t->rows / 2 - t->offset);
	return true;
}

/* Feed the old history and primary screen through one row at a time. The
 * last 'rows' lines become the new screen, earlier ones the bounded ring.
 * The alternate screen keeps its rectangular layout. */
struct flow {
	struct terminal history;
	struct line **live;
	int rows, total;
};

static void emit(struct flow *f, struct line *line) {
	int slot = f->total++ % f->rows;
	if (f->live[slot]) {
		line_free(append(&f->history, f->live[slot]));
	}
	f->live[slot] = line;
}

static int resize(int rows, int cols, VTermStateFields *fields, void *data) {
	struct terminal *t = data;
	VTermPos *cursor_pos = t->alternate ? &fields->saved : &fields->pos;
	const VTermLineInfo *old = fields->lineinfos[0];
	VTermLineInfo *info = allocate(rows, sizeof(*info));
	VTermLineInfo *alt = allocate(rows, sizeof(*alt));
	struct flow *f = allocate(1, sizeof(*f));
	f->live = allocate(rows, sizeof(*f->live));
	f->rows = rows;
	f->history.anchor = -1;
	int x = 0, top = 0, cursor_row = t->count + cursor_pos->row;
	VTermPos mapped = {0};
	bool mark = false;
	int *pending = t->alternate ? &fields->saved_pending : &fields->pending;
	struct line *out = NULL;
	int end = t->count + t->rows;
	while (end > cursor_row + 1) {
		int r = end - t->count - 1;
		struct line *l = *slot(&t->primary, t->rows, r);
		if ((l && l->cols) || old[r].prompt || old[r].continuation) {
			break;
		}
		end--;
	}
	for (int row = 0; row < end; row++) {
		int r = row - t->count;
		struct line **src = r < 0 ? &t->lines[(t->head + row) % history_lines] :
			slot(&t->primary, t->rows, r);
		struct line *line = *src;
		*src = NULL;
		bool wrap = r < 0 ? line->wraps : r + 1 < t->rows && old[r + 1].continuation;
		bool prompt = r < 0 ? line->prompt : old[r].prompt;
		int n = line ? line->cols : 0;
		if (row == t->count - t->offset) {
			top = f->total;
		}
		if (cols == t->cols) {
			if (row == cursor_row) {
				mapped = (VTermPos){f->total, *pending ? cols : cursor_pos->col};
			}
			emit(f, marked(line, wrap, prompt));
			continue;
		}
		if (!x && !mark && !wrap && n <= cols && row != cursor_row) {
			emit(f, marked(line, false, prompt));
			continue;
		}
		mark |= prompt;
		if (row == cursor_row && n < cursor_pos->col) {
			n = cursor_pos->col;
		}
		for (int col = 0; col < n; col++) {
			VTermScreenCell c = line_cell(line, col, &t->normal);
			if (c.chars[0] == UINT32_MAX) {
				continue;
			}
			if (c.width > cols) {
				c.width = 1;
			}
			if (x + c.width > cols) {
				emit(f, marked(out, true, mark));
				out = NULL;
				mark = false;
				x = 0;
			}
			if (row == cursor_row && col <= cursor_pos->col && col + c.width > cursor_pos->col) {
				mapped = (VTermPos){f->total, x + (*pending ? c.width : 0)};
			}
			line_put(&out, x, &c, &t->normal);
			x += c.width;
		}
		line_free(line);
		if (row == cursor_row && cursor_pos->col >= n) {
			mapped = (VTermPos){f->total, x};
		}
		if (!wrap) {
			emit(f, marked(out, false, mark));
			out = NULL;
			mark = false;
			x = 0;
		}
	}
	int first = f->total > rows ? f->total - rows : 0;
	drop_grid(&t->primary, t->rows);
	t->primary = (struct grid){f->live, first % rows};
	bool continued = false;
	for (int i = 0; i < rows; i++) {
		struct line *line = *slot(&t->primary, rows, i);
		int original = first + i - t->count;
		if (cols == t->cols && original >= 0 && original < t->rows) {
			info[i] = old[original];
		}
		info[i].prompt = line && line->prompt;
		info[i].continuation = continued;
		continued = line && line->wraps;
	}
	int offset = t->offset && first > top ? first - top : 0;
	t->count = f->history.count;
	t->head = f->history.head;
	t->bytes = f->history.bytes;
	memcpy(t->lines, f->history.lines, sizeof(t->lines));
	t->offset = offset > t->count ? t->count : offset;
	cursor_pos->row = mapped.row < first ? 0 : mapped.row - first;
	cursor_pos->col = mapped.col >= cols ? cols - 1 : mapped.col;
	*pending = mapped.col >= cols;
	free(f);

	if (t->alt.lines) {
		struct grid next = {.lines = allocate(rows, sizeof(struct line *))};
		int skip = t->alternate && fields->pos.row >= rows ? fields->pos.row + 1 - rows : 0;
		for (int i = 0; i < rows && i + skip < t->rows; i++) {
			struct line **src = slot(&t->alt, t->rows, i + skip);
			next.lines[i] = *src;
			*src = NULL;
			line_cut(next.lines[i], cols);
			alt[i] = fields->lineinfos[1][i + skip];
		}
		fields->pos.row -= skip;
		drop_grid(&t->alt, t->rows);
		t->alt = next;
	}
	free(fields->lineinfos[0]);
	free(fields->lineinfos[1]);
	fields->lineinfos[0] = info;
	fields->lineinfos[1] = alt;
	t->rows = rows;
	t->cols = cols;
	return 1;
}

void term_prompt(struct terminal *t, bool older) {
	if (t->alternate) {
		return;
	}
	int top = t->count - t->offset;
	for (int r = top + (older ? -1 : 1); r >= 0 && r < t->count; r += older ? -1 : 1) {
		if (history(t, r)->prompt) {
			term_scroll(t, top - r);
			return;
		}
	}
	if (!older) {
		term_scroll(t, -t->offset);
	}
}

static int csi(const char *leader, const long args[], int count, const char *inter,
		char command, void *data) {
	struct terminal *t = data;
	if (!leader || !*leader || leader[1]) {
		return 0;
	}
	char reply[32];
	int n = 0;
	if (*leader == '?' && count == 1 && args[0] == 2026) {
		if (command == 'p' && inter && !strcmp(inter, "$")) {
			n = snprintf(reply, sizeof(reply), "\033[?2026;%d$y", t->sync ? 1 : 2);
		} else if ((command == 'h' || command == 'l') && !inter) {
			if (t->sync != (command == 'h')) {
				t->sync = command == 'h';
				if (t->synchronize) {
					t->synchronize(t->sync);
				}
			}
		} else {
			return 0;
		}
	} else if (command == 'u' && !inter) {
		struct keyboard_modes *m = &t->modes[t->alternate];
		unsigned flags = count ? CSI_ARG_OR(args[0], 0) & 31 : 0;
		switch (*leader) {
		case '?':
			n = snprintf(reply, sizeof(reply), "\033[?%uu", m->flags);
			break;
		case '>':
			if (m->depth == 16) {
				memmove(m->stack, m->stack + 1, 15 * sizeof(unsigned));
				m->depth--;
			}
			m->stack[m->depth++] = m->flags;
			m->flags = flags;
			break;
		case '<': {
			unsigned pop_count = count ? CSI_ARG_COUNT(args[0]) : 1;
			if (pop_count > m->depth) {
				m->flags = m->depth = 0;
			} else {
				m->depth -= pop_count;
				m->flags = m->stack[m->depth];
			}
			break;
		}
		case '=':
			if (count < 2 || args[1] == 1) {
				m->flags = flags;
			} else if (args[1] == 2) {
				m->flags |= flags;
			} else if (args[1] == 3) {
				m->flags &= ~flags;
			}
			break;
		default: return 0;
		}
	} else {
		return 0;
	}
	if (n > 0 && t->write) {
		t->write(reply, n, NULL);
	}
	return 1;
}

/* Only a visible http(s) address at the pointer, never an OSC target.
 * Bound the work even for a screenful of unbroken text. */
static bool address_cell(struct terminal *t, int i) {
	VTermScreenCell cell = at(t, i);
	uint32_t c = cell.chars[0];
	return !cell.attrs.conceal && c > 32 && (c >= 128 || !strchr("<>\"'`", c));
}

char *term_url(struct terminal *t, int index) {
	int start = index, end = index;
	int limit = (t->count + t->rows) * t->cols;
	int first = t->alternate ? t->count * t->cols : 0;
	if (!address_cell(t, index)) {
		return NULL;
	}
	while (start > first && index - start < 4096 &&
			(start % t->cols || wraps(t, start / t->cols - 1)) && address_cell(t, start - 1)) {
		start--;
	}
	while (end + 1 < limit && end - start < 4096 &&
			((end + 1) % t->cols || wraps(t, end / t->cols)) && address_cell(t, end + 1)) {
		end++;
	}
	if (end - start >= 4096) {
		return NULL;
	}
	char url[4097];
	size_t n = 0, clicked = 0;
	for (int i = start; i <= end; i++) {
		if (i == index) {
			clicked = n;
		}
		char bytes[4 * VTERM_MAX_CHARS_PER_CELL];
		size_t len = term_text(at(t, i), bytes);
		if (n + len >= sizeof(url)) {
			return NULL;
		}
		memcpy(url + n, bytes, len);
		n += len;
	}
	url[n] = 0;
	char *p = url + strspn(url, "([{");
	size_t scheme = !strncmp(p, "https://", 8) ? 8 : !strncmp(p, "http://", 7) ? 7 : 0;
	if (!scheme || !p[scheme] || strchr("/?#", p[scheme])) {
		return NULL;
	}
	while (n > (size_t)(p - url) + scheme && strchr(".,:;!?", url[n - 1])) {
		url[--n] = 0;
	}
	if (p > url && n && ((p[-1] == '(' && url[n-1] == ')') ||
			(p[-1] == '[' && url[n-1] == ']') || (p[-1] == '{' && url[n-1] == '}'))) {
		url[--n] = 0;
	}
	return p[scheme] && clicked >= (size_t)(p - url) && clicked < n ? strdup(p) : NULL;
}

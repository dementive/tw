#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "config.h"
#include "image.h"
#include "look.h"
#include "mime.h"
#include "ui.h"
#include "view.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

enum {
	history_limit = 100,
	icon_cell_pad = 40,     /* icons: a cell is the icon and this much around it */
	icon_cell_min = 96,
	icon_caption_lines = 3,
	compact_name_max = 280,
	column_size_width = 90,
	column_type_width = 120,
	column_mtime_width = 160,
	show_type_from = 620,   /* the detailed list has a Type column from this width */
	show_size_from = 420,   /* and a Size column from this */
	icon_inset = 3,         /* between the highlights of two neighbouring cells */
};

static int zoom_px(int index) {
	return zoom_percent[index] * 64 / 100;
}

void view_init(struct view *view) {
	*view = (struct view){
		.mode = (enum view_mode)view_default,
		.zoom = {zoom_default_icons, zoom_default_details, zoom_default_compact},
		.sort = (enum sort_column)sort_default,
		.descending = sort_descending_default,
		.show_hidden = show_hidden_default,
		.cursor = -1,
		.anchor = -1,
		.hover = -1,
		.name_width = -1,
		.reveal = -1,
		.edit = -1,
	};
}

static void list_free(char ***list, size_t *count) {
	for (size_t i = 0; i < *count; i++) {
		free((*list)[i]);
	}
	free(*list);
	*list = NULL;
	*count = 0;
}

void view_close(struct view *view) {
	folder_free(&view->folder);
	list_free(&view->back, &view->back_count);
	list_free(&view->forward, &view->forward_count);
}

/* --- Folders ------------------------------------------------------------------ */

static bool push(char ***list, size_t *count, const char *path) {
	if (*count == history_limit) {
		free((*list)[0]);
		memmove(*list, *list + 1, (*count - 1) * sizeof(**list));
		(*count)--;
	}
	char **grown = realloc(*list, (*count + 1) * sizeof(**list));
	char *copy = strdup(path);
	if (grown == NULL || copy == NULL) {
		free(copy);
		if (grown != NULL) {
			*list = grown;
		}
		return false;
	}
	*list = grown;
	grown[(*count)++] = copy;
	return true;
}

/* Reads what `path` shows, sorted as the view sorts. */
static bool read_sorted(const struct view *view, const char *path, struct folder *folder) {
	if (strcmp(path, TRASH_PATH) == 0) {
		if (!folder_read_trash(folder)) {
			return false;
		}
	} else {
		/* By the name it was reached by: Up from a folder entered through a
		 * link leads back to where the link is. */
		char *clean = path_clean(path);
		if (clean == NULL) {
			return false;
		}
		if (!folder_read(folder, clean, view->show_hidden)) {
			int saved = errno;
			free(clean);
			errno = saved;
			return false;
		}
		free(clean);
	}
	folder_sort(folder, view->sort, view->descending);
	return true;
}

/* Replaces the folder shown, without touching the history. */
static bool load(struct view *view, const char *path, const char *select) {
	struct folder next;
	if (!read_sorted(view, path, &next)) {
		return false;
	}
	folder_free(&view->folder);
	view->folder = next;
	view->sole = 0;
	view->scroll = 0;
	view->cursor = view->anchor = view->hover = -1;
	view->name_width = -1;
	view->reveal = -1;
	view->edit = -1;
	long found = select != NULL ? folder_find(&view->folder, select) : -1;
	if (found >= 0) {
		view_select_only(view, found);
		view->reveal = found;
	}
	return true;
}

bool view_go(struct view *view, const char *path, const char *select) {
	char *before = view->folder.path != NULL ? strdup(view->folder.path) : NULL;
	if (!load(view, path, select)) {
		free(before);
		return false;
	}
	if (before != NULL && strcmp(before, view->folder.path) != 0) {
		push(&view->back, &view->back_count, before);
		list_free(&view->forward, &view->forward_count);
	}
	free(before);
	return true;
}

/* Moves along the history: `from` is the list taken from, `to` where the
 * folder left goes. */
static bool walk(struct view *view, char ***from, size_t *from_count, char ***to,
		size_t *to_count) {
	char *left = view->folder.path != NULL ? strdup(view->folder.path) : NULL;
	/* The folder just left is selected, so that Back lands where you were. */
	const char *came = left != NULL ? path_base(left) : NULL;
	char *parent = left != NULL ? path_parent(left) : NULL;
	bool shown = false;
	while (*from_count > 0 && !shown) {
		char *target = (*from)[--*from_count];
		/* One that cannot be shown any more, or is the one shown, is passed
		 * over. */
		if (left == NULL || strcmp(target, left) != 0) {
			shown = load(view, target, parent != NULL && strcmp(parent, target) == 0 ? came : NULL);
		}
		free(target);
	}
	if (shown && left != NULL) {
		push(to, to_count, left);
	}
	free(parent);
	free(left);
	return shown;
}

bool view_back(struct view *view) {
	return walk(view, &view->back, &view->back_count, &view->forward, &view->forward_count);
}

bool view_forward(struct view *view) {
	return walk(view, &view->forward, &view->forward_count, &view->back, &view->back_count);
}

/* The id of the entry at `index`, or 0. */
static uint32_t id_at(const struct view *view, long index) {
	return index >= 0 && (size_t)index < view->folder.count ? view->folder.entries[index].id : 0;
}

bool view_reload(struct view *view) {
	struct folder next;
	if (view->folder.path == NULL || !read_sorted(view, view->folder.path, &next)) {
		return false;
	}
	long at = view->cursor;
	uint32_t cursor = id_at(view, view->cursor), anchor = id_at(view, view->anchor),
		hover = id_at(view, view->hover), edit = id_at(view, view->edit);
	folder_merge(&next, &view->folder);
	folder_free(&view->folder);
	view->folder = next;
	view->sole = 0;
	view->cursor = folder_find_id(&view->folder, cursor);
	if (cursor != 0 && view->cursor < 0) {
		/* Gone: the keyboard stays where it was, on what has taken its place. */
		view->cursor = MIN(at, (long)view->folder.count - 1);
	}
	view->anchor = folder_find_id(&view->folder, anchor);
	if (view->anchor < 0) {
		view->anchor = view->cursor;
	}
	view->hover = folder_find_id(&view->folder, hover);
	view->edit = folder_find_id(&view->folder, edit);
	view->name_width = -1;
	view->reveal = -1;
	return true;
}

void view_resort(struct view *view, enum sort_column column, bool descending) {
	uint32_t cursor = id_at(view, view->cursor), edit = id_at(view, view->edit);
	view->sort = column;
	view->descending = descending;
	folder_sort(&view->folder, column, descending);
	view->sole = 0;
	view->cursor = folder_find_id(&view->folder, cursor);
	view->anchor = view->cursor;
	view->edit = folder_find_id(&view->folder, edit);
	view->hover = -1;
	if (view->cursor >= 0) {
		view->reveal = view->cursor;
	}
}

/* --- Layout ------------------------------------------------------------------- */

static int name_width_measure(struct view *view) {
	if (view->name_width < 0) {
		int widest = 0;
		for (size_t i = 0; i < view->folder.count; i++) {
			const char *name = view->folder.entries[i].name;
			int width = ui_text_width(name, strlen(name));
			widest = MAX(widest, width);
			if (widest >= compact_name_max) {
				break;
			}
		}
		view->name_width = MIN(widest, compact_name_max);
	}
	return view->name_width;
}

static int visible_extent(const struct view *view) {
	const struct metrics *m = &view->m;
	return view->mode == VIEW_COMPACT ? m->width : m->height - m->top;
}

static void clamp_scroll(struct view *view) {
	int most = MAX(0, view->m.extent - visible_extent(view));
	view->scroll = MIN(MAX(view->scroll, 0), most);
}

void view_layout(struct view *view, int width, int height) {
	struct metrics *m = &view->m;
	*m = (struct metrics){.width = width, .height = height};
	m->icon = zoom_px(view->zoom[view->mode]);
	ui_font(font_size);
	int line = ui_line_height();
	long count = (long)view->folder.count;
	switch (view->mode) {
	case VIEW_ICONS: {
		m->cell_width = MAX(m->icon + icon_cell_pad, icon_cell_min);
		m->cell_height = m->icon + 14 + icon_caption_lines * line + 10;
		m->columns = MAX(1, (width - 2 * padding) / m->cell_width);
		/* The room left over is shared out between the cells, so that the grid
		 * fills the window evenly and is not bare on one side. */
		m->cell_width = MAX(m->cell_width, (width - 2 * padding) / m->columns);
		long rows = (count + m->columns - 1) / m->columns;
		m->extent = (int)rows * m->cell_height + 2 * padding;
		break;
	}
	case VIEW_DETAILS:
		m->top = header_height;
		m->cell_width = width;
		m->cell_height = MAX(row_height, m->icon + 4);
		m->columns = 1;
		m->extent = (int)count * m->cell_height;
		m->show_type = width >= show_type_from;
		m->show_size = width >= show_size_from;
		m->mtime_x = width - column_mtime_width - padding;
		m->type_x = m->show_type ? m->mtime_x - column_type_width : m->mtime_x;
		m->size_right = m->type_x - 12;
		m->name_x = padding;
		break;
	case VIEW_COMPACT: {
		m->cell_height = MAX(row_height, m->icon + 4);
		m->columns = MAX(1, (height - 2 * padding) / m->cell_height); /* rows to a column */
		m->cell_width = m->icon + 8 + name_width_measure(view) + 24;
		long across = (count + m->columns - 1) / m->columns;
		m->extent = (int)across * m->cell_width + 2 * padding;
		break;
	}
	}
	if (view->reveal >= 0) {
		long index = view->reveal;
		view->reveal = -1;
		view_reveal(view, index);
	}
	clamp_scroll(view);
}

/* The area an entry takes, relative to the view. */
static void view_item_rect(const struct view *view, long index, int *x, int *y, int *width, int *height) {
	const struct metrics *m = &view->m;
	switch (view->mode) {
	case VIEW_ICONS:
		*x = padding + (int)(index % m->columns) * m->cell_width;
		*y = padding + (int)(index / m->columns) * m->cell_height - view->scroll;
		*width = m->cell_width;
		*height = m->cell_height;
		break;
	case VIEW_DETAILS:
		*x = 0;
		*y = m->top + (int)index * m->cell_height - view->scroll;
		*width = m->width;
		*height = m->cell_height;
		break;
	case VIEW_COMPACT:
		*x = padding + (int)(index / m->columns) * m->cell_width - view->scroll;
		*y = padding + (int)(index % m->columns) * m->cell_height;
		*width = m->cell_width;
		*height = m->cell_height;
		break;
	}
}

long view_hit(const struct view *view, int x, int y) {
	const struct metrics *m = &view->m;
	long count = (long)view->folder.count, index = -1;
	if (x < 0 || y < m->top || x >= m->width || y >= m->height) {
		return -1;
	}
	switch (view->mode) {
	case VIEW_ICONS: {
		int column = (x - padding) / m->cell_width, row = (y + view->scroll - padding) / m->cell_height;
		if (x >= padding && y + view->scroll >= padding && column < m->columns) {
			index = (long)row * m->columns + column;
		}
		break;
	}
	case VIEW_DETAILS:
		index = (y - m->top + view->scroll) / m->cell_height;
		break;
	case VIEW_COMPACT: {
		int column = (x + view->scroll - padding) / m->cell_width, row = (y - padding) / m->cell_height;
		if (x + view->scroll >= padding && y >= padding && row < m->columns) {
			index = (long)column * m->columns + row;
		}
		break;
	}
	}
	return index >= 0 && index < count ? index : -1;
}

enum column view_header_hit(const struct view *view, int x, int y) {
	const struct metrics *m = &view->m;
	if (view->mode != VIEW_DETAILS || y < 0 || y >= m->top || x < 0 || x >= m->width) {
		return COLUMN_NONE;
	}
	return x >= m->mtime_x ? COLUMN_MTIME : m->show_type && x >= m->type_x ? COLUMN_TYPE :
		m->show_size && x >= m->size_right - column_size_width ? COLUMN_SIZE : COLUMN_NAME;
}

void view_scroll_by(struct view *view, int delta, bool wheel) {
	/* A notch: a column of the compact view, a row of icons, rows of the list. */
	int step = view->mode == VIEW_COMPACT ? view->m.cell_width :
		view->mode == VIEW_ICONS ? view->m.cell_height : view->m.cell_height * scroll_step;
	view->scroll += wheel ? delta * step : delta;
	clamp_scroll(view);
}

void view_reveal(struct view *view, long index) {
	if (index < 0 || (size_t)index >= view->folder.count || view->m.cell_height == 0) {
		return;
	}
	int x, y, width, height;
	int saved = view->scroll;
	view->scroll = 0;
	view_item_rect(view, index, &x, &y, &width, &height);
	view->scroll = saved;
	/* y and x are now the entry's place in the whole length being scrolled. */
	int start = view->mode == VIEW_COMPACT ? x : y - view->m.top;
	int length = view->mode == VIEW_COMPACT ? width : height;
	int visible = visible_extent(view);
	if (start < view->scroll) {
		view->scroll = start - (view->mode == VIEW_DETAILS ? 0 : padding);
	} else if (start + length > view->scroll + visible) {
		view->scroll = start + length - visible + (view->mode == VIEW_DETAILS ? 0 : padding);
	}
	clamp_scroll(view);
}

void view_zoom(struct view *view, int step) {
	int *zoom = &view->zoom[view->mode];
	static const int defaults[] = {zoom_default_icons, zoom_default_details, zoom_default_compact};
	*zoom = step == 0 ? defaults[view->mode] : MIN(MAX(*zoom + step, 0), zoom_count - 1);
	view->name_width = -1;
	if (view->cursor >= 0) {
		view->reveal = view->cursor;
	}
}

void view_set_mode(struct view *view, enum view_mode mode) {
	if (mode != view->mode) {
		view->mode = mode;
		view->scroll = 0;
		view->reveal = view->cursor;
	}
}

/* --- Selection ---------------------------------------------------------------- */

long view_selection(const struct view *view, off_t *bytes, long *first) {
	if (view->sole) {
		const struct entry *entry = &view->folder.entries[view->sole - 1];
		if (bytes) {
			*bytes = entry_is_dir(entry) ? 0 : entry->size;
		}
		if (first) {
			*first = view->sole - 1;
		}
		return 1;
	}
	off_t total = 0;
	long count = 0;
	if (first) {
		*first = -1;
	}
	for (size_t i = 0; i < view->folder.count; i++) {
		const struct entry *entry = &view->folder.entries[i];
		if (first && !count && entry->selected) {
			*first = (long)i;
		}
		count += entry->selected;
		if (bytes != NULL && entry->selected && !entry_is_dir(entry)) {
			total += entry->size;
		}
	}
	if (bytes != NULL) {
		*bytes = total;
	}
	return count;
}

long view_selected_count(const struct view *view) {
	return view_selection(view, NULL, NULL);
}

long view_selected_first(const struct view *view) {
	if (view->sole) {
		return view->sole - 1;
	}
	for (size_t i = 0; i < view->folder.count; i++) {
		if (view->folder.entries[i].selected) {
			return (long)i;
		}
	}
	return -1;
}

long view_selected_or_cursor(const struct view *view) {
	long first = view_selected_first(view);
	return first < 0 ? view->cursor : first;
}

long view_selected_only(const struct view *view) {
	if (view->sole) {
		return view->sole - 1;
	}
	long first = view_selected_first(view);
	for (size_t i = (size_t)(first + 1); first >= 0 && i < view->folder.count; i++) {
		if (view->folder.entries[i].selected) {
			return -1;
		}
	}
	return first;
}

void view_select_none(struct view *view) {
	if (view->sole) {
		view->folder.entries[view->sole - 1].selected = false;
		view->sole = 0;
		return;
	}
	for (size_t i = 0; i < view->folder.count; i++) {
		view->folder.entries[i].selected = false;
	}
}

void view_select_only(struct view *view, long index) {
	view_select_none(view);
	if (index >= 0 && (size_t)index < view->folder.count) {
		view->folder.entries[index].selected = true;
		view->sole = index + 1;
		view->cursor = view->anchor = index;
	}
}

void view_select_toggle(struct view *view, long index) {
	if (index >= 0 && (size_t)index < view->folder.count) {
		view->sole = 0;
		view->folder.entries[index].selected = !view->folder.entries[index].selected;
		view->cursor = view->anchor = index;
	}
}

void view_select_range(struct view *view, long from, long to, bool keep) {
	if (!keep) {
		view_select_none(view);
	}
	view->sole = 0;
	if (from < 0) {
		from = to;
	}
	for (long i = MIN(from, to); i <= MAX(from, to) && (size_t)i < view->folder.count; i++) {
		if (i >= 0) {
			view->folder.entries[i].selected = true;
		}
	}
	view->cursor = to;
}

void view_select_all(struct view *view) {
	view->sole = 0;
	for (size_t i = 0; i < view->folder.count; i++) {
		view->folder.entries[i].selected = true;
	}
}

void view_select_invert(struct view *view) {
	view->sole = 0;
	for (size_t i = 0; i < view->folder.count; i++) {
		view->folder.entries[i].selected = !view->folder.entries[i].selected;
	}
}

void view_select_rect(struct view *view, int x0, int y0, int x1, int y1, bool keep) {
	int left = MIN(x0, x1), right = MAX(x0, x1), top = MIN(y0, y1), bottom = MAX(y0, y1);
	view->sole = 0;
	/* Only rows intersecting the band, including those scrolled out of sight.
	 * Compact mode scrolls by column instead. */
	const struct metrics *m = &view->m;
	bool compact = view->mode == VIEW_COMPACT;
	int step = compact ? m->cell_width : m->cell_height;
	if (step <= 0) {
		return;
	}
	long origin = (view->mode == VIEW_DETAILS ? m->top : padding) - view->scroll;
	long across = view->mode == VIEW_DETAILS ? 1 : m->columns;
	long first = MAX(0, ((compact ? left : top) - origin) / step) * across;
	long end = MAX(0, ((compact ? right : bottom) - origin) / step + 1) * across;
	for (size_t i = 0; i < view->folder.count; i++) {
		view->folder.entries[i].selected = keep && view->folder.entries[i].banded;
	}
	for (long i = first; i < end && (size_t)i < view->folder.count; i++) {
		int x, y, width, height;
		view_item_rect(view, (long)i, &x, &y, &width, &height);
		if (x < right && x + width > left && y < bottom && y + height > top) {
			view->folder.entries[i].selected = true;
		}
	}
}

long view_move(const struct view *view, enum move move) {
	long count = (long)view->folder.count, at = view->cursor;
	const struct metrics *m = &view->m;
	if (count == 0) {
		return -1;
	}
	if (at < 0) {
		/* Nowhere yet: any key but the ones that go back or up begins at the first. */
		return move == MOVE_END || move == MOVE_UP || move == MOVE_LEFT ? count - 1 : 0;
	}
	long next = at;
	long across = view->mode == VIEW_ICONS ? m->columns : 1; /* what Up and Down step by */
	long page = MAX(1, (long)(visible_extent(view) / MAX(1, view->mode == VIEW_COMPACT ?
		m->cell_width : m->cell_height))) * (view->mode == VIEW_ICONS ? m->columns :
		view->mode == VIEW_COMPACT ? m->columns : 1);
	switch (move) {
	case MOVE_LEFT:
		next = view->mode == VIEW_COMPACT ? at - m->columns : view->mode == VIEW_ICONS ? at - 1 : at;
		break;
	case MOVE_RIGHT:
		next = view->mode == VIEW_COMPACT ? at + m->columns : view->mode == VIEW_ICONS ? at + 1 : at;
		break;
	case MOVE_UP:
		next = at - across;
		break;
	case MOVE_DOWN:
		next = at + across;
		break;
	case MOVE_PAGE_UP:
		next = at - page;
		break;
	case MOVE_PAGE_DOWN:
		next = at + page;
		break;
	case MOVE_HOME:
		next = 0;
		break;
	case MOVE_END:
		next = count - 1;
		break;
	}
	/* Past either end stops at it, except that Down and Right on the
	 * last row stay where they are. */
	if (next < 0) {
		next = move == MOVE_UP || move == MOVE_LEFT ? at : 0;
	}
	if (next >= count) {
		next = move == MOVE_DOWN || move == MOVE_RIGHT ? at : count - 1;
	}
	return next;
}

long view_find_prefix(const struct view *view, const char *prefix) {
	size_t length = strlen(prefix);
	for (size_t i = 0; i < view->folder.count; i++) {
		if (strncasecmp(view->folder.entries[i].name, prefix, length) == 0) {
			return (long)i;
		}
	}
	return -1;
}

/* --- Drawing ------------------------------------------------------------------ */

const char *entry_type_name(const struct entry *entry) {
	static char text[64];
	if (entry->mime != NULL && strcmp(entry->mime, "application/octet-stream") != 0 &&
			strcmp(entry->mime, "inode/directory") != 0) {
		return mime_comment(entry->mime);
	}
	if (entry_is_dir(entry)) {
		return entry->link ? "link to folder" : "folder";
	}
	if (S_ISREG(entry->mode)) {
		const char *dot = strrchr(entry->name, '.');
		if (dot != NULL && dot != entry->name && dot[1] != '\0' && strlen(dot) < 12) {
			snprintf(text, sizeof(text), "%s file", dot + 1);
			return text;
		}
		return "file";
	}
	return S_ISLNK(entry->mode) ? "broken link" : S_ISFIFO(entry->mode) ? "named pipe" :
		S_ISSOCK(entry->mode) ? "socket" : S_ISBLK(entry->mode) ? "block device" :
		S_ISCHR(entry->mode) ? "character device" : "file";
}

/* The picture of an entry: its thumbnail or the theme's icon, and while there
 * is none, a stand-in (a folder, or a page, as rounded rectangles). */
static void icon_draw(struct view *view, int x, int y, int size, struct entry *entry) {
	const struct image *picture = look_entry(&view->folder, entry, ui_px(size));
	if (picture != NULL) {
		ui_image(x, y, size, size, picture, 255);
	} else if (entry_is_dir(entry)) {
		ui_round(x, y + size / 8, size * 2 / 5, size / 4, size / 12, colour_folder, 255);
		ui_round(x, y + size / 4, size, size * 11 / 16, size / 10, colour_folder, 255);
	} else {
		ui_round(x + size * 3 / 16, y + size / 16, size * 5 / 8, size * 7 / 8, size / 12,
			colour_file, 255);
	}
	if (entry->link) {
		const struct image *emblem = look_named("emblem-symbolic-link", ui_px(size / 3));
		if (emblem != NULL) {
			ui_image(x + size * 2 / 3, y + size * 2 / 3, size / 3, size / 3, emblem, 255);
		} else {
			ui_round(x + size * 2 / 3, y + size * 2 / 3, size / 3, size / 3, size / 8, colour_text, 255);
		}
	}
}

static void column_text_right(int right, int y, int row, const char *text, uint32_t colour) {
	int width = ui_text_width(text, strlen(text));
	ui_text(right - width, y + (row - ui_line_height()) / 2, text, width + 2, colour);
}

void view_draw(struct view *view, int ox, int oy) {
	const struct metrics *m = &view->m;
	long count = (long)view->folder.count;
	time_t now = time(NULL);
	ui_font(font_size);
	int line = ui_line_height();
	if (count == 0) {
		const char *empty = view->folder.path != NULL ? "This folder is empty" : "";
		int w = ui_text_width(empty, strlen(empty));
		ui_text(ox + (m->width - w) / 2, oy + m->top + 40, empty, m->width, colour_dim);
	}
	/* Only the entries that are in view: the ones before and after are not
	 * worked out. */
	long first = 0, last = count - 1;
	if (count > 0) {
		int per = view->mode == VIEW_COMPACT ? m->cell_width : m->cell_height;
		long lines_before = MAX(0, view->scroll - (view->mode == VIEW_DETAILS ? 0 : padding)) / MAX(1, per);
		long span = visible_extent(view) / MAX(1, per) + 2;
		first = lines_before * (view->mode == VIEW_ICONS || view->mode == VIEW_COMPACT ? m->columns : 1);
		last = MIN(count - 1, first + (span + 1) * (view->mode == VIEW_DETAILS ? 1 : m->columns));
		first = MAX(0, first - (view->mode == VIEW_DETAILS ? 0 : m->columns));
	}
	for (long i = first; i <= last; i++) {
		struct entry *entry = &view->folder.entries[i];
		int x, y, width, height;
		view_item_rect(view, i, &x, &y, &width, &height);
		x += ox;
		y += oy;
		bool selected = entry->selected;
		uint32_t text = selected ? 0xffffff : colour_text;
		/* What is highlighted: a row; or a cell, a little in from its edges
		 * and, for icons, only as tall as its icon and the lines of its name. */
		int mark_x = x, mark_y = y, mark_w = width, mark_h = height, radius = 0;
		if (view->mode != VIEW_DETAILS) {
			radius = 6;
			mark_x += icon_inset;
			mark_y += icon_inset;
			mark_w -= 2 * icon_inset;
			mark_h -= 2 * icon_inset;
		}
		if (view->mode == VIEW_ICONS) {
			int lines = ui_text_lines(entry->name, width - 8, icon_caption_lines);
			mark_h = 8 + m->icon + 6 + lines * line + 6 - icon_inset;
		}
		if (selected) {
			ui_round(mark_x, mark_y, mark_w, mark_h, radius, colour_accent, 255);
		} else if (i == view->hover) {
			ui_round(mark_x, mark_y, mark_w, mark_h, radius, colour_hover, 255);
		}
		if (i == view->cursor && !selected) {
			ui_frame(mark_x, mark_y, mark_w, mark_h, colour_dim);
		}
		switch (view->mode) {
		case VIEW_ICONS:
			icon_draw(view, x + (width - m->icon) / 2, y + 8, m->icon, entry);
			if (i == view->edit && view->edit_field != NULL) {
				field_draw(view->edit_field, x + 2, y + 8 + m->icon + 2, width - 4, line + 8,
					colour_field, colour_text, colour_accent);
			} else {
				ui_text_wrapped(x + width / 2, y + 8 + m->icon + 6, entry->name, width - 8,
					icon_caption_lines, text);
			}
			break;
		case VIEW_DETAILS: {
			int icon = m->icon, name_x = x + m->name_x;
			icon_draw(view, name_x, y + (height - icon) / 2, icon, entry);
			int name_end = m->show_size ? m->size_right - column_size_width : m->type_x - 12;
			int name_width = name_end - m->name_x - icon - 16;
			if (i == view->edit && view->edit_field != NULL) {
				field_draw(view->edit_field, name_x + icon + 4, y + (height - line - 8) / 2,
					name_width + 8, line + 8, colour_field, colour_text, colour_accent);
			} else {
				ui_text(name_x + icon + 8, y + (height - line) / 2, entry->name, name_width, text);
			}
			char field[64];
			if (m->show_size) {
				if (entry_is_dir(entry)) {
					if (entry_children(&view->folder, entry, view->show_hidden) >= 0) {
						snprintf(field, sizeof(field), "%d item%s", entry->children,
							entry->children == 1 ? "" : "s");
					} else {
						field[0] = '\0';
					}
				} else {
					size_format(field, sizeof(field), entry->size);
				}
				column_text_right(x + m->size_right, y, height, field, selected ? text : colour_dim);
			}
			if (m->show_type) {
				ui_text(x + m->type_x, y + (height - line) / 2, entry_type_name(entry),
					column_type_width - 8, selected ? text : colour_dim);
			}
			time_format(field, sizeof(field), entry->mtime, now);
			ui_text(x + m->mtime_x, y + (height - line) / 2, field, column_mtime_width - 4,
				selected ? text : colour_dim);
			break;
		}
		case VIEW_COMPACT: {
			int icon = m->icon;
			icon_draw(view, x + 8, y + (height - icon) / 2, icon, entry);
			if (i == view->edit && view->edit_field != NULL) {
				field_draw(view->edit_field, x + 8 + icon + 4, y + (height - line - 8) / 2,
					width - icon - 20, line + 8, colour_field, colour_text, colour_accent);
			} else {
				ui_text(x + 8 + icon + 8, y + (height - line) / 2, entry->name, width - icon - 28, text);
			}
			break;
		}
		}
	}
	/* A screenful either side is read ahead, so that thumbnails are made before they are scrolled to. */
	if (count > 0 && !view->folder.trash) {
		long span = last - first + 1;
		for (long i = MAX(0, first - span); i <= MIN(count - 1, last + span); i++) {
			if (i < first || i > last) {
				look_prefetch(&view->folder, &view->folder.entries[i], ui_px(m->icon));
			}
		}
	}
	look_trim(&view->folder, first, last);
	if (view->mode == VIEW_DETAILS) {
		/* The header covers what scrolled under it. */
		ui_fill(ox, oy, m->width, m->top, colour_toolbar);
		ui_fill(ox, oy + m->top - 1, m->width, 1, colour_line);
		const char *const names[] = {"Name", "Size", "Type",
			view->folder.trash ? "Date Deleted" : "Date Modified"};
		int top = oy + (m->top - line) / 2;
		for (int c = 0; c < 4; c++) {
			if ((c == COLUMN_SIZE && !m->show_size) || (c == COLUMN_TYPE && !m->show_type)) {
				continue;
			}
			int w = ui_text_width(names[c], strlen(names[c]));
			int arrow = (int)view->sort == c ? 22 : 0;
			/* The size is right aligned, so is its name. */
			int x = c == COLUMN_SIZE ? ox + m->size_right - w - arrow :
				ox + (c == COLUMN_NAME ? m->name_x + m->icon + 8 : c == COLUMN_TYPE ? m->type_x : m->mtime_x);
			ui_text(x, top, names[c], column_mtime_width, colour_dim);
			if (arrow != 0) {
				ui_text(x + w + 6, top, view->descending ? "\xe2\x96\xbc" : "\xe2\x96\xb2", 24,
					colour_dim);
			}
		}
	}
}

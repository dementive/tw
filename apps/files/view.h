/*
 * One view of a folder, as Thunar has: the entries as icons, as a detailed
 * list or as a compact list, with the selection, the scrolling and the
 * history of folders it has shown. Positions are in logical pixels, relative
 * to the area the view is given.
 */
#ifndef TW_FILES_VIEW_H
#define TW_FILES_VIEW_H

#include <stdbool.h>

#include "fs.h"
#include "ui.h"

enum view_mode {
	VIEW_ICONS,
	VIEW_DETAILS,
	VIEW_COMPACT,
};

enum column {
	COLUMN_NONE = -1,
	COLUMN_NAME,
	COLUMN_SIZE,
	COLUMN_TYPE,
	COLUMN_MTIME,
};

struct metrics {
	int width, height;   /* of the area */
	int top;             /* where the entries start: below the detailed list's header */
	int cell_width, cell_height;
	int icon;            /* the icon's size */
	int columns;         /* icons: cells to a row; compact: rows to a column */
	int extent;          /* all the entries' length along the way it scrolls */
	/* The detailed list's columns: where each begins (the size ends at
	 * size_right), and whether there is room for it. */
	int name_x, size_right, type_x, mtime_x;
	bool show_size, show_type;
};

struct view {
	struct folder folder;
	enum view_mode mode;
	int zoom[3];         /* an index into the zoom table, for each mode */
	enum sort_column sort;
	bool descending;
	bool show_hidden;
	int scroll;          /* down for icons and the detailed list, right for compact */
	long sole;           /* index plus one after selecting a single entry, otherwise 0 */
	long cursor;         /* the entry the keyboard is on, or -1 */
	long anchor;         /* where a range selection started */
	long hover;          /* under the pointer, or -1 */
	char **back, **forward;
	size_t back_count, forward_count;
	int name_width;      /* of the widest name, for the compact list; -1 if not measured */
	long reveal;         /* scroll this entry into view when next laid out, or -1 */
	long edit;           /* the entry whose name is being edited in place, or -1 */
	struct field *edit_field;
	struct metrics m;
};

/* A view of nothing, with the settings from config.h. */
void view_init(struct view *view);
void view_close(struct view *view);
/* Shows `path`; the folder shown now is remembered for Back. On failure
 * returns false with errno and changes nothing. `select` names an entry to
 * select and show, or is NULL. */
bool view_go(struct view *view, const char *path, const char *select);
bool view_back(struct view *view);
bool view_forward(struct view *view);
/* Reads the folder again, keeping the selection and the place. */
bool view_reload(struct view *view);
void view_resort(struct view *view, enum sort_column column, bool descending);

/* Works out where everything is for an area of this size. Call before
 * anything below that needs a position. */
void view_layout(struct view *view, int width, int height);
/* Draws the view with its top left at ox,oy. */
void view_draw(struct view *view, int ox, int oy);
/* The entry at x,y, or -1. */
long view_hit(const struct view *view, int x, int y);
/* The detailed list's column header at x,y, or COLUMN_NONE. */
enum column view_header_hit(const struct view *view, int x, int y);
void view_scroll_by(struct view *view, int delta, bool wheel);
void view_reveal(struct view *view, long index);
void view_zoom(struct view *view, int step); /* +1 larger, -1 smaller, 0 back to the default */
void view_set_mode(struct view *view, enum view_mode mode);

/* The selection. */
long view_selection(const struct view *view, off_t *bytes, long *first);
long view_selected_count(const struct view *view);
/* First selected, or the only one selected, respectively. Neither falls back to the cursor. */
long view_selected_first(const struct view *view);
long view_selected_only(const struct view *view);
/* The first entry selected, or the cursor's if none is, or -1. */
long view_selected_or_cursor(const struct view *view);
void view_select_only(struct view *view, long index);
void view_select_toggle(struct view *view, long index);
void view_select_range(struct view *view, long from, long to, bool keep);
void view_select_all(struct view *view);
void view_select_invert(struct view *view);
void view_select_none(struct view *view);
/* Selects what the rectangle (relative to the view, as the pointer is) takes. */
void view_select_rect(struct view *view, int x0, int y0, int x1, int y1, bool keep);
/* Where an arrow key, PageUp/Down, Home or End takes the cursor; -1 if nowhere. */
enum move {
	MOVE_LEFT, MOVE_RIGHT, MOVE_UP, MOVE_DOWN, MOVE_PAGE_UP, MOVE_PAGE_DOWN, MOVE_HOME, MOVE_END,
};
long view_move(const struct view *view, enum move move);
/* The first entry that begins with `prefix`, ignoring case, or -1. */
long view_find_prefix(const struct view *view, const char *prefix);

/* How the view says an entry's kind in the detailed list. */
const char *entry_type_name(const struct entry *entry);

#endif

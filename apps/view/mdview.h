/*
 * Markdown as a page in the viewer's window: the page laid out by markdown.c
 * in a column of the width the window allows, drawn from where it is scrolled
 * to, with its links, finding, and the text size the viewer is set to. Part of
 * the text renderer (text.c), which shows a Markdown file this way and as source.
 */
#ifndef TW_VIEW_MDVIEW_H
#define TW_VIEW_MDVIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <xkbcommon/xkbcommon.h>

struct mdview;

/* Reads text as Markdown; NULL if that cannot be done. `path` is the file, for the links that go to files beside it. */
struct mdview *mdview_open(const char *path, const char *text, size_t length);
void mdview_close(struct mdview *view);
/* Reads new text for the same file, keeping the place. False if it cannot be (the old stays). */
bool mdview_reload(struct mdview *view, const char *text, size_t length);

/* Draws the page into the rectangle x, y, width, height (logical pixels), the text `zoom` percent of its first
 * size; the rectangle's background is the caller's. */
void mdview_paint(struct mdview *view, int x, int y, int width, int height, int zoom);
/* How far down the page the rectangle is, 0 to 100. */
int mdview_percent(const struct mdview *view);

/* Each says whether it took the event. */
bool mdview_key(struct mdview *view, xkb_keysym_t sym, unsigned mods);
bool mdview_scroll(struct mdview *view, int delta, bool wheel);
/* A press: a link followed. */
bool mdview_button(struct mdview *view, int x, int y, unsigned button, bool pressed);
/* The pointer moved: sets the pointer's shape over a link. */
void mdview_motion(struct mdview *view, int x, int y);

/* Finds `needle` (ignoring case unless it has a capital) after the last match, or before it, going round;
 * scrolls to it and marks it. False if it is not there. */
bool mdview_find(struct mdview *view, const char *needle, bool backward, bool from_top);
void mdview_find_clear(struct mdview *view);

/* After a press that took: it was on the box of a task, and this is where the character in its brackets is in the
 * source (once: asking again says false). */
bool mdview_task_clicked(struct mdview *view, size_t *offset);
/* Makes sure the block a source offset is in can be seen, scrolling only if it cannot (for a preview that follows
 * the caret). */
void mdview_reveal_source(struct mdview *view, size_t offset);

/* --- The page as the place to write --------------------------------------------------------------------- */

/*
 * Live editing: the text is the caller's (a buffer), and the page is made from it with the block the caret is in
 * shown as it is written, marks and all, in its place on the page. The caller does the editing; this lays the page
 * out, draws it with the caret and the selection, and answers where things are on it.
 */
/* Gives the text (NULL if it is the same as the last time, `length` too), the caret and the other end of the
 * selection. Cheap when nothing but the caret inside its block moved. False if no page can be made of the
 * text (more blocks than a page may have, no memory): the one before stays. */
bool mdview_live_set(struct mdview *view, const char *text, size_t length, size_t caret, size_t anchor);
void mdview_live_off(struct mdview *view);
/* The place in the text that a point in the window (logical pixels) is at. */
size_t mdview_live_offset_at(struct mdview *view, int x, int y);
/* The caret one row up (-1) or down (1) on the page, or `distance` pixels of the page that way if that is more
 * than 0, keeping to the column it began in until mdview_live_column_reset(); false if there is no row that way. */
bool mdview_live_vertical(struct mdview *view, int direction, int distance, size_t *to);
void mdview_live_column_reset(struct mdview *view);
/* The start and the end of the row of the page the caret is on, for Home and End. */
bool mdview_live_row_bounds(struct mdview *view, size_t *start, size_t *end);
/* Scrolls so that the caret is on the screen. */
void mdview_live_reveal(struct mdview *view);
/* The box of a task under a point, for a click that ticks it; a link under a point followed (for Ctrl and a click). */
bool mdview_task_at(struct mdview *view, int x, int y, size_t *offset);
bool mdview_follow_link_at(struct mdview *view, int x, int y);

/* Scrolls to where the source offset is (for a preview that follows the caret), and the way back. */
void mdview_show_source(struct mdview *view, size_t offset);
size_t mdview_source_at_top(const struct mdview *view);

#endif

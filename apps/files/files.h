/*
 * What files.c (the window) and actions.c (what is done to files: copying,
 * trashing, renaming, the menus and dialogs) share.
 */
#ifndef TW_FILES_FILES_H
#define TW_FILES_FILES_H

#include <stdbool.h>
#include <xkbcommon/xkbcommon.h>

#include "config.h"
#include "view.h"
#include "say.h"

/* The view shown, the window's size and the place the view has in it. */
extern struct view *view;
extern int width, height;
extern struct view_place {
	int x, y, width, height;
} view_area;
extern char *home;

/* The window's title is the folder's name again (after Quick Look had its own). */
void title_restore(void);
/* A line in the status bar for a few seconds. */
void message_set(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* Shows a folder (or TRASH_PATH), selecting the entry `select` of it if not NULL. */
void go(const char *path, const char *select);
void reload(void);
/* Works the view's layout out for the window as it is. */
void relayout(void);
/* The window's timers, one-shots sharing one. */
enum timer {
	TIMER_RELOAD,
	TIMER_TYPEAHEAD,
	TIMER_MESSAGE,
	TIMER_PROGRESS,
	TIMER_BAND,     /* a rubber band held past the edge scrolls */
	TIMER_COUNT,
};
void timer_set(enum timer which, int ms);
bool is_directory(const char *path);
/* Does what an action says: the window's own (tabs, going back, the zoom) as
 * well as what actions.c does. */
void act(enum action action);
/* Starts a program that outlives this one and is not waited for. */
void spawn(char *const argv[]);
/* The folders pinned to the side pane (~/.config/gtk-3.0/bookmarks). */
bool place_pinned(const char *path);
void place_pin(const char *path);
void place_unpin(const char *path);
/* "" goes back to the folder's name. */
void place_label_set(const char *path, const char *label);
/* What a pinned folder is called in the side pane, or its name; in a new string. */
char *place_label_get(const char *path);
/* Opens a folder in a new tab. */
void open_in_new_tab(const char *path);
/* The pointer's place, as last told. */
extern int pointer_x, pointer_y;

/* --- actions.c ---------------------------------------------------------------- */

void actions_init(void);
void actions_exit(void);
/* Opens the file at `index` of the folder shown with the program for it. */
void actions_open_file(long index);
/* Closes the window, asking first while a job is not done. */
void actions_close(void);
/* The folder shown has been read again. */
void actions_reloaded(void);
/* True while a menu, a dialog or a rename takes the keys and the mouse. */
bool actions_modal(void);
/* Each says whether it took the event. */
bool actions_key(xkb_keysym_t sym, const char *text, unsigned mods);
bool actions_button(int x, int y, unsigned button, bool pressed, unsigned mods);
/* The wheel or a finger, for what is over the window; false if nothing is. */
bool actions_scroll(int delta, bool wheel);
bool actions_motion(int x, int y);
void actions_timer(enum timer which);
/* What is drawn over the window: the progress of a job, menus, dialogs. */
void actions_draw(void);
/* Does what an action in config.h says, if it is one of these. */
bool actions_run(enum action action);
/* The menu of what is selected (or of the folder, if nothing is), with its
 * corner at x,y. */
void actions_menu(int x, int y);
/* The menu of a folder of the side pane, with its corner at x,y; `pinned` if it
 * is one the person pinned (and can rename or let go of). */
void actions_place_menu(int x, int y, const char *path, bool pinned);
/* The pipe of the job running, to watch, and what to do when it can be read. */
int actions_job_fd(void);
void actions_job_ready(void);

#endif

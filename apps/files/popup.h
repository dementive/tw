/*
 * What is drawn over the window and takes its keys and clicks while it is
 * there: a menu (with a submenu from one of its entries) and a dialog with
 * lines of text, a field if it asks for one, and buttons. They are part of
 * the window's own picture, so nothing but the one surface exists, and a menu
 * is kept inside the window.
 */
#ifndef TW_FILES_POPUP_H
#define TW_FILES_POPUP_H

#include <stdbool.h>
#include <stddef.h>
#include <xkbcommon/xkbcommon.h>

#include "ui.h"

/* --- Menus --------------------------------------------------------------------- */

struct menu;

struct menu_item {
	char *label;
	char *hint;          /* the shortcut, shown at the right */
	int id;              /* what the window is told when it is picked */
	bool enabled;
	bool separator;
	struct menu *sub;    /* an entry that opens another menu */
};

struct menu {
	struct menu_item *items;
	size_t count;
};

struct menu *menu_new(void);
void menu_add(struct menu *menu, const char *label, const char *hint, int id, bool enabled);
void menu_separator(struct menu *menu);
/* Adds an entry that opens `sub`, which the menu takes over. */
void menu_submenu(struct menu *menu, const char *label, struct menu *sub);
void menu_free(struct menu *menu);

/* Shows the menu, which is taken over, with its corner at x,y or as near as
 * the window of this size allows. */
void menu_open(struct menu *menu, int x, int y, int window_width, int window_height);
bool menu_is_open(void);
void menu_close(void);
void menu_draw(void);
/* The pointer moved: opens a submenu it is over. True if the menu is to be
 * drawn again. */
bool menu_motion(int x, int y);
/* A click. Returns the id of the entry picked, or -1: a click outside shuts
 * the menu and is `*outside`. */
int menu_click(int x, int y, bool *outside);
/* A key: arrows, Return, Escape. Returns the id picked, or -1. `*used` is
 * whether the menu took the key. */
int menu_key(xkb_keysym_t sym, bool *used);

/* --- Fields -------------------------------------------------------------------- */

/* field_key(), and Ctrl+C, X and V with the window's clipboard. */
bool field_edit_key(struct field *field, xkb_keysym_t sym, unsigned mods);

/* --- Dialogs ------------------------------------------------------------------- */

struct dialog {
	char *title;
	char *text;                /* wrapped to the dialog's width; "\n" breaks a line */
	bool field;                /* asks for a line of text */
	struct field edit;
	char *buttons[6];          /* NULL after the last */
	int focus;                 /* the button Return picks */
	int cancel;                /* the button Escape picks, or -1 */
	/* Called with the button picked and what is in the field; the dialog is
	 * closed first. */
	void (*done)(int button, const char *text, void *data);
	void *data;
	/* While it is open. */
	int x, y, width, height;
	int button_x[6], button_width[6], button_y, button_height;
};

/* Opens a dialog; the structure is copied and its strings taken over. One open
 * already is asked again once this one has gone. */
void dialog_open(const struct dialog *dialog);
bool dialog_is_open(void);
void dialog_close(void); /* the one shown, unanswered */
/* Redraws over what is below, dimmed. */
void dialog_draw(int window_width, int window_height);
/* Keys and clicks; each says whether the dialog is to be drawn again. */
bool dialog_key(xkb_keysym_t sym, const char *text, unsigned mods);
bool dialog_click(int x, int y);

/* --- A list to pick from ------------------------------------------------------- */

/*
 * A panel with a line to type in and the items that match what is typed, best
 * first (fuzzy, as for folders): Up and Down move, Return picks, Escape leaves,
 * a click picks. `done` is called with the index of the label picked, or -1
 * if it was left without one, and whether the box under the list was ticked. For
 * "Open With, Other Application" and the like.
 */
void picker_open(const char *title, char *const *labels, size_t count,
	void (*done)(long index, bool checked, void *data), void *data);
/* Puts a box under the list, unticked, that Tab and a click turn on and off. */
void picker_checkbox(const char *label);
bool picker_is_open(void);
void picker_close(void);
void picker_draw(int window_width, int window_height);
bool picker_key(xkb_keysym_t sym, const char *text, unsigned mods);
bool picker_click(int x, int y);
/* A wheel's notches or a finger's pixels, > 0 down: the list moves. */
void picker_scroll(int delta, bool wheel);

#endif

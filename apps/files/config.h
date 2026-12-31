/*
 * tw-files' settings. Compile-time, like tw's own (src/config.h): change
 * one, build, install. What Thunar keeps in its xfconf channel, accels.scm
 * and uca.xml is here, set to what the owner's Thunar had.
 */
#ifndef TW_FILES_CONFIG_H
#define TW_FILES_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

#include "../common/win.h"

/* The window's first size, in logical pixels (the owner's Thunar: 1280x1408
 * at scale 1.25 is about 1024x1126). tw sizes it from there. */
enum {
	first_width = 1024,
	first_height = 900,
};

/*
 * Sizes, in logical pixels as in tw: at scale 1.25 everything is a quarter
 * larger in real pixels, the text too.
 */
enum {
	font_size = 13,       /* Noto Sans 10pt at 96 dpi */
	toolbar_height = 44,
	button_size = 34,     /* the location bar's height */
	status_height = 26,
	tab_bar_height = 32,  /* shown while there is more than one tab */
	tab_width_max = 220,
	tab_max = 24,
	side_width = 145,     /* the side pane; a drag on its edge changes it */
	side_min = 80,
	side_rail_width = 44,      /* the side pane collapsed to its icons: how wide */
	side_collapse = 60,   /* a drag of its edge to less than this collapses it */
	side_row = 28,
	row_height = 26,      /* of the detailed list at its smallest zoom */
	header_height = 26,   /* of the detailed list's column names */
	padding = 8,
	scroll_step = 3,      /* rows of the detailed list per notch of the wheel */
	typeahead_ms = 1500,  /* how long typed letters wait for the next */
	reload_ms = 150,
	progress_after_ms = 400, /* a job that takes longer than this shows its progress */
	undo_depth = 10,         /* Thunar's Undo goes back this many */      /* a changed folder is read again this long after the first change */
};

/* The font, as fontconfig names one. */
static const char font[] = "Noto Sans";

/*
 * Zoom: Thunar's steps in percent. The icon is 64 pixels at 100%. The
 * defaults are what Thunar starts a view at; the owner keeps 250% for icons.
 */
static const int zoom_percent[] = {25, 38, 50, 75, 100, 150, 200, 250, 300, 400};
enum {
	zoom_count = sizeof(zoom_percent) / sizeof(zoom_percent[0]),
	zoom_default_icons = 7,   /* 250% */
	zoom_default_details = 1, /* 38% */
	zoom_default_compact = 1,
};

/* The first view of a folder, as Thunar's "last view": 0 icons, 1 detailed
 * list, 2 compact list. Sorted by date modified, oldest first. */
enum {
	view_default = 0,
	sort_default = 3, /* SORT_MTIME */
};
static const bool sort_descending_default = false;
static const bool show_hidden_default = true;

/* The icon theme where GTK's settings (~/.config/gtk-3.0/settings.ini) name none. */
static const char icon_theme_fallback[] = "breeze-dark";

/*
 * Custom actions, as Thunar's uca.xml has them: entries in the menus that
 * run a command. The command is run by /bin/sh; %f is the one file or folder
 * (the folder shown, when nothing is selected), %F all those selected, %n the
 * name of the one, %d the folder shown, each quoted for the shell. An action
 * with a key (`sym`, with exactly `mods` held) runs on that key for the
 * folder shown, whatever is selected.
 */
static const struct custom_action {
	const char *name;
	const char *command;
	bool on_folder;   /* offered for one folder selected */
	bool on_files;    /* for files selected */
	bool on_nothing;  /* for the folder shown, with nothing selected */
	unsigned mods;
	xkb_keysym_t sym; /* 0: no key */
} custom_actions[] = {
	{"Open Terminal Here", "footclient --working-directory %f || exec foot --working-directory %f",
		true, false, true, KEYS_ALT, XKB_KEY_t},
};

/* What runs a program that wants a terminal ("Terminal=true" in its desktop
 * entry) for Open With: the program and its arguments go after these. */
static const char *const terminal_command[] = {"foot", "-e", NULL};

/* Colours, as 0xRRGGBB. Dark, near the owner's GTK theme. */
static const uint32_t colour_background = 0x1e1e1e;
static const uint32_t colour_toolbar = 0x252525;
static const uint32_t colour_pane = 0x1b1b1b;
static const uint32_t colour_line = 0x333333;
static const uint32_t colour_text = 0xe6e6e6;
static const uint32_t colour_dim = 0x8d8d8d;
static const uint32_t colour_accent = 0x3d7bd6;     /* the selection */
static const uint32_t colour_field = 0x2c2c2c;      /* the location bar, the type-ahead box */
static const uint32_t colour_hover = 0x303030;
static const uint32_t colour_folder = 0x3daee9;     /* until icons come from the theme */
static const uint32_t colour_file = 0xb8bcc4;

/* Thunar's Places: the home folder, then the folders of the owner's choosing
 * (Thunar reads ~/.config/gtk-3.0/bookmarks as well, and so does tw-files).
 * Each is shown only where it exists. */
static const char *const places[][2] = {
	{"Desktop", "Desktop"}, /* name shown, folder under $HOME */
};

/*
 * What a key does, as Thunar's accels.scm has it. A key with no action here
 * does nothing; `mods` must match exactly.
 */
enum action {
	ACTION_NONE,
	ACTION_BACK,
	ACTION_FORWARD,
	ACTION_UP,
	ACTION_HOME,
	ACTION_RELOAD,
	ACTION_HIDDEN,
	ACTION_ZOOM_IN,
	ACTION_ZOOM_OUT,
	ACTION_ZOOM_RESET,
	ACTION_VIEW_ICONS,
	ACTION_VIEW_DETAILS,
	ACTION_VIEW_COMPACT,
	ACTION_SELECT_ALL,
	ACTION_INVERT,
	ACTION_UNSELECT,
	ACTION_OPEN,
	ACTION_LOCATION,
	ACTION_SIDE_PANE,
	ACTION_CLOSE,      /* the window */
	ACTION_CLOSE_TAB,
	ACTION_NEW_TAB,
	ACTION_NEW_WINDOW,
	ACTION_TAB_NEXT,
	ACTION_TAB_PREVIOUS,
	ACTION_OPEN_IN_TAB,
	ACTION_OPEN_IN_WINDOW,
	ACTION_PROPERTIES,
	ACTION_QUICK_LOOK, /* the viewer, over the view */
	ACTION_COPY,
	ACTION_CUT,
	ACTION_PASTE,
	ACTION_TRASH,      /* to the trash; in the trash, for good */
	ACTION_DELETE,     /* for good */
	ACTION_RENAME,
	ACTION_NEW_FOLDER,
	ACTION_UNDO,
	ACTION_REDO,
	ACTION_MENU,       /* the menu of what is selected, at the pointer */
	ACTION_SEARCH,     /* looks for files below the folder shown */
	ACTION_BOOKMARK,   /* pins the folder shown to the side pane, or lets it go */
	ACTION_COUNT,
};

static const struct {
	unsigned mods;
	xkb_keysym_t sym;
	enum action action;
} bindings[] = {
	{KEYS_ALT, XKB_KEY_Left, ACTION_BACK},
	{0, XKB_KEY_BackSpace, ACTION_BACK},
	{0, XKB_KEY_XF86Back, ACTION_BACK},
	{KEYS_ALT, XKB_KEY_Right, ACTION_FORWARD},
	{0, XKB_KEY_XF86Forward, ACTION_FORWARD},
	{KEYS_ALT, XKB_KEY_Up, ACTION_UP},
	{KEYS_ALT, XKB_KEY_Home, ACTION_HOME},
	{KEYS_CTRL, XKB_KEY_r, ACTION_RELOAD},
	{0, XKB_KEY_F5, ACTION_RELOAD},
	{KEYS_CTRL, XKB_KEY_h, ACTION_HIDDEN},
	{KEYS_CTRL, XKB_KEY_plus, ACTION_ZOOM_IN},
	{KEYS_CTRL | KEYS_SHIFT, XKB_KEY_plus, ACTION_ZOOM_IN},
	{KEYS_CTRL, XKB_KEY_equal, ACTION_ZOOM_IN},
	{KEYS_CTRL, XKB_KEY_KP_Add, ACTION_ZOOM_IN},
	{KEYS_CTRL, XKB_KEY_minus, ACTION_ZOOM_OUT},
	{KEYS_CTRL, XKB_KEY_KP_Subtract, ACTION_ZOOM_OUT},
	{KEYS_CTRL, XKB_KEY_0, ACTION_ZOOM_RESET},
	{KEYS_CTRL, XKB_KEY_KP_0, ACTION_ZOOM_RESET},
	{KEYS_CTRL, XKB_KEY_1, ACTION_VIEW_ICONS},
	{KEYS_CTRL, XKB_KEY_2, ACTION_VIEW_DETAILS},
	{KEYS_CTRL, XKB_KEY_3, ACTION_VIEW_COMPACT},
	{KEYS_CTRL, XKB_KEY_a, ACTION_SELECT_ALL},
	{KEYS_CTRL | KEYS_SHIFT, XKB_KEY_i, ACTION_INVERT},
	{0, XKB_KEY_Escape, ACTION_UNSELECT},
	{0, XKB_KEY_Return, ACTION_OPEN},
	{0, XKB_KEY_KP_Enter, ACTION_OPEN},
	{KEYS_CTRL, XKB_KEY_o, ACTION_OPEN},
	{KEYS_CTRL, XKB_KEY_l, ACTION_LOCATION},
	{KEYS_ALT, XKB_KEY_d, ACTION_LOCATION},
	{KEYS_CTRL, XKB_KEY_d, ACTION_BOOKMARK},
	{KEYS_CTRL, XKB_KEY_s, ACTION_SEARCH},
	{0, XKB_KEY_F9, ACTION_SIDE_PANE},
	{KEYS_CTRL, XKB_KEY_w, ACTION_CLOSE_TAB},
	{KEYS_CTRL | KEYS_SHIFT, XKB_KEY_w, ACTION_CLOSE},
	{KEYS_CTRL, XKB_KEY_t, ACTION_NEW_TAB},
	{KEYS_CTRL, XKB_KEY_n, ACTION_NEW_WINDOW},
	{KEYS_CTRL, XKB_KEY_Page_Down, ACTION_TAB_NEXT},
	{KEYS_CTRL, XKB_KEY_Tab, ACTION_TAB_NEXT},
	{KEYS_CTRL, XKB_KEY_Page_Up, ACTION_TAB_PREVIOUS},
	{KEYS_CTRL | KEYS_SHIFT, XKB_KEY_ISO_Left_Tab, ACTION_TAB_PREVIOUS},
	{KEYS_CTRL | KEYS_SHIFT, XKB_KEY_Tab, ACTION_TAB_PREVIOUS},
	{KEYS_CTRL | KEYS_SHIFT, XKB_KEY_p, ACTION_OPEN_IN_TAB},
	{KEYS_CTRL | KEYS_SHIFT, XKB_KEY_o, ACTION_OPEN_IN_WINDOW},
	{KEYS_CTRL, XKB_KEY_q, ACTION_CLOSE},
	{KEYS_CTRL, XKB_KEY_c, ACTION_COPY},
	{KEYS_CTRL, XKB_KEY_Insert, ACTION_COPY},
	{KEYS_CTRL, XKB_KEY_x, ACTION_CUT},
	{KEYS_CTRL, XKB_KEY_v, ACTION_PASTE},
	{KEYS_SHIFT, XKB_KEY_Insert, ACTION_PASTE},
	{0, XKB_KEY_Delete, ACTION_TRASH},
	{0, XKB_KEY_KP_Delete, ACTION_TRASH},
	{KEYS_SHIFT, XKB_KEY_Delete, ACTION_DELETE},
	{KEYS_SHIFT, XKB_KEY_KP_Delete, ACTION_DELETE},
	{0, XKB_KEY_F2, ACTION_RENAME},
	{KEYS_CTRL | KEYS_SHIFT, XKB_KEY_n, ACTION_NEW_FOLDER},
	{KEYS_CTRL, XKB_KEY_z, ACTION_UNDO},
	{KEYS_CTRL | KEYS_SHIFT, XKB_KEY_z, ACTION_REDO},
	{0, XKB_KEY_space, ACTION_QUICK_LOOK},
	{KEYS_ALT, XKB_KEY_Return, ACTION_PROPERTIES},
	{KEYS_ALT, XKB_KEY_KP_Enter, ACTION_PROPERTIES},
	{0, XKB_KEY_F10, ACTION_MENU},
	{0, XKB_KEY_Menu, ACTION_MENU},
};

#endif

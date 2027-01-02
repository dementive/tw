/*
 * A window for tw's apps that need more than a box: an ordinary xdg-shell
 * toplevel the compositor sizes, drawn through draw.h at the scale of the
 * screen it is on, handing the app its keys (repeated while held), the
 * mouse and the wheel. One window per program. Nothing runs while nothing
 * happens: no cursor blink, no timer but one-shots.
 */
#ifndef TW_WIN_H
#define TW_WIN_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <xkbcommon/xkbcommon.h>

#include "input.h"
#include "draw.h"

struct wl_registry;

struct win_app {
	const char *app_id;
	const char *title;
	const char *font; /* as fontconfig names one; opened with the first picture */
	int width, height; /* the first size, in logical pixels; the compositor may change it */
	/* Paints the whole window. `width` and `height` are logical pixels; the
	 * picture is win_px() of them. */
	void (*draw)(struct picture *picture, int width, int height);
	/* Instead of draw: repaint changed pixel rows [top,bottom) in a released
	 * frame (slot 0 or 1). Paint all on fresh buffers, including a one-shot
	 * fallback (slot 2). Paced by the compositor while output continues. */
	void (*draw_frame)(struct picture *picture, int slot, bool fresh, int *top, int *bottom);
	/* A key was pressed or repeats: its keysym (a letter in lower case), the
	 * text it types ("" for none), and what is held. */
	void (*key)(xkb_keysym_t sym, const char *text, unsigned mods);
	/* Optional, for a terminal reporting key-up events. */
	void (*released)(uint32_t code, unsigned mods);
	void (*keyboard_left)(void);
	/* A button (BTN_LEFT ...) went down or up at x,y, in logical pixels. */
	void (*button)(int x, int y, uint32_t button, bool pressed, unsigned mods);
	/* The pointer moved, entered (mods 0) or left (x and y -1). With a button
	 * held it can be outside the window, at any coordinates. */
	void (*motion)(int x, int y, unsigned mods);
	/* Optional: the pointer left, just before motion() says so. A button
	 * still held is not heard of again. */
	void (*left)(void);
	/* The wheel or a finger scrolled over x,y. A wheel: `delta` is notches,
	 * > 0 down. A finger: logical pixels, > 0 down. */
	void (*scroll)(int x, int y, int delta, bool wheel, unsigned mods);
	/* The same sideways, > 0 right. Optional. */
	void (*sideways)(int x, int y, int delta, bool wheel, unsigned mods);
	/* Nobody can see the window (`on`), or somebody can again. Meanwhile
	 * draw() is not called. Optional. */
	void (*suspended)(bool on);
	/* The size changed, in logical pixels. Optional. */
	void (*resize)(int width, int height);
	/* The time win_timer() set has come. Optional. */
	void (*timer)(void);
	/* The compositor asked for the window to close. Optional; without it
	 * the program leaves. */
	void (*closed)(void);
	/* A global the window does not use itself, for the app to bind. Optional. */
	void (*global)(struct wl_registry *registry, uint32_t name, const char *interface,
		uint32_t version);
};

/* Connects and binds what the window needs, without showing it. False without
 * a compositor. */
bool win_connect(const struct win_app *app);
/* Shows the window. */
void win_open(void);
/* The picture is to be painted anew. */
void win_redraw(void);
/* Logical pixels to the picture's, at the scale of the screen the window is on. */
int win_px(int logical);
/* The scale in 120ths (120 is 1). */
int win_scale(void);
void win_title(const char *title);
/* Playing video keeps the screen on and lifts the compositor frame cap. */
void win_video(bool on);
void win_fullscreen(bool on);
bool win_is_fullscreen(void);
void win_cursor(enum seat_cursor shape);
/* Calls app->timer once after `ms`; 0 stops it. */
void win_timer(int ms);
/* Calls `ready` whenever `fd` can be read; NULL stops watching it. Twelve at most. */
void win_watch(int fd, void (*ready)(void));
/* Also wake the reader when its queued output can go. */
void win_writable(int fd, bool on);
/*
 * The clipboard. What is offered is text in each of the types given, which
 * stays offered until another program takes the clipboard; tw's clipboard
 * keeper has it for when this program is gone.
 */
struct win_mime {
	const char *type;
	const char *data;
};
/* Takes the clipboard: the strings are copied. False if there is no way to. */
bool win_clipboard_set(const struct win_mime *types, size_t count);
/* Empties the clipboard, if it is ours. */
void win_clipboard_clear(void);
/* True if the clipboard has something in `type`. */
bool win_clipboard_has(const char *type);
/* What the clipboard has in `type`, in a new string `*length` long (and ending
 * in a null), or NULL if it has none, or if it cannot be had whole: its owner
 * says nothing for a second, takes more than three, or has more than 16 MiB. */
char *win_clipboard_get(const char *type, size_t *length);
bool win_text_set(const char *text);
char *win_text_get(size_t *length);

/* A client with another Wayland data device can use the same bounded
 * transfers as the clipboard. Both calls take ownership of the fd. */
void win_send(int fd, const char *text);
char *win_receive(int fd, size_t *length);
struct wl_surface *win_surface(void);
void win_hold(bool hold);

/* Handles keys, the mouse and the compositor until win_quit(). */
void win_run(void);
void win_quit(void);
/* Lets go of the window and the connection. */
void win_disconnect(void);

#endif

/*
 * Quick Look: the viewer (tw-view) inside this window. It runs as a child
 * that draws into two pictures in shared memory (apps/view/proto.h); the
 * ones it says are ready are copied over the view area, and the keys and the
 * mouse that come to this window while it is open are sent to it. Nothing
 * of it runs, here or there, between two events.
 */
#ifndef TW_FILES_QUICK_H
#define TW_FILES_QUICK_H

#include <stdbool.h>
#include <xkbcommon/xkbcommon.h>

#include "../common/draw.h"

/* Shows the selected file (or the one the keyboard is on). False if there is
 * none to show. */
bool quick_open(void);
bool quick_contains(int x, int y);
bool quick_is_open(void);
/* The viewer has changes that are not saved: it is not closed by a click elsewhere. */
bool quick_modified(void);
/* The window is being closed over such changes: the viewer asks about them. */
void quick_ask_close(void);
/* Nobody can see the window (`on`), or somebody can again. */
void quick_suspended(bool on);
void quick_close(void);
/* Tells the viewer the room it has, if that changed. Call after a layout. */
void quick_layout(void);
/* Whether that picture hides all of the view area, so that nothing under it
 * need be drawn. */
bool quick_covers(void);
/* Paints the viewer's latest picture over the view area. */
void quick_draw(struct picture *picture);
void quick_key(xkb_keysym_t sym, const char *text, unsigned mods);
/* Each takes a position in the window; those outside the view area are not sent,
 * but while a button pressed over the viewer is held: then the motion and that
 * button's release are its own, wherever they are. */
void quick_button(int x, int y, unsigned button, bool pressed, unsigned mods);
void quick_motion(int x, int y, unsigned mods);
void quick_scroll(int x, int y, int delta, bool wheel, unsigned mods);
/* Whether such a button is down. */
bool quick_held(void);
/* The pointer was taken away, buttons and all: the viewer hears them let go. */
void quick_let_go(void);

#endif

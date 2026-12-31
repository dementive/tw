/*
 * The viewer: a list of files, the one shown, and a renderer for it (text, a
 * picture, a video...). It knows nothing of where it is drawn: a front end
 * (main.c) gives it a window of its own or a pair of pictures in shared memory
 * for the file manager, and calls in with the keys, the mouse and the clock;
 * the viewer asks the front end, through the core_* functions at the bottom,
 * for a repaint, a title, a timer.
 */
#ifndef TW_VIEW_CORE_H
#define TW_VIEW_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>

#include "../common/draw.h"
#include "../common/win.h"

/* --- What a renderer is ------------------------------------------------------------------- */

struct infobuf;

struct renderer {
	const char *name;
	/* How well this renderer shows a file: 0 not at all, more is better. `head`
	 * is the start of the file. */
	int (*score)(const char *path, const char *mime, const unsigned char *head, size_t head_length);
	/* Opens a file; NULL with the reason in `error`. */
	void *(*open)(const char *path, char *error, size_t error_length);
	void (*close)(void *state);
	/* For one kept in a module (module.h): loads it and gives the renderer
	 * that does all but score; NULL with the reason in `error`. Optional. */
	const struct renderer *(*load)(char *error, size_t error_length);
	/* Paints the whole picture, which is `width` by `height` logical pixels. */
	void (*draw)(void *state, int width, int height);
	/* Each says whether it took the event. Optional. */
	bool (*key)(void *state, xkb_keysym_t sym, const char *text, unsigned mods);
	bool (*button)(void *state, int x, int y, unsigned button, bool pressed, unsigned mods);
	void (*motion)(void *state, int x, int y, unsigned mods);
	bool (*scroll)(void *state, int x, int y, int delta, bool wheel, unsigned mods);
	void (*timer)(void *state);
	/* Lines for the information panel. */
	void (*info)(void *state, struct infobuf *out);
	/* The window is being closed: true if it asks about that first, and ends
	 * the viewer itself if the answer says so. Optional. */
	bool (*closing)(void *state);
};

extern const struct renderer renderer_text;
extern const struct renderer renderer_image;
extern const struct renderer renderer_model;
extern const struct renderer renderer_drawing;
#ifdef HAVE_MPV
extern const struct renderer renderer_video;
extern const struct renderer tw_view_video; /* in its module */
#endif
/* Ends what the image renderer has running and lets go of what it holds. */
void renderer_image_shutdown(void);

/* Adds a "label: value" line to the information panel. */
void info_add(struct infobuf *out, const char *label, const char *format, ...)
	__attribute__((format(printf, 3, 4)));

/* --- What the front end gives --------------------------------------------------------------- */

void core_redraw(void);
void core_title(const char *title);
void core_cursor(enum seat_cursor shape);
/* Calls the renderer's `timer` once after `ms`; 0 stops it. */
void core_timer(int ms);
/* Calls `ready` when `fd` can be read; NULL stops. */
void core_watch(int fd, void (*ready)(void));
/* The screen is to be kept on while a video plays. */
void core_inhibit(bool on);
/* The viewer is done. */
void core_quit(void);
/* The clipboard, for editing. Setting it takes `length` bytes of text; asking calls
 * `done` with what it has (NULL and 0 if nothing), at once or when it is told. */
void core_clipboard_set(const char *text, size_t length);
void core_clipboard_get(void (*done)(const char *text, size_t length));
/* Changes not saved are there, or are not: the title says so, and the file
 * manager does not close the viewer from under them. */
void core_modified(bool on);
/* The front end is told (the file manager keeps the viewer open). */
void core_unsaved(bool on);
/* Runs a program that outlives the viewer. */
void core_spawn(char *const argv[]);
/* Another file is shown, the one at `index` in the list given: the file manager follows (embedded). */
void core_selected(size_t index);
/* Opens the file in a window of its own (the viewer then quits if embedded). */
void core_open_window(const char *path);

/* --- What the front end calls ---------------------------------------------------------------- */

void core_init(bool embedded);
void core_exit(void);
/* The files, which are taken over, and the one to show. */
void core_files(char **paths, size_t count, size_t index);
void core_size(int width, int height, int scale);
/* Paints into a picture of the size set. */
void core_draw(struct picture *picture);
void core_key(xkb_keysym_t sym, const char *text, unsigned mods);
void core_button(int x, int y, unsigned button, bool pressed, unsigned mods);
void core_motion(int x, int y, unsigned mods);
void core_scroll(int x, int y, int delta, bool wheel, unsigned mods);
void core_timer_fired(void);
/* The window, or the one the viewer is inside, is to close: the viewer ends,
 * now or once what has to be asked is answered. */
void core_close(void);
const char *core_current_path(void);
int core_width(void);
int core_height(void);
/* Shown inside the file manager, not in a window of its own. */
bool core_embedded(void);
/* Nobody can see the viewer: nothing is drawn, and what only draws can wait. */
bool core_suspended(void);
/* Fullscreen and back, in a window of its own. */
void core_fullscreen_toggle(void);
/* The file `delta` places on in the list (wrapping), or NULL if there is no other. */
const char *core_path_at(long delta);
/* Takes the file shown out of the list and shows the next. */
void core_remove_current(void);
/* Draws the line at the bottom that says where you are. */
void core_draw_status(const char *text);

#endif

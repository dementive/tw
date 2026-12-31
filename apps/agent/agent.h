/*
 * What tw-agent's parts share. One thread waits for whatever comes (main.c); each
 * thing the app asks for is done in a thread of its own, which is written as if
 * it were alone and waits where it has to (work.c). Only one of them runs at a
 * time: whoever is not waiting holds the lock. With nothing to do there is one
 * thread, asleep in poll() without a time limit.
 */
#ifndef TW_AGENT_H
#define TW_AGENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../common/json.h"
#include "length.h"

enum { why_most = 1200 };

bool fail(char *why, const char *format, ...) __attribute__((format(printf, 2, 3)));

static inline bool flag(const struct json *json, const char *key) {
	return json_true(json_get(json, key), false);
}

static inline double get(const struct json *json, const char *key, double fallback) {
	return json_number(json_get(json, key), fallback);
}

static inline const char *words_of(const struct json *json, const char *key) {
	return json_string(json_get(json, key), "");
}

/* --- main.c --------------------------------------------------------------------- */

/* Gives up the lock until `*done`, at most for `limit` ms; false if that was too
 * short. NULL waits out the time. */
bool wait_for(const bool *done, int limit);
/* Recheck the caller's condition after a notification. Absolute monotonic
 * deadline in ms, or 0 for none. False on timeout or cancellation. */
bool wait_change(long long until);
void wake_waiters(void);
/* The thread that calls this waits for nothing any more once `*flag` is true: whatever loops
 * around a wait asks halted(). */
void halt_with(const bool *flag);
bool halted(void);
long long now_ms(void);
/* A line for the app, which is taken over. */
void app_say(struct text *line);
/* An event for the app that takes nothing but numbers and words already in JSON. */
void app_event(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* Does something that waits, in a thread of its own. */
bool work_begin(void (*work)(void *data), void *data);
bool work_begin_control(void (*work)(void *data), void *data);
/* Has the main thread look again at what there is to wait for. */
void main_again(void);

/* --- channel.c: lines in both directions over a socket ------------------------------ */

struct channel {
	int fd;                 /* -1: closed */
	struct text in;
	size_t looked;          /* how much of `in` has no newline in it */
	size_t line_most;
	struct parcel *out, **out_end;
};

void channel_open(struct channel *channel, int fd, size_t line_most);
void channel_close(struct channel *channel);
/* Takes the line over. */
void channel_send(struct channel *channel, struct text *line);
/* Sends what can be sent. False when the other end is gone. */
bool channel_flush(struct channel *channel);
bool channel_waits(const struct channel *channel); /* there is more to send */
/* Reads what is there, and calls `line` for each that is whole. False at the end. */
bool channel_read(struct channel *channel, void (*line)(const char *text, size_t length));

/* --- hands.c: tw --------------------------------------------------------------------- */

/* As tw_agent_v1.status. */
enum status { DONE, GONE, NOTHING_THERE, BUSY, STOPPED, LOCKED, FAILED, CAME, SILENT };
/* What went wrong, in words for the model. */
const char *status_words(enum status status);

struct window {
	uint32_t id;
	char *app, *title, *monitor;
	uint32_t workspace;
	bool focused, seen;
};

bool hands_open(void);
void hands_close(void);
int hands_fd(void);
bool hands_flush(void);        /* false: tw is gone */
bool hands_ready(bool readable);
/* The windows there are now; windows_free() them. */
bool windows_now(struct window **windows, size_t *count, unsigned *shown);
struct classification {
	bool found, own, firefox, terminal, focused;
};
/* Optional app receives the app ID. With details, the caller owns the
 * full app ID and title of the matching window. */
struct classification window_classify(uint32_t window, char *app, size_t size, struct window *details);
void windows_free(struct window *windows, size_t count);
bool firefox_app(const char *app);
bool app_is(const char *app, const char *const *apps, size_t count);

/* A window the agent works in. It is let go when nothing was done with it for a
 * while, so one of these is not to be kept over a wait but by its `id`. */
struct held {
	struct held *next;
	uint32_t id;
	struct tw_agent_window_v1 *object;
	uint32_t writer, copy_scope; /* the latest input and the one that caused a copy */
	int width, height, scale; /* scale in 120ths */
	bool sized, closed;
	unsigned menus;           /* open over it, and the box around it and them */
	int menus_x, menus_y, menus_width, menus_height;
	uint32_t opened[8];       /* windows that came of what the agent did; the latest */
	unsigned opened_count;    /* how many there ever were */
	bool marked;              /* something is shown to the owner there */
	int pid;                  /* whose window it is, or 0 */
	bool waited;              /* somebody waits for something there: it is kept, */
	bool quietly;             /* and nobody works in it, so it has no outline */
	int quiet;                /* ms it is to stand still, or 0 */
	long long used;
};

struct held *hold(uint32_t id); /* NULL if it is gone */
int hold_expire(void);          /* lets go of what is not used; ms until the next, or -1 */
void hold_drop_all(void);

enum status hand_click(uint32_t id, double x, double y, uint32_t button, unsigned count, uint32_t modifiers);
enum status hand_drag(uint32_t id, double x, double y, double to_x, double to_y);
enum status hand_scroll(uint32_t id, double x, double y, int right, int down);
/* "ctrl+shift+t", "Return", "F5". */
enum status hand_key(uint32_t id, const char *key);
/* What a key is called, "ctrl+shift+v" or "Return", and the letter it writes, if it does. False if there is none. */
bool key_told(const char *key, char name[80], char letter[8]);
enum status hand_text(uint32_t id, const char *text);
/* Comes back when the owner has not typed there for a moment. */
enum status hand_still(uint32_t id);
/* The same, and from then on input to this window is not sent once they have done something there: CAME, and nothing went, or
 * BUSY in the middle of a text. Until hand_unguard(), or until another window is guarded. */
enum status hand_guard(uint32_t id);
void hand_unguard(void);
enum status hand_paste(uint32_t id, const char *text);
/* `rest`: quiet, unchanged, restless or gone. */
enum status hand_settle(uint32_t id, int quiet, int first, int limit, const char **rest, unsigned *took);
enum status hand_capture(uint32_t id, double x, double y, double width, double height, int fd, int to_width, int to_height);
enum surface_flags { SURFACE_SEEN = 1, SURFACE_FOCUSED = 2, SURFACE_IDENTIFIABLE = 4 };
struct surface_observation {
	uint32_t revision, layout_revision, visual_revision, commits, damage, quiet, popups, flags;
	int32_t width, height, scale, popup_x, popup_y, popup_width, popup_height;
	int32_t geometry_x, geometry_y, surface_width, surface_height;
};
bool hand_surface_supported(void);
bool hand_input_scopes_supported(void);
bool hand_change(uint32_t id, const struct surface_observation *before, int limit, char *why);
bool hand_surface(uint32_t window, struct surface_observation *out, char *why);
void hand_surface_put(struct text *line, const struct surface_observation *now, const struct surface_observation *before);
void hand_guard_surface(uint32_t window, const struct surface_observation *surface);
enum status hand_mark(uint32_t id, unsigned number, double x, double y, double width, double height);
/* Starts a command; its first window, or 0. */
uint32_t hand_start(const char *command, unsigned workspace, int limit, bool *refused); /* the window; `refused` if tw does not do it */
enum { marks_most = 16 }; /* in a window at once */
/* Takes the marks off a window, or with 0 off all. */
void hands_unmark(uint32_t id);
/* Whether the screen is locked; `id`: a window to ask tw with. */
bool hands_locked(uint32_t id);
/* Has tw say when the window has stood still for so many ms (0: never), and keeps it until it is waited for no more. */
bool hand_wait(uint32_t id, int quiet);
void hand_wait_end(uint32_t id);
/* Has tw tell what the owner does, for so many seconds; 0 ends it. False if tw is too old for it, or does not. */
bool hands_note(unsigned seconds);
/* False if there is no such thing to do. */
bool hand_arrange(uint32_t id, const char *what, int value);
/* Has the owner point at something: the window, or 0. */
uint32_t hand_pick(int *x, int *y);
bool hands_stopped(void);
void hands_resume(void);
/* What was copied last because of the agent: its text, or NULL, and from which window. */
const char *hands_copied(uint32_t *window);
/* What the agent would paste now, or NULL. `text`: it is one, and all of it. `copies`: how often something was
 * copied so far; `given`: the agent had it pasted before, and it was copied nowhere. */
struct clip { const char *data; bool text, given; };
struct clip hands_clip(void);
unsigned hands_copies(void);
uint32_t hands_copy_window(void);
uint32_t hands_clip_owner(bool given);
unsigned hands_clip_version(void);
uint32_t work_writer(void);
int hands_copy_fd(void);
void hands_copy_read(void);

/* --- native.c: optional window-scoped AT-SPI observations ----------------------------------- */

struct native_view;
bool native_enabled(void);
int native_fd(void);
void native_ready(void);
void native_interrupt(void);
bool native_look(uint32_t window, const char *title, const struct surface_observation *identity,
	const char *query, struct native_view **out, struct text *line, long long deadline, char *why);
/* A complete, current tree did or did not contain the string. */
bool native_matches(const struct native_view *view, const char *text, bool *found);
struct native_view *native_view_keep(struct native_view *view);
void native_view_free(struct native_view *view);
const char *native_view_text(const struct native_view *view);
struct surface_observation native_view_surface(const struct native_view *view);
bool native_place(uint32_t window, const char *title, const struct surface_observation *identity,
	const struct native_view *view, unsigned ref, double *x, double *y, char *why);
bool native_region(uint32_t window, const struct native_view *view, unsigned ref, double box[4], char *why);
const char *native_pick(struct native_view *view, int x, int y, struct text *line);
/* --- page.c: the add-on --------------------------------------------------------------- */

bool page_open(void);
void page_close(void);
int page_listener(void);
int page_fd(void);
bool page_waits(void);
void page_accept(void);
void page_receive(void);
void page_flush(void);
bool page_here(void);
/* Asks the add-on, waking it if need be: `line` is an object missing only
 * its closing brace, and is taken over. False with `why`; the answer is freed by the caller. */
bool page_ask(struct text *line, int limit, struct json *answer, char *why);
/* Tells it something that has no answer. The whole line, which is taken over. */
void page_tell(struct text *line);
/* Presses the add-on's key in a window of Firefox. */
bool page_call(char *why);
/* It was called in the Firefox that runs, and did not come. */
bool page_missing(void);
void page_expect(void); /* it may well come yet: Firefox has only just started */
/* The window of tw that a window of Firefox is, or 0. */
uint32_t page_window(double firefox_window);
void page_forget_window(uint32_t id);

/* --- picture.c ---------------------------------------------------------------------------- */

/* The shape of every picture of something of this size: see docs/agent.md. */
void picture_shape(double width, double height, int *to_width, int *to_height);
/* Makes a part as wide or high as it has to be to have the shape of the whole, within
 * the whole. */
void picture_part(double whole_width, double whole_height, double *x, double *y, double *width, double *height);
/* A change watch compares RGB pixels without encoding a picture. Zero on failure. */
uint64_t picture_fingerprint(uint32_t id, double x, double y, int width, int height);
/* Adds a PNG of a part of a window to `out`, in base64. False with `why`. */
bool picture_take(uint32_t id, double x, double y, double width, double height, int to_width, int to_height, struct text *out,
	char *why);
/* Whether that is what a PNG in base64 looks like, and nothing else. */
void add_base64(struct text *out, const unsigned char *bytes, size_t length);
bool picture_good(const char *base64);

/* --- work.c: what the app asks for ----------------------------------------------------------- */

void work_close(void);
/* The add-on is gone, and with it what its tabs and numbers stood for. */
void work_page_gone(void);
/* A line from the app. */
void work_line(const char *text, size_t length);
/* The agent's key was pressed, with this window in front. */
void work_summoned(uint32_t window);
void work_stopped(void);
/* The owner had this of a page shown to the app: any conversation may have been told. `drawn`: there was more in a picture. */
void work_shown(const char *address, const char *text, bool drawn);

/* --- point.c: the owner points at something in a page ------------------------------------------- */

/* What the add-on says unasked, which is taken over. */
void point_said(struct json *line);
void point_begun(bool is);
/* Firefox or its add-on went away: nothing will say that it is over. */
void point_lost(void);
void point_stop(void);
void point_close(void);

/* --- show.c: what the owner shows, and what they wait for ------------------------------------------- */

/* Each puts the members of its answer into `line`; false with `why`. */
bool show_note(const struct json *json, struct text *line, char *why);
bool show_watch(const struct json *json, struct text *line, char *why);
bool show_unwatch(const struct json *json, struct text *line, char *why);
/* What tw tells: what the owner did in a window, the end of that, and of a window that is waited for. */
void show_did(unsigned what, uint32_t window, int x, int y, uint32_t detail, uint32_t modifiers);
void show_over(unsigned why);
void show_rested(uint32_t window);
void show_closed(uint32_t window);
/* What the add-on tells unasked, a step in a page. It is taken over. */
void show_page(struct json *step);
void show_page_gone(void);
/* Looks at what is due, each in a thread of its own; ms until the next, or -1. */
int show_turn(void);
void show_close(void);
/* The tab in front of a window of Firefox's: false with `why`, as for a private one. (work.c) */
bool work_front_tab(uint32_t window, double *tab, char *why);

/* --- helper.c: between Firefox and tw-agent ----------------------------------------------------- */

int helper_run(void);
/* $XDG_RUNTIME_DIR/tw-agent/firefox; false without one. */
bool socket_path(char *out, size_t size);

#endif

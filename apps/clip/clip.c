/*
 * tw-clip: a video of the screen, saved in the videos folder.
 *
 *   tw-clip screen   the screen that has the focus
 *   tw-clip window   the window that has the focus, and only it, wherever it
 *                    goes
 *   tw-clip region   a part of a screen, or a window, chosen with the mouse
 *                    (tw-shot choose)
 *
 * Started again, whatever is asked for, it ends the recording. -d says what it
 * does on stderr. It prints the file's name, copies the file, and says in a
 * notification how it went.
 *
 * One thread waits for the next picture, the sound and the signals, and hands
 * them to the encoder (film.h). A screen that shows nothing new costs nothing:
 * no picture comes, and only the sound goes on. All that is in a process of
 * its own, as it has the graphics card's driver in it, which may take it down;
 * the first one waits, and sees to what is left then (main()).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "bright.h"
#include "config.h"
#include "copy.h"
#include "file.h"
#include "film.h"
#include "mark.h"
#include "once.h"
#include "path.h"
#include "plan.h"
#include "proc.h"
#include "say.h"
#include "seat.h"
#include "sound.h"
#include "take.h"
#include "trash.h"
#include "tw-windows-v1-client-protocol.h"

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum {
	setup_seconds = 10, /* a compositor that has said nothing by then never will */
	screens_most = 16,
	hung_seconds = 5,
	without_seconds = 5, /* a card that is behind catches up long before */
	settle_us = 150000, /* a screen that shows nothing new for this long stands still */
	check_us = 2000000, /* how often the room on the drive is looked at */
};

struct screen {
	struct wl_output *output;
	uint32_t global;
	char name[64];
	int width, height; /* its mode */
};

static struct wl_display *display;
static struct tw_windows_v1 *windows;
static struct screen screens[screens_most];
static size_t screen_count;

/* What is recorded. */
static struct plan_choice choice;
static bool whole; /* a screen, not a part of one */
static struct screen *screen;
static int white; /* how bright it shows that, if it is in HDR; else 0 */
static char identifier[64];

/* Of the windows, as tw says them: the one that has the focus, or the one
 * that was chosen. */
static char active_name[64];
static struct {
	uint32_t id;
	bool ours;
	char monitor[64], identifier[64];
} latest;
static bool windows_said;

/* What the process that waits has to know of the one that records. */
static struct shared {
	char path[4096]; /* "": no file yet */
	int64_t whole;   /* how much of it plays; -1: all, or as much as can be */
	bool begun, lit;
	bool finished, said; /* the file is whole; and that has been told */
	bool processor;  /* the card is not to be tried again */
} *shared;

static volatile sig_atomic_t recorder; /* its process, for the one that waits */
static volatile sig_atomic_t told_to_stop;

static int stop_pipe[2];
static int timer = -1;
static bool timer_runs;

static const char *ended; /* why the recording is over; NULL: it goes on */
static bool broken;       /* the encoder or the drive gave up */
static int64_t due, came; /* the last picture */
static int64_t given;     /* when the encoder last got one */
static bool recording;    /* pictures are asked for */
static int64_t over;      /* the end */
static int64_t began = -1;
static int video_width, video_height;

static int64_t now_us(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* --- What is said ------------------------------------------------------------------- */

static void notify(const char *title, const char *text, bool urgent) {
	const char *argv[] = {"notify-send", "--app-name=tw", urgent ? "--urgency=normal" : "--urgency=low",
		urgent ? "--expire-time=8000" : "--expire-time=3000",
		"--hint=string:x-canonical-private-synchronous:recording", title, text, NULL};
	proc_spawn(argv, NULL);
}

static _Noreturn void refuse(const char *why) {
	only_one_done(); /* the key begins another as soon as this is said */
	fprintf(stderr, "tw-clip: %s\n", why);
	notify("Not recorded", why, true);
	exit(1);
}

/* --- Signals --------------------------------------------------------------------------- */

static void on_signal(int number) {
	static int64_t first;
	int saved = errno;
	told_to_stop = 1;
	if (recorder > 0) {
		/* One that is still there long after it was told hangs, in the card's
		 * driver say: it is not waited for. */
		first = first == 0 ? now_us() : first;
		kill((pid_t)recorder, now_us() - first > hung_seconds * 1000000L ? SIGKILL : SIGTERM);
	} else {
		ssize_t told = write(stop_pipe[1], "", 1);
		(void)told;
	}
	errno = saved;
}

/* The recording is over, now: what the screen shows after this is not in it,
 * such as the lock's curtain. */
static void end(const char *why) {
	if (ended != NULL) {
		return;
	}
	say("ended: %s", why);
	ended = why;
	over = now_us();
}

/* --- The windows ------------------------------------------------------------------------ */

static struct screen *screen_named(const char *name) {
	for (size_t i = 0; i < screen_count; i++) {
		if (strcmp(screens[i].name, name) == 0) {
			return &screens[i];
		}
	}
	return NULL;
}

static void windows_monitor(void *data, struct tw_windows_v1 *proxy, const char *name,
		uint32_t shown) {
}

static void windows_window(void *data, struct tw_windows_v1 *proxy, uint32_t id,
		const char *monitor, uint32_t workspace, uint32_t flags, const char *app_id,
		const char *title) {
	latest.id = id;
	latest.ours = choice.window && (choice.id != 0 ? id == choice.id :
		(flags & TW_WINDOWS_V1_FLAGS_FOCUSED) != 0);
	snprintf(latest.monitor, sizeof(latest.monitor), "%s", monitor);
}

static void windows_identifier(void *data, struct tw_windows_v1 *proxy, uint32_t id,
		const char *text) {
	if (id == latest.id && latest.ours) {
		snprintf(identifier, sizeof(identifier), "%s", text);
	}
}

static void windows_place(void *data, struct tw_windows_v1 *proxy, uint32_t id,
		int32_t x, int32_t y, int32_t width, int32_t height) {
	if (id == latest.id && latest.ours) {
		snprintf(choice.output, sizeof(choice.output), "%s", latest.monitor);
		choice.box = (struct plan_box){x, y, width, height};
	}
}

static void windows_active(void *data, struct tw_windows_v1 *proxy, const char *monitor) {
	snprintf(active_name, sizeof(active_name), "%s", monitor);
}

static void windows_done(void *data, struct tw_windows_v1 *proxy) {
	windows_said = true;
}

static void windows_levels(void *data, struct tw_windows_v1 *proxy) {
}

static void windows_locked(void *data, struct tw_windows_v1 *proxy) {
	end("The session was locked");
}

/* In or out of HDR: what comes now has other colours than the video. */
static void windows_colors(void *data, struct tw_windows_v1 *proxy, const char *monitor) {
	if (!choice.window && screen != NULL && strcmp(screen->name, monitor) == 0) {
		end("The screen's colours changed");
	}
}

static const struct tw_windows_v1_listener windows_listener = {
	.monitor = windows_monitor,
	.window = windows_window,
	.done = windows_done,
	.levels_changed = windows_levels,
	.place = windows_place,
	.active = windows_active,
	.identifier = windows_identifier,
	.locked = windows_locked,
	.colors = windows_colors,
};

/* --- The globals ----------------------------------------------------------------- */

static void output_geometry(void *data, struct wl_output *output, int32_t x, int32_t y,
		int32_t width, int32_t height, int32_t subpixel, const char *make, const char *model,
		int32_t transform) {
}

static void output_mode(void *data, struct wl_output *output, uint32_t flags,
		int32_t width, int32_t height, int32_t refresh) {
	struct screen *of = data;
	if ((flags & WL_OUTPUT_MODE_CURRENT) != 0) {
		of->width = width;
		of->height = height;
	}
}

static void output_done(void *data, struct wl_output *output) {
}

static void output_scale(void *data, struct wl_output *output, int32_t factor) {
}

static void output_name(void *data, struct wl_output *output, const char *name) {
	struct screen *of = data;
	snprintf(of->name, sizeof(of->name), "%s", name);
}

static void output_description(void *data, struct wl_output *output, const char *text) {
}

static const struct wl_output_listener output_listener = {
	.geometry = output_geometry,
	.mode = output_mode,
	.done = output_done,
	.scale = output_scale,
	.name = output_name,
	.description = output_description,
};

static const struct seat_app no_input = {0}; /* the seat for its clipboard only */

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	if (mark_global(registry, name, interface, version) ||
			take_global(registry, name, interface, version) ||
			bright_global(registry, name, interface, version) ||
			copy_global(registry, name, interface, version) ||
			seat_global(&no_input, registry, name, interface, version)) {
		return;
	}
	if (strcmp(interface, tw_windows_v1_interface.name) == 0 && version >= 4) {
		windows = wl_registry_bind(registry, name, &tw_windows_v1_interface, 4);
		tw_windows_v1_add_listener(windows, &windows_listener, NULL);
	} else if (strcmp(interface, wl_output_interface.name) == 0 && version >= 4 &&
			screen_count < screens_most) {
		struct screen *of = &screens[screen_count++];
		of->global = name;
		of->output = wl_registry_bind(registry, name, &wl_output_interface, 4);
		wl_output_add_listener(of->output, &output_listener, of);
	}
}

static void registry_remove(void *data, struct wl_registry *registry, uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_remove,
};

/* --- What to record ------------------------------------------------------------------- */

/* Has the user choose, through tw-shot. False if they chose nothing. */
static bool choose(void) {
	int out[2];
	if (pipe2(out, O_CLOEXEC) != 0) {
		return false;
	}
	pid_t child = fork();
	if (child == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		signal(SIGPIPE, SIG_DFL);
		signal(SIGXFSZ, SIG_DFL);
		dup2(out[1], STDOUT_FILENO);
		execlp("tw-shot", "tw-shot", "choose", (char *)NULL);
		_exit(127);
	}
	close(out[1]);
	char line[256];
	size_t used = 0;
	for (bool stopped = false; child > 0;) {
		struct pollfd fds[] = {
			{.fd = out[0], .events = POLLIN},
			{.fd = stopped ? -1 : stop_pipe[0], .events = POLLIN},
		};
		if (poll(fds, LENGTH(fds), -1) < 0) {
			continue;
		}
		if (fds[1].revents != 0) {
			stopped = true; /* the key again */
			kill(child, SIGTERM);
		}
		if (fds[0].revents != 0) {
			char rest[64];
			bool room = used < sizeof(line) - 1;
			ssize_t got = read(out[0], room ? line + used : rest,
				room ? sizeof(line) - 1 - used : sizeof(rest));
			if (got == 0 || (got < 0 && errno != EINTR)) {
				break;
			}
			used += room && got > 0 ? (size_t)got : 0;
		}
	}
	close(out[0]);
	int status = 1;
	while (child > 0 && waitpid(child, &status, 0) < 0 && errno == EINTR) {
	}
	line[used] = '\0';
	if (status == 127 << 8) {
		refuse("tw-shot, which chooses what is recorded, does not start");
	}
	if (status != 0) {
		return false;
	}
	if (!plan_choice(line, &choice)) {
		refuse("tw-shot said something else than what was chosen");
	}
	return true;
}

static const struct take_app take_app;

static void begin_taking(void) {
	if (choice.window) {
		if (identifier[0] == '\0' || !take_window(&take_app, identifier)) {
			refuse(choice.id != 0 ? "The window has gone" : "No window has the focus");
		}
		return;
	}
	screen = screen_named(whole ? active_name : choice.output);
	if (screen == NULL && whole && screen_count > 0) {
		screen = &screens[0];
	}
	if (screen == NULL) {
		refuse("The screen has gone");
	}
	white = bright_screen(display, screen->output);
	take_screen(&take_app, screen->output, white);
}

/* --- The pictures ------------------------------------------------------------------------ */

static void sound_give(const int16_t *samples, size_t count, void *data) {
	if (!film_sound(samples, count)) {
		broken = true;
		end(film_error());
	}
}

/* The part of a picture that is recorded. */
static struct plan_box part_of(const struct film_picture *picture) {
	return whole || choice.window ? (struct plan_box){0, 0, picture->width, picture->height} :
		plan_clip(choice.box, picture->width, picture->height);
}

static void timer_set(int64_t at) {
	timer_runs = true;
	struct itimerspec spec = {.it_value = {at / 1000000, at % 1000000 * 1000}};
	timerfd_settime(timer, TFD_TIMER_ABSTIME, &spec, NULL);
}

static void film_picture_at(const struct film_picture *from, int64_t time, bool again) {
	struct film_picture picture = *from;
	picture.part = part_of(&picture);
	given = now_us();
	if (!film_picture(&picture, time, again)) {
		broken = true;
		end(film_error());
	}
}

static void picture_came(const struct film_picture *picture, int64_t time) {
	static int parts_width, parts_height;
	if (ended != NULL) {
		if (picture->done != NULL) {
			picture->done(picture->data);
		}
		return;
	}
	if (began < 0) {
		began = due = time;
		parts_width = picture->width;
		parts_height = picture->height;
		sound_start(time);
		shared->begun = true;
		say("first picture");
	}
	/* A part is of the screen as it was; a screen or a window that has another
	 * size now goes on, fitted into the video's. */
	if (!whole && !choice.window &&
			(picture->width != parts_width || picture->height != parts_height)) {
		end("The screen changed its size");
		if (picture->done != NULL) {
			picture->done(picture->data);
		}
		return;
	}
	film_picture_at(picture, time, false);
	came = time;
	due = plan_due(due, time, 1000000 / frames_per_second);
	/* A little early, or a screen as fast as the video would show the next
	 * picture just before it is asked for, and give half as many. */
	timer_set(due - 1000000 / frames_per_second / 4);
}

static const char window_gone[] = "The window has gone";

static void picture_stopped(void) {
	end(choice.window ? window_gone : "The screen has gone");
}

static const struct take_app take_app = {
	.picture = picture_came,
	.stopped = picture_stopped,
};

/* The time the timer was set for: the next picture is due, or did not come.
 * Then the last one is given again, at once, as the card holds one back until
 * another follows, and every two seconds for the file's sake: all that a
 * screen that stands still costs besides its sound. */
static void time_up(void) {
	static int without; /* pictures left out, one after the other */
	if (!take_waiting()) {
		take_next();
		without = take_waiting() ? 0 : without + 1;
		if (without == without_seconds * frames_per_second) {
			end("There was no memory for more pictures");
			return;
		}
		/* The file goes on being written all the same. */
		const struct film_picture *last = without > 0 && now_us() - given > film_fragment_us ?
			take_latest() : NULL;
		if (last != NULL) {
			film_picture_at(last, now_us(), true);
		}
		timer_set(take_waiting() && came > 0 ? came + settle_us :
			now_us() + 1000000 / frames_per_second);
		return;
	}
	const struct film_picture *last = take_latest();
	if (last != NULL) {
		film_picture_at(last, now_us(), true);
		timer_set(now_us() + film_fragment_us);
	}
}

/* --- Recording ------------------------------------------------------------------------------ */

/* Waits for what happens next, until `until` (0: for ever). */
static void turn(int64_t until) {
	while (wl_display_prepare_read(display) != 0) {
		if (wl_display_dispatch_pending(display) < 0) {
			end("tw has gone");
			return;
		}
	}
	wl_display_flush(display);
	struct pollfd fds[3 + sound_streams] = {
		{.fd = wl_display_get_fd(display), .events = POLLIN},
		{.fd = stop_pipe[0], .events = POLLIN},
		{.fd = timer, .events = POLLIN},
	};
	/* What the last events have already decided is not slept on. */
	int64_t left = ended != NULL ? 0 : until == 0 ? -1 : until - now_us();
	size_t sounds = sound_poll(fds + 3);
	int ready = poll(fds, 3 + sounds, until == 0 && left < 0 ? -1 :
		left <= 0 ? 0 : (int)((left + 999) / 1000));
	if (ready > 0 && fds[0].revents != 0) {
		if (wl_display_read_events(display) < 0) {
			end("tw has gone");
			return;
		}
	} else {
		wl_display_cancel_read(display);
	}
	if (ready > 0 && fds[1].revents != 0) {
		char byte;
		ssize_t got = read(stop_pipe[0], &byte, 1);
		(void)got;
		end("");
	}
	if (ready > 0 && fds[2].revents != 0) {
		uint64_t count;
		if (read(timer, &count, sizeof(count)) > 0) {
			timer_runs = false;
			time_up();
		}
	}
	for (size_t i = 0; ready > 0 && i < sounds; i++) {
		if (fds[3 + i].revents != 0) {
			sound_read();
			break;
		}
	}
	if (wl_display_dispatch_pending(display) < 0) {
		end("tw has gone");
	}
	/* One that failed is asked for again, if not at once. */
	if (recording && !take_waiting() && !timer_runs) {
		timer_set(now_us() + 1000000 / frames_per_second);
	}
}

/* Opens the file and the encoder: on the card, else by the processor. */
static void film_begin(const char *path, bool sound) {
	int width, height;
	take_known(&width, &height);
	struct plan_box part = part_of(&(struct film_picture){.width = width, .height = height});
	if (part.width == 0) {
		unlink(path);
		refuse("There is nothing of the screen in that part");
	}
	plan_size(part.width, part.height, &video_width, &video_height);
	const char *device = take_device();
	/* TW_CLIP_PROCESSOR leaves the card out of it, to compare the two. */
	bool card = device != NULL && getenv("TW_CLIP_PROCESSOR") == NULL &&
		!shared->processor && film_card(device);
	for (int linear = 0; card && linear < 2; linear++) {
		struct film_picture blank;
		if (film_open(path, device, video_width, video_height, sound)) {
			if (take_into(true, linear == 1) && take_blank(&blank)) {
				blank.part = part_of(&blank);
				if (film_warm(&blank)) {
					say("%dx%d by the card%s", video_width, video_height, linear ? ", linear" : "");
					return;
				}
			}
			film_close(0);
		}
	}
	if (white > 0) {
		unlink(path);
		refuse("A screen in HDR takes an NVIDIA card with memory to spare");
	}
	if (!take_into(false, false) ||
			!film_open(path, NULL, video_width, video_height, sound)) {
		unlink(path);
		refuse(film_error()[0] != '\0' ? film_error() : "tw gives no picture that can be read");
	}
	say("%dx%d by the processor", video_width, video_height);
}

/* A dot where it is not recorded: beside what is, else on another screen. */
static void mark_beside(void) {
	struct screen *at = screen_named(choice.output);
	if (!whole && at != NULL) {
		int corner = plan_corner(choice.box, at->width, at->height, 3 * (dot_size + dot_margin));
		if (corner >= 0) {
			mark_show(at->output, corner, dot_size, dot_margin, dot_color);
			return;
		}
	}
	for (size_t i = 0; i < screen_count; i++) {
		if (&screens[i] != (whole ? screen : at)) {
			mark_show(screens[i].output, 0, dot_size, dot_margin, dot_color);
			return;
		}
	}
}

/* The file as programs paste it: a file manager and a browser take the file, a
 * terminal its name. */
static void copy(const char *path) {
	char *escaped = trash_escape(path), *uri = NULL;
	if (escaped == NULL || asprintf(&uri, "file://%s\r\n", escaped) < 0) {
		return;
	}
	const struct copy_type types[] = {
		{"text/uri-list", uri, strlen(uri)},
		{"text/plain;charset=utf-8", path, strlen(path)},
	};
	if (!copy_offer_types(seat_get(), types, LENGTH(types)) || !copy_leave(display, copy_ms)) {
		fprintf(stderr, "tw-clip: it could not be left on the clipboard\n");
	}
	free(uri);
	free(escaped);
}

static int record(void) {
	display = wl_display_connect(NULL);
	if (display == NULL) {
		refuse("no Wayland display");
	}
	alarm(setup_seconds);
	static struct wl_registry *registry; /* kept, as all of these, until the exit */
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	wl_display_roundtrip(display); /* the screens' names, the windows' identifiers */
	if (!take_globals() || windows == NULL) {
		refuse("the compositor gives no pictures of its screens");
	}
	tw_windows_v1_list(windows);
	while (!windows_said && wl_display_dispatch(display) >= 0) {
	}
	timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);

	begin_taking();
	int width, height;
	while (!take_known(&width, &height) && ended == NULL && wl_display_dispatch(display) >= 0) {
	}
	if (ended != NULL) {
		refuse(ended);
	}
	alarm(0);

	/* The dot is there while the encoder gets ready, and gone before the
	 * first picture is asked for. */
	struct screen *at = whole ? screen : screen_named(choice.output);
	if (start_ms > 0 && at != NULL) {
		mark_show(at->output, -1, start_dot_size, 0, dot_color);
		wl_display_roundtrip(display);
		wl_display_roundtrip(display);
	}
	if (at != NULL) {
		mark_awake(at->output);
	}
	int64_t shown = now_us();
	char *folder = path_user_folder("XDG_VIDEOS_DIR", "Videos");
	char *path = folder != NULL && file_make_path(folder, 0755) ?
		file_new_dated(folder, file_name, ".mp4") : NULL;
	if (path == NULL) {
		refuse("the videos folder cannot be written to");
	}
	snprintf(shared->path, sizeof(shared->path), "%s", path);
	film_tell(&shared->whole);
	bool sound = with_sound && sound_open(with_microphone);
	film_begin(path, sound);
	while (ended == NULL && now_us() < shown + (int64_t)start_ms * 1000) {
		turn(shown + (int64_t)start_ms * 1000);
	}
	mark_hide();
	mark_beside();
	if (scroll_lock_light) {
		shared->lit = true;
		mark_light(true);
	}

	recording = true;
	time_up();
	int64_t checked = now_us();
	while (ended == NULL) {
		turn(0);
		int64_t now = now_us();
		if (began >= 0) {
			sound_take(now, false, sound_give, NULL);
		}
		if (now - checked > check_us) {
			checked = now;
			if (film_crowded(least_free_mb)) {
				end("The drive is nearly full");
			}
		}
	}

	/* The next one's light must not be put out by this one. */
	mark_hide();
	if (shared->lit) {
		mark_light(false);
		shared->lit = false;
	}
	only_one_done(); /* the key begins another while this one is finished */
	if (began >= 0 && !broken) {
		sound_take(over, true, sound_give, NULL);
	}
	sound_close();
	bool finished = film_close(over);
	shared->finished = finished;
	say("the file is closed");
	wl_display_roundtrip(display);
	if (ended == window_gone && !take_closed()) {
		ended = "The screen changed how it shows the window";
	}
	take_end();
	wl_display_flush(display);
	if (began < 0) {
		unlink(path);
		if (ended[0] != '\0') {
			refuse(ended);
		}
		say("nothing was recorded");
		return 1;
	}
	if (!finished && shared->whole == 0) {
		unlink(path); /* not two seconds of it, and they do not play */
		refuse(film_error());
	}
	int64_t seconds = (over - began + 500000) / 1000000;
	char text[512];
	const char *why = finished ? ended : film_error();
	snprintf(text, sizeof(text), "%s%s%s, %d:%02d", why, why[0] != '\0' ? ". " : "",
		path_base(path), (int)(seconds / 60), (int)(seconds % 60));
	printf("%s\n", path);
	fflush(stdout);
	bool here = wl_display_get_error(display) == 0;
	if (here) {
		copy(path);
	}
	notify(finished ? here ? "Recording saved and copied" : "Recording saved" :
		"Recording cut short", text, why[0] != '\0');
	shared->said = true;
	free(path);
	free(folder);
	wl_display_disconnect(display);
	return finished ? 0 : 1;
}

/* The process that records died, rather than ended: what it left is made the
 * best of. True if it is worth another try, by the processor. */
static bool mourn(int status) {
	say("the recorder died of signal %d", WIFSIGNALED(status) ? WTERMSIG(status) : 0);
	if (shared->lit) {
		mark_light(false);
		shared->lit = false;
	}
	if (!shared->begun) {
		if (shared->path[0] != '\0') {
			unlink(shared->path);
			shared->path[0] = '\0';
		}
		if (!shared->processor && !told_to_stop) {
			shared->processor = true;
			return true;
		}
		refuse("The recorder crashed");
	}
	only_one_done();
	if (shared->finished) {
		/* The card's driver, on the way out: the recording is as it should be. */
		if (!shared->said) {
			printf("%s\n", shared->path);
			fflush(stdout);
			notify("Recording saved", path_base(shared->path), false);
		}
		return false;
	}
	if (shared->whole == 0) {
		unlink(shared->path); /* not two seconds of it, and they do not play */
		refuse("The recorder crashed as it began");
	}
	if (shared->whole > 0 && truncate(shared->path, (off_t)shared->whole) != 0) {
		say("the end could not be cut: %s", strerror(errno));
	}
	char text[512];
	snprintf(text, sizeof(text), "The recorder crashed. %s has what there was", path_base(shared->path));
	printf("%s\n", shared->path);
	fflush(stdout);
	notify("Recording cut short", text, true);
	return false;
}

int main(int argc, char *argv[]) {
	int first = argc > 1 && strcmp(argv[1], "-d") == 0 ? 2 : 1;
	verbose = first == 2;
	const char *what = argc == first + 1 ? argv[first] : "";
	bool region = strcmp(what, "region") == 0;
	choice.window = strcmp(what, "window") == 0;
	whole = strcmp(what, "screen") == 0;
	if (!region && !choice.window && !whole) {
		fprintf(stderr, "usage: tw-clip [-d] screen|window|region\n");
		return 1;
	}
	shared = mmap(NULL, sizeof(*shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (shared == MAP_FAILED) {
		return 1;
	}
	if (pipe2(stop_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
		return 1;
	}
	const struct sigaction stops = {.sa_handler = on_signal, .sa_flags = SA_RESTART};
	sigaction(SIGTERM, &stops, NULL);
	sigaction(SIGINT, &stops, NULL);
	sigaction(SIGHUP, &stops, NULL);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGXFSZ, SIG_IGN); /* an error like a full drive's */
	if (!only_one("tw-clip")) {
		return 1;
	}
	if (region && !choose()) {
		only_one_done();
		say("cancelled");
		return 1;
	}

	for (;;) {
		pid_t parent = getpid(), child = fork();
		if (child == 0) {
			prctl(PR_SET_PDEATHSIG, SIGTERM);
			if (getppid() != parent) {
				return 1;
			}
			return record();
		}
		if (child < 0) {
			refuse("no process to record in");
		}
		recorder = child;
		if (told_to_stop) {
			kill(child, SIGTERM); /* came before it was known to whom */
		}
		say("recorder: %d", (int)child);
		int status;
		while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
		}
		recorder = 0;
		if (WIFEXITED(status)) {
			return WEXITSTATUS(status);
		}
		if (!mourn(status)) {
			return shared->finished ? 0 : 1;
		}
	}
}

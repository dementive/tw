/*
 * Video and sound, by libmpv: it decodes and plays, drawn by its software
 * renderer into the viewer's own picture, so a window and the file manager's
 * Quick Look are shown by the same code. Frames are made only while the
 * video plays: mpv tells a thread-safe callback that a frame or an event is
 * waiting, which writes to an eventfd the viewer's loop waits on, and with the
 * video paused nothing runs. A module (module.h): videofiles.c says which
 * files are videos, and this is loaded for the first of them.
 */
#define _GNU_SOURCE
#include <math.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#include "../common/path.h"
#include "../common/ui.h"
#include "config.h"
#include "core.h"
#include "say.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

struct video {
	char *path;
	mpv_handle *mpv;
	mpv_render_context *render;
	bool have_frame;
	bool loaded, ended;
	bool paused, muted;
	double position, duration, volume, speed;
	double target; /* where the last seek was asked to go; mpv reports where it landed */
	bool looping;
	bool scrubbing;
	int drawn_second, drawn_along; /* what the controls last showed of the position */
	char error[200];
	long long click_time;
};

static struct video *shown;
static int wake_fd = -1;

/* --- mpv's callbacks, which come from threads of its own ------------------------------------------ */

static void wake_up(void *data) {
	(void)data;
	uint64_t one = 1;
	if (wake_fd >= 0 && write(wake_fd, &one, sizeof(one)) < 0) {
		/* the loop is gone */
	}
}

/* The frame that is waiting, taken and not drawn: nobody can see it, and mpv,
 * which waits for each to be taken, would fall behind the sound. */
static void frame_skip(struct video *v) {
	int skip = 1, zero = 0;
	mpv_render_param params[] = {
		{MPV_RENDER_PARAM_SKIP_RENDERING, &skip},
		{MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &zero},
		{MPV_RENDER_PARAM_INVALID, NULL},
	};
	mpv_render_context_render(v->render, params);
	mpv_render_context_report_swap(v->render);
	say("video frame skipped"); /* for the tests */
}

/* --- Where the position shows -------------------------------------------------------------------------- */

/* Where the bar is, in logical pixels: from `left` to `right`. */
static void bar_place(int width, int *left, int *right) {
	*left = padding + 28;
	*right = width - padding - 190;
}

/* How far along the bar the position is, in logical pixels. */
static int bar_along(const struct video *v, int width) {
	int left, right;
	bar_place(width, &left, &right);
	return v->duration > 0 ? (int)((right - left) * MIN(MAX(v->position / v->duration, 0.0), 1.0)) : 0;
}

/* --- Properties and events --------------------------------------------------------------------------- */

static void playing_changed(struct video *v) {
	core_inhibit(v->loaded && !v->paused && !v->ended);
}

static void events_handle(struct video *v) {
	for (;;) {
		mpv_event *event = mpv_wait_event(v->mpv, 0);
		if (event->event_id == MPV_EVENT_NONE) {
			break;
		}
		switch (event->event_id) {
		case MPV_EVENT_FILE_LOADED:
			v->loaded = true;
			say("video loaded %s", path_base(v->path));
			playing_changed(v);
			core_redraw();
			break;
		case MPV_EVENT_END_FILE: {
			mpv_event_end_file *end = event->data;
			if (end->reason == MPV_END_FILE_REASON_ERROR) {
				snprintf(v->error, sizeof(v->error), "%s", mpv_error_string(end->error));
				say("video failed %s", v->error);
			} else {
				say("video ended");
			}
			v->ended = true;
			playing_changed(v);
			core_redraw();
			break;
		}
		case MPV_EVENT_PROPERTY_CHANGE: {
			mpv_event_property *property = event->data;
			if (property->format == MPV_FORMAT_NONE || property->data == NULL) {
				break;
			}
			if (strcmp(property->name, "time-pos") == 0 && property->format == MPV_FORMAT_DOUBLE) {
				v->position = *(double *)property->data;
				/* The time is shown in whole seconds and the bar in whole pixels: a position that
				 * changes neither, as most of the many a second do, is nothing to draw. */
				if ((int)v->position == v->drawn_second && bar_along(v, core_width()) == v->drawn_along) {
					break;
				}
			} else if (strcmp(property->name, "duration") == 0 && property->format == MPV_FORMAT_DOUBLE) {
				v->duration = *(double *)property->data;
			} else if (strcmp(property->name, "pause") == 0 && property->format == MPV_FORMAT_FLAG) {
				v->paused = *(int *)property->data != 0;
				playing_changed(v);
			} else if (strcmp(property->name, "volume") == 0 && property->format == MPV_FORMAT_DOUBLE) {
				v->volume = *(double *)property->data;
			} else if (strcmp(property->name, "mute") == 0 && property->format == MPV_FORMAT_FLAG) {
				v->muted = *(int *)property->data != 0;
			} else if (strcmp(property->name, "eof-reached") == 0 && property->format == MPV_FORMAT_FLAG) {
				/* With keep-open the file is not unloaded at its end: it pauses on its last frame. */
				bool at_end = *(int *)property->data != 0;
				if (at_end && !v->ended) {
					say("video ended");
				}
				v->ended = at_end;
				playing_changed(v);
			}
			core_redraw();
			break;
		}
		case MPV_EVENT_VIDEO_RECONFIG:
			core_redraw();
			break;
		default:
			break;
		}
	}
	if (v->render != NULL) {
		uint64_t flags = mpv_render_context_update(v->render);
		if ((flags & MPV_RENDER_UPDATE_FRAME) != 0) {
			v->have_frame = true;
			if (core_suspended()) {
				frame_skip(v);
			}
			core_redraw();
		}
	}
}

static void ready(void) {
	uint64_t count;
	if (wake_fd >= 0 && read(wake_fd, &count, sizeof(count)) < 0) {
		/* nothing to read */
	}
	if (shown != NULL) {
		events_handle(shown);
	}
}

/* --- Opening ------------------------------------------------------------------------------------------ */

static void command(struct video *v, const char *a, const char *b, const char *c, const char *d) {
	const char *args[] = {a, b, c, d, NULL};
	mpv_command_async(v->mpv, 0, args);
}

static void *video_open(const char *path, char *error, size_t error_length) {
	struct video *v = calloc(1, sizeof(*v));
	if (v == NULL) {
		return NULL;
	}
	v->path = strdup(path);
	v->volume = 100;
	v->speed = 1;
	v->mpv = mpv_create();
	if (v->mpv == NULL) {
		snprintf(error, error_length, "Cannot start the player");
		free(v->path);
		free(v);
		return NULL;
	}
	/* The player is only a decoder and a clock here: no controls of its own, no
	 * scripts, none of the owner's mpv settings (they are for mpv's own window).
	 * The scripts that come with it are each a thread and an interpreter, and
	 * its clipboard a connection to the compositor; a player too old to know one
	 * of them refuses the option, which is as good. */
	static const char *const options[][2] = {
		{"config", "no"}, {"terminal", "no"}, {"load-scripts", "no"}, {"ytdl", "no"}, {"osc", "no"},
		{"osd-level", "0"}, {"input-default-bindings", "no"}, {"input-vo-keyboard", "no"},
		{"input-cursor", "no"}, {"cursor-autohide", "no"}, {"keep-open", "yes"}, {"vo", "libmpv"},
		{"audio-display", "embedded-first"}, {"idle", "yes"}, {"msg-level", "all=no"},
		{"load-stats-overlay", "no"}, {"load-console", "no"}, {"load-auto-profiles", "no"},
		{"load-select", "no"}, {"load-positioning", "no"}, {"load-commands", "no"},
		{"load-context-menu", "no"}, {"clipboard-backends", ""},
		{"access-references", "no"}, /* a playlist in a file named .mp4 must not lead out of it */
		{"demuxer-lavf-o", "protocol_whitelist=[file,crypto,data]"}, /* nor a session description to the network */
	};
	for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); i++) {
		mpv_set_option_string(v->mpv, options[i][0], options[i][1]);
	}
	if (verbose) {
		/* With -d, what the player says goes to stderr. */
		mpv_set_option_string(v->mpv, "terminal", "yes");
		mpv_set_option_string(v->mpv, "msg-level", "all=warn");
	}
	mpv_set_option_string(v->mpv, "hwdec", video_hwdec);
	const char *output = getenv("TW_VIEW_AO"); /* for the tests, which have no sound card */
	if (output == NULL) {
		output = video_audio_output;
	}
	if (output[0] != '\0') {
		mpv_set_option_string(v->mpv, "ao", output);
	}
	if (mpv_initialize(v->mpv) < 0) {
		snprintf(error, error_length, "Cannot start the player");
		mpv_terminate_destroy(v->mpv);
		free(v->path);
		free(v);
		return NULL;
	}
	mpv_render_param params[] = {{MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_SW}, {MPV_RENDER_PARAM_INVALID, NULL}};
	if (mpv_render_context_create(&v->render, v->mpv, params) < 0) {
		snprintf(error, error_length, "This player cannot draw into a picture");
		mpv_terminate_destroy(v->mpv);
		free(v->path);
		free(v);
		return NULL;
	}
	if (wake_fd < 0) {
		wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	}
	mpv_set_wakeup_callback(v->mpv, wake_up, NULL);
	mpv_render_context_set_update_callback(v->render, wake_up, NULL);
	mpv_observe_property(v->mpv, 0, "time-pos", MPV_FORMAT_DOUBLE);
	mpv_observe_property(v->mpv, 0, "duration", MPV_FORMAT_DOUBLE);
	mpv_observe_property(v->mpv, 0, "pause", MPV_FORMAT_FLAG);
	mpv_observe_property(v->mpv, 0, "volume", MPV_FORMAT_DOUBLE);
	mpv_observe_property(v->mpv, 0, "mute", MPV_FORMAT_FLAG);
	mpv_observe_property(v->mpv, 0, "eof-reached", MPV_FORMAT_FLAG);
	shown = v;
	core_watch(wake_fd, ready);
	command(v, "loadfile", path, NULL, NULL);
	return v;
}

static void video_close(void *state) {
	struct video *v = state;
	core_inhibit(false);
	core_watch(wake_fd, NULL);
	if (shown == v) {
		shown = NULL;
	}
	/* The render context goes before the player. */
	mpv_render_context_free(v->render);
	mpv_terminate_destroy(v->mpv);
	free(v->path);
	free(v);
}

/* --- Drawing --------------------------------------------------------------------------------------------- */

static void time_text(double seconds, char *out, size_t length) {
	if (!(seconds >= 0)) {
		seconds = 0;
	}
	int total = (int)seconds;
	if (total >= 3600) {
		snprintf(out, length, "%d:%02d:%02d", total / 3600, total / 60 % 60, total % 60);
	} else {
		snprintf(out, length, "%d:%02d", total / 60, total % 60);
	}
}

static void video_draw(void *state, int width, int height) {
	struct video *v = state;
	int area_h = ui_px(height - status_height);
	struct picture *canvas = ui_canvas();
	ui_font(font_size);
	if (v->have_frame && v->error[0] == '\0') {
		int size[2] = {MIN(ui_width_px(), canvas->width), MIN(area_h, canvas->height)};
		size_t stride = (size_t)canvas->width * 4;
		int zero = 0;
		mpv_render_param params[] = {
			{MPV_RENDER_PARAM_SW_SIZE, size},
			{MPV_RENDER_PARAM_SW_FORMAT, (void *)"bgr0"},
			{MPV_RENDER_PARAM_SW_STRIDE, &stride},
			{MPV_RENDER_PARAM_SW_POINTER, canvas->pixels},
			{MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &zero},
			{MPV_RENDER_PARAM_INVALID, NULL},
		};
		mpv_render_context_render(v->render, params);
		mpv_render_context_report_swap(v->render);
	} else {
		ui_font(font_size + 2);
		ui_text(padding * 2, padding * 2, path_base(v->path), width - 4 * padding, colour_text);
		ui_font(font_size);
		ui_text(padding * 2, padding * 2 + ui_line_height() * 2, v->error[0] != '\0' ? v->error : v->loaded ? "" : "Opening\xe2\x80\xa6",
			width - 4 * padding, colour_dim);
	}
	/* The controls, in the strip at the bottom. */
	int line = ui_line_height(), top = height - status_height;
	ui_fill(0, top, width, status_height, colour_panel);
	int left, right;
	bar_place(width, &left, &right);
	ui_text(padding, top + (status_height - line) / 2, v->ended ? "\xe2\x96\xa0" : v->paused ? "\xe2\x96\xb6" : "\xe2\x8f\xb8",
		24, colour_text);
	int bar_y = top + status_height / 2 - 2;
	ui_round(left, bar_y, right - left, 4, 2, colour_line, 255);
	v->drawn_second = (int)v->position;
	v->drawn_along = bar_along(v, width);
	if (v->duration > 0) {
		ui_round(left, bar_y, MAX(4, v->drawn_along), 4, 2, colour_accent, 255);
		ui_round(left + v->drawn_along - 5, bar_y - 3, 10, 10, 5, 0xffffff, 255);
	}
	char now[32], total[32], text[96];
	time_text(v->position, now, sizeof(now));
	time_text(v->duration, total, sizeof(total));
	snprintf(text, sizeof(text), "%s / %s   %s%.0f%%", now, total, v->muted ? "muted " : "", v->volume);
	ui_text(right + 12, top + (status_height - line) / 2, text, width - right - 12 - padding, colour_dim);
}

/* --- Input --------------------------------------------------------------------------------------------------- */

static long long now_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void seek_to(struct video *v, double seconds, bool exact) {
	char text[32];
	snprintf(text, sizeof(text), "%.3f", MAX(0, seconds));
	command(v, "seek", text, exact ? "absolute" : "absolute+keyframes", NULL);
	say("video seek %s%s", text, exact ? " exactly" : "");
	v->position = seconds; /* shown at once, not when mpv says */
	v->target = seconds;
	core_redraw();
}

static void seek_by(struct video *v, double seconds) {
	char text[32];
	snprintf(text, sizeof(text), "%.1f", seconds);
	command(v, "seek", text, "relative", NULL);
}

static void toggle_pause(struct video *v) {
	if (v->ended) {
		seek_to(v, 0, true);
		v->ended = false;
		say("video restarted");
	}
	command(v, "cycle", "pause", NULL, NULL);
}

static void volume_by(struct video *v, double step) {
	v->volume = MIN(MAX(v->volume + step, 0), 130);
	char text[32];
	snprintf(text, sizeof(text), "%.0f", v->volume);
	command(v, "set", "volume", text, NULL);
	core_redraw();
}

static bool video_key(void *state, xkb_keysym_t sym, const char *text, unsigned mods) {
	struct video *v = state;
	(void)text;
	if ((mods & WIN_SHIFT) != 0 && (sym == XKB_KEY_Left || sym == XKB_KEY_Right)) {
		seek_by(v, sym == XKB_KEY_Left ? -10 : 10);
		return true;
	}
	if ((mods & ~(unsigned)WIN_SHIFT) != 0) {
		return false;
	}
	switch (sym) {
	case XKB_KEY_space:
		if (core_embedded()) {
			return false; /* Space closes Quick Look */
		}
		toggle_pause(v);
		return true;
	case XKB_KEY_p:
	case XKB_KEY_k:
		toggle_pause(v);
		return true;
	case XKB_KEY_comma:
		seek_by(v, -5);
		return true;
	case XKB_KEY_period:
		seek_by(v, 5);
		return true;
	case XKB_KEY_Up:
		volume_by(v, 5);
		return true;
	case XKB_KEY_Down:
		volume_by(v, -5);
		return true;
	case XKB_KEY_m:
		command(v, "cycle", "mute", NULL, NULL);
		return true;
	case XKB_KEY_Home:
		seek_to(v, 0, true);
		return true;
	case XKB_KEY_l:
		v->looping = !v->looping;
		mpv_set_property_string(v->mpv, "loop-file", v->looping ? "inf" : "no");
		return true;
	case XKB_KEY_bracketleft:
	case XKB_KEY_bracketright: {
		v->speed = MIN(MAX(v->speed * (sym == XKB_KEY_bracketright ? 1.25 : 0.8), 0.25), 4);
		char speed[32];
		snprintf(speed, sizeof(speed), "%.3f", v->speed);
		command(v, "set", "speed", speed, NULL);
		return true;
	}
	case XKB_KEY_f:
		core_fullscreen_toggle();
		return true;
	default:
		return false;
	}
}

static bool video_button(void *state, int x, int y, unsigned button, bool pressed, unsigned mods) {
	struct video *v = state;
	(void)mods;
	int height = core_height();
	if (button != 0x110) {
		return false;
	}
	/* A drag along the bar is over wherever the button is let go. */
	if (!pressed && v->scrubbing) {
		v->scrubbing = false;
		seek_to(v, v->target, true); /* where it was let go, exactly */
		return true;
	}
	int left, right;
	bar_place(core_width(), &left, &right);
	if (y >= height - status_height) {
		if (pressed && x >= left - 6 && x <= right + 6 && v->duration > 0) {
			v->scrubbing = true;
			seek_to(v, v->duration * MIN(MAX((double)(x - left) / (right - left), 0.0), 1.0), false);
		} else if (pressed && x < left - 6) {
			toggle_pause(v);
		}
		return true;
	}
	if (!pressed) {
		return true;
	}
	long long now = now_ms();
	if (now - v->click_time < 350) {
		core_fullscreen_toggle();
		v->click_time = 0;
	} else {
		v->click_time = now;
		toggle_pause(v);
	}
	return true;
}

static void video_motion(void *state, int x, int y, unsigned mods) {
	struct video *v = state;
	(void)mods;
	if (x == -1 && y == -1) {
		v->scrubbing = false; /* the pointer was taken away, button and all */
	}
	if (v->scrubbing && v->duration > 0) {
		int left, right;
		bar_place(core_width(), &left, &right);
		seek_to(v, v->duration * MIN(MAX((double)(x - left) / (right - left), 0.0), 1.0), false);
	}
}

static bool video_scroll(void *state, int x, int y, int delta, bool wheel, unsigned mods) {
	struct video *v = state;
	(void)x;
	(void)y;
	(void)mods;
	volume_by(v, wheel ? -5.0 * delta : -delta / 8.0);
	return true;
}

/* --- Information -------------------------------------------------------------------------------------------------- */

static char *property(struct video *v, const char *name) {
	return mpv_get_property_string(v->mpv, name);
}

static void video_info(void *state, struct infobuf *out) {
	struct video *v = state;
	char *container = property(v, "file-format"), *video = property(v, "video-format"), *audio = property(v, "audio-codec-name");
	char *w = property(v, "video-params/w"), *h = property(v, "video-params/h"), *fps = property(v, "container-fps");
	char *rate = property(v, "audio-params/samplerate"), *channels = property(v, "audio-params/channel-count");
	char *hwdec = property(v, "hwdec-current");
	char total[32];
	time_text(v->duration, total, sizeof(total));
	if (container != NULL) {
		info_add(out, "Container", "%s", container);
	}
	info_add(out, "Duration", "%s", total);
	if (video != NULL) {
		info_add(out, "Video", "%s, %s \xc3\x97 %s%s%s", video, w != NULL ? w : "?", h != NULL ? h : "?",
			fps != NULL ? ", " : "", fps != NULL ? fps : "");
	}
	if (audio != NULL) {
		info_add(out, "Audio", "%s, %s Hz, %s channels", audio, rate != NULL ? rate : "?", channels != NULL ? channels : "?");
	}
	if (hwdec != NULL && strcmp(hwdec, "no") != 0) {
		info_add(out, "Decoding", "by the graphics chip (%s), copied back", hwdec);
	}
	mpv_free(container);
	mpv_free(video);
	mpv_free(audio);
	mpv_free(w);
	mpv_free(h);
	mpv_free(fps);
	mpv_free(rate);
	mpv_free(channels);
	mpv_free(hwdec);
}

const struct renderer tw_view_video = {
	.name = "video",
	.open = video_open,
	.close = video_close,
	.draw = video_draw,
	.key = video_key,
	.button = video_button,
	.motion = video_motion,
	.scroll = video_scroll,
	.info = video_info,
};

/*
 * Idle handling: darken an OLED screen after a while without input, power
 * the outputs off after a longer one, lock the session after one longer still
 * and, on a machine that may (machines.h), send it to sleep; and let a video
 * player or a fullscreen window hold all of it off while it is on screen.
 *
 * This is built in rather than left to a helper such as swayidle: no extra
 * process, and it can do what a helper cannot, which is tell every client to
 * stop drawing while nobody can see it.
 *
 * Cost: one timer. It is not re-armed on every input event; input only
 * records a timestamp, and when the timer fires it does what is due and
 * sleeps until the next thing is. That is at most one wakeup per timeout
 * while the machine is in use, and once the outputs are off none unless the
 * lock is still to come. While inhibited the timer fires at most once
 * more and is not set again until the inhibitor lets go, and while the user
 * is on another VT it is not set at all.
 *
 * As the screen goes off and comes back on, a command runs
 * (screen_off_command, screen_on_command): tw-power lets the keyboards and
 * mice plugged in sleep meanwhile. One process each time.
 *
 * Sleep is tw-sleep's (apps/sleep/): tw says when nobody is there by starting
 * it, and that somebody is by ending it. It waits for whoever still works,
 * sends the machine to sleep, and again after each time something other than
 * a person woke it; the screens stay dark all the while. When a person did,
 * it exits, and tw turns them on. It waits on the bus and costs no wakeups.
 */
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wlr/backend/session.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>

#include "tw.h"
#include "config.h"

struct tw_idle_inhibitor {
	struct tw_server *server;
	struct wlr_idle_inhibitor_v1 *inhibitor;
	struct wl_listener destroy;
};

/* The user is on another VT: tw gets no input and has no outputs, so it
 * cannot tell whether anybody is there. */
static bool away(const struct tw_server *server) {
	return server->session != NULL && !server->session->active;
}

/* What the screen's time to go off counts from: the last input, or a later
 * notification that turned it on (idle_wake()). Locking counts from input
 * alone. */
static int64_t blank_clock(const struct tw_server *server) {
	return server->woken_ms > server->last_activity_ms ?
		server->woken_ms : server->last_activity_ms;
}

/* Whether a screen that is on gains from a darker picture. Without one the
 * timer is not set for dimming either. */
static bool oled_shown(struct tw_server *server) {
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (output_in_use(output) && output_oled(output)) {
			return true;
		}
	}
	return false;
}

/* Lays dim_color over the OLED screens, or takes it away. The shade is there
 * only meanwhile: no cost otherwise, and one repaint each time. */
static void set_dimmed(struct tw_server *server, bool dimmed) {
	if (server->dimmed == dimmed) {
		return;
	}
	server->dimmed = dimmed;
	wlr_log(WLR_DEBUG, "screen %s", dimmed ? "dimmed" : "no longer dimmed");
	if (!dimmed) {
		if (server->dim_tree != NULL) {
			wlr_scene_node_destroy(&server->dim_tree->node);
			server->dim_tree = NULL;
		}
		return;
	}
	server->dim_tree = wlr_scene_tree_create(&server->scene->tree);
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (server->dim_tree == NULL || !output_in_use(output) || !output_oled(output)) {
			continue;
		}
		struct wlr_box box;
		wlr_output_layout_get_box(server->output_layout, output->wlr_output, &box);
		struct wlr_scene_rect *shade = wlr_scene_rect_create(server->dim_tree,
			box.width, box.height, dim_color);
		if (shade != NULL) {
			wlr_scene_node_set_position(&shade->node, box.x, box.y);
		}
	}
}

/* Sets the timer for whatever is due next: dimming, blanking, locking or sleep.
 * Call when one of those has just happened, the screen came back on, an
 * inhibitor let go or the user came back to tw's VT; never per input event
 * (see the top of this file). */
static void idle_timer_start(struct tw_server *server) {
	if (server->idle_timer == NULL) {
		return;
	}
	if (away(server)) {
		/* Nothing is due: coming back is activity. */
		wl_event_source_timer_update(server->idle_timer, 0);
		return;
	}
	int64_t next = 0; /* when the next step is due, on now_ms()'s clock; 0 if none */
	if (!server->blanked && server->blank_after_ms > 0) {
		next = blank_clock(server) + server->blank_after_ms;
	}
	if (!server->blanked && !server->dimmed && server->dim_after_ms > 0 && oled_shown(server)) {
		int64_t due = blank_clock(server) + server->dim_after_ms;
		if (next == 0 || due < next) {
			next = due;
		}
	}
	if (!server->locked && server->lock_after_ms > 0) {
		int64_t due = server->last_activity_ms + server->lock_after_ms;
		if (next == 0 || due < next) {
			next = due;
		}
	}
	if (server->sleep_after_ms > 0 && server->sleeper_exit == NULL && !server->sleep_failed) {
		int64_t due = server->last_activity_ms + server->sleep_after_ms;
		if (next == 0 || due < next) {
			next = due;
		}
	}
	int64_t wait = next - now_ms();
	wl_event_source_timer_update(server->idle_timer,
		next == 0 ? 0 : (wait > 0 ? (int)wait : 1));
}

/* The idle clock starts over: the user did something, or something that
 * held it off let go. */
static void idle_clock_restart(struct tw_server *server) {
	server->last_activity_ms = now_ms();
	server->sleep_failed = false;
}

/* Somebody is there, or tw cannot tell. handle_sleeper_exit() reaps it. */
static void sleeper_stop(struct tw_server *server) {
	if (server->sleeper_exit != NULL) {
		kill(server->sleeper, SIGTERM);
	}
}

static int handle_sleeper_exit(int fd, uint32_t mask, void *data) {
	struct tw_server *server = data;
	int status = 0;
	while (waitpid(server->sleeper, &status, 0) < 0 && errno == EINTR) {
	}
	wl_event_source_remove(server->sleeper_exit);
	server->sleeper_exit = NULL;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
		wlr_log(WLR_DEBUG, "somebody woke the machine");
		if (!away(server)) {
			idle_activity(server);
		}
	} else if (WIFEXITED(status)) {
		wlr_log(WLR_ERROR, "failed: %s", sleep_command);
		server->sleep_failed = true;
	}
	/* Ended by tw: the clock has started over by then. */
	idle_timer_start(server);
	return 0;
}

/* Nobody has been here for long: tw-sleep sees to the rest. Locked first, so
 * that whoever wakes the machine finds the lock screen. */
static void sleeper_start(struct tw_server *server) {
	if (server->lock_after_ms > 0 && !server->locked) {
		lock_now(server);
	}
	wlr_log(WLR_DEBUG, "nobody here, %s", sleep_command);
	pid_t pid = fork();
	if (pid == 0) {
		child_reset();
		execl("/bin/sh", "sh", "-c", sleep_command, (char *)NULL);
		_exit(127);
	}
	if (pid > 0) {
		server->sleeper = pid;
		server->sleeper_exit = child_watch(server, pid, handle_sleeper_exit, server);
	}
	if (server->sleeper_exit == NULL) {
		wlr_log(WLR_ERROR, "could not start %s", sleep_command);
		server->sleep_failed = true;
	}
}

/*
 * Turns every output in use off, or on those that are off. An output that
 * refuses to come on (a GPU still waking, a monitor still training its link)
 * is tried again on later input; see idle_activity().
 */
static void outputs_power(struct tw_server *server, bool on) {
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		/* The laptop's own screen behind a closed lid, or one turned off
		 * with the monitors tool, stays off. */
		if (!output_in_use(output) || (on && output->wlr_output->enabled)) {
			continue;
		}
		if (!output_set_power(output, on)) {
			wlr_log(WLR_ERROR, "failed to power %s output %s",
				on ? "on" : "off", output->wlr_output->name);
		} else if (on) {
			wlr_output_schedule_frame(output->wlr_output);
		}
	}
}

static int screen_off(const struct tw_server *server) {
	return server->blanked;
}

static void set_blanked(struct tw_server *server, bool blanked) {
	if (server->blanked == blanked) {
		return;
	}
	if (blanked) {
		/* No overview on a screen that goes dark; it comes back to the
		 * normal view. */
		strip_overview_close(server);
		set_dimmed(server, false);
	}
	server->blanked = blanked;
	outputs_power(server, !blanked);
	graphics_update(server);
	runner_run(&server->screen_commands);

	/* Suspends every window while the screen is off, resumes them after. */
	strip_arrange(server);
	strip_screens_changed(server);
	if (!blanked) {
		idle_timer_start(server);
	}
}

static int handle_idle_timer(void *data) {
	struct tw_server *server = data;
	/* The timer is started again when the inhibitor goes away, or when the
	 * user comes back to this VT. */
	if (server->idle_inhibited || away(server)) {
		return 0;
	}
	int64_t idle_ms = now_ms() - server->last_activity_ms;
	/* Nobody has been here for long: lock before the screen goes dark, if it
	 * is not already, so that whoever wakes it finds the lock screen. */
	if (!server->locked && server->lock_after_ms > 0 && idle_ms >= server->lock_after_ms) {
		lock_now(server);
		if (!server->locked) {
			/* The locker went since tw started: a lock still due would
			 * keep this timer firing. */
			server->lock_after_ms = 0;
		}
	}
	/* The screen goes off sooner and by itself: nobody needs to unlock it. */
	if (!server->blanked && server->blank_after_ms > 0 &&
			now_ms() - blank_clock(server) >= server->blank_after_ms) {
		set_blanked(server, true);
	}
	if (!server->blanked && server->dim_after_ms > 0 && oled_shown(server) &&
			now_ms() - blank_clock(server) >= server->dim_after_ms) {
		set_dimmed(server, true);
	}
	if (server->sleep_after_ms > 0 && server->sleeper_exit == NULL &&
			!server->sleep_failed && idle_ms >= server->sleep_after_ms) {
		set_blanked(server, true);
		sleeper_start(server);
	}
	idle_timer_start(server);
	return 0;
}

void idle_activity(struct tw_server *server) {
	idle_clock_restart(server);
	sleeper_stop(server);
	/* What the frame cap on battery held back shows at once. */
	outputs_release_frames(server);
	wlr_idle_notifier_v1_notify_activity(server->idle_notifier, server->seat);
	if (server->dimmed) {
		set_dimmed(server, false);
		idle_timer_start(server); /* it was set for what comes after dimming */
	}
	if (server->blanked) {
		set_blanked(server, false);
	} else if (server->last_activity_ms - server->lit_check_ms >= 1000) {
		/* An output that should be on and is not (it refused to come on, or
		 * to be set up) is tried again, at most once a second: one that
		 * goes on refusing must not fill the log at the pointer's rate. */
		server->lit_check_ms = server->last_activity_ms;
		outputs_power(server, true);
	}
}

/* The user switched to another VT, or back. wlroots has taken the outputs
 * away on leaving and brings them back on return. */
static void handle_session_active(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, session_active);
	if (!away(server)) {
		/* Coming back is activity: the outputs come on, if they were
		 * off, and the idle clock starts over. */
		idle_activity(server);
	} else {
		sleeper_stop(server);
	}
	idle_timer_start(server); /* stops it while away */
}

void action_blank(struct tw_server *server, const union tw_arg *arg) {
	set_blanked(server, true);
}

void idle_outputs_changed(struct tw_server *server) {
	/* Dimmed again at once if that is still due, where the screens are now. */
	set_dimmed(server, false);
	idle_timer_start(server);
}

void idle_unlocked(struct tw_server *server) {
	/* Locked, the timer had no lock to wait for, and may have had nothing. */
	idle_clock_restart(server);
	idle_timer_start(server);
}

void idle_wake(struct tw_server *server) {
	/* Behind a closed lid with no monitor there is nothing to be seen. */
	if (away(server) || (server->lid.closed && server->lid.others == 0)) {
		return;
	}
	server->woken_ms = now_ms();
	set_dimmed(server, false);
	if (server->blanked) {
		set_blanked(server, false); /* sets the timer */
	} else {
		idle_timer_start(server);
	}
}

/* Whether a window that holds the screen on is on screen: a fullscreen one,
 * or one a rule says does (`inhibit_idle`). That counts as an inhibitor: a
 * video or a game is watched, not typed at, and many ask nothing (a browser
 * playing in fullscreen, a game through X11). Scrolled away, on a screen that
 * is off or behind the lock, its node is disabled. */
static bool held_shown(struct tw_server *server) {
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		struct tw_workspace *workspace = output_workspace(output);
		if (workspace == NULL) {
			continue;
		}
		if (workspace_fullscreen(workspace) != NULL || workspace_holds_idle(workspace)) {
			return true;
		}
	}
	return false;
}

/* `dying` is an inhibitor that is being destroyed but is still in the list. */
static void update_inhibited(struct tw_server *server, struct wlr_idle_inhibitor_v1 *dying) {
	bool inhibited = false;
	struct wlr_idle_inhibitor_v1 *inhibitor;
	wl_list_for_each(inhibitor, &server->idle_inhibit_manager->inhibitors, link) {
		/* Only what is on screen counts: a paused player on another
		 * workspace must not keep the display lit. */
		if (inhibitor != dying && surface_visible(server, inhibitor->surface)) {
			inhibited = true;
			break;
		}
	}
	inhibited = inhibited || held_shown(server);
	if (inhibited == server->idle_inhibited) {
		return;
	}
	server->idle_inhibited = inhibited;
	wlr_idle_notifier_v1_set_inhibited(server->idle_notifier, inhibited);
	if (inhibited) {
		set_dimmed(server, false); /* a video that began by itself */
	} else {
		/* The idle clock starts over when the inhibitor goes away, unless
		 * that was because the screen went off. */
		if (!server->blanked) {
			idle_clock_restart(server);
		}
		idle_timer_start(server);
	}
}

void idle_update_inhibited(struct tw_server *server) {
	update_inhibited(server, NULL);
}

static void handle_inhibitor_destroy(struct wl_listener *listener, void *data) {
	struct tw_idle_inhibitor *inhibitor = wl_container_of(listener, inhibitor, destroy);
	wl_list_remove(&inhibitor->destroy.link);
	update_inhibited(inhibitor->server, inhibitor->inhibitor);
	free(inhibitor);
}

static void handle_new_inhibitor(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_idle_inhibitor);
	struct wlr_idle_inhibitor_v1 *wlr_inhibitor = data;

	/* Without the destroy listener we would not learn that the screen may
	 * blank again, so an inhibitor we cannot track is simply not honoured. */
	struct tw_idle_inhibitor *inhibitor = calloc(1, sizeof(*inhibitor));
	if (inhibitor == NULL) {
		return;
	}
	inhibitor->server = server;
	inhibitor->inhibitor = wlr_inhibitor;
	inhibitor->destroy.notify = handle_inhibitor_destroy;
	wl_signal_add(&wlr_inhibitor->events.destroy, &inhibitor->destroy);
	update_inhibited(server, NULL);
}

void idle_init(struct tw_server *server) {
	server->last_activity_ms = now_ms();
	/* For clients that track idleness themselves (swayidle, chat status). */
	server->idle_notifier = wlr_idle_notifier_v1_create(server->display);
	server->idle_inhibit_manager = wlr_idle_inhibit_v1_create(server->display);
	server->new_idle_inhibitor.notify = handle_new_inhibitor;
	wl_signal_add(&server->idle_inhibit_manager->events.new_inhibitor,
		&server->new_idle_inhibitor);

	/* A lock nobody can open is worse than none (lock_now() refuses one), and
	 * one that is due and refused would keep the timer firing. */
	if (server->lock_after_ms > 0 && !program_installed(locker)) {
		wlr_log(WLR_INFO, "not locking when idle: not installed: %s", locker);
		server->lock_after_ms = 0;
	}
	/* Only a tw that runs the machine: one inside another session or on the
	 * headless backend would put the real machine's keyboards to sleep. The
	 * tests say otherwise by pointing TW_SYS at a made-up machine. */
	bool machine = machine_managed(server);
	server->screen_commands = (struct tw_runner){
		.server = server,
		.state = screen_off,
		.commands = {machine ? screen_on_command : "", machine ? screen_off_command : ""},
	};
	if (server->sleep_after_ms > 0 && (!machine || !program_installed(sleep_command))) {
		wlr_log(WLR_INFO, "not sending the machine to sleep: %s", !machine ?
			"another session runs it" : "tw-sleep is not installed");
		server->sleep_after_ms = 0;
	}
	server->idle_timer = wl_event_loop_add_timer(server->loop, handle_idle_timer, server);
	if (server->idle_timer == NULL) {
		wlr_log(WLR_ERROR, "cannot time idleness: the screen will not blank, "
			"the session lock or the machine sleep by itself");
		server->dim_after_ms = server->blank_after_ms = server->sleep_after_ms = 0;
	}
	idle_timer_start(server);
	if (server->session != NULL) {
		server->session_active.notify = handle_session_active;
		wl_signal_add(&server->session->events.active, &server->session_active);
	}
}

void idle_finish(struct tw_server *server) {
	runner_finish(&server->screen_commands);
	if (server->sleeper_exit != NULL) {
		sleeper_stop(server); /* init reaps it */
		wl_event_source_remove(server->sleeper_exit);
		server->sleeper_exit = NULL;
	}
	wl_list_remove(&server->new_idle_inhibitor.link);
	if (server->session != NULL) {
		wl_list_remove(&server->session_active.link);
	}
	if (server->idle_timer != NULL) {
		wl_event_source_remove(server->idle_timer);
	}
}

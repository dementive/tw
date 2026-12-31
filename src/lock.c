/*
 * Session lock (ext-session-lock-v1), the protocol tw-lock uses.
 *
 * tw draws no lock screen itself. While locked it hides every window behind
 * an opaque curtain, gives input only to the lock client's surfaces, and runs
 * no key bindings. If the lock client dies the session stays locked behind
 * the curtain; a new lock client can then take over and unlock.
 *
 * tw can also lock by itself (lock_now()): the curtain comes down at once and
 * the locker is started to take over the lock, exactly as it would take over
 * from a locker that died. So nothing is visible from the moment the lock is
 * due, however long the locker takes to start.
 *
 * The lock client is told the session is locked only once the curtain is on
 * every screen, as the protocol requires: a frame drawn with it has been
 * presented on each output that is on (output.c), so a locker that waits for
 * the `locked` event returns only once nothing unlocked can be seen.
 */
#include <stdlib.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/util/log.h>

#include "tw.h"
#include "config.h"

struct tw_lock {
	struct tw_server *server;
	struct wlr_session_lock_v1 *session_lock;
	bool confirmed; /* it was told the session is locked */
	/* Parent of the lock surfaces; destroying it removes them all. */
	struct wlr_scene_tree *tree;
	struct wl_list surfaces; /* tw_lock_surface.link */
	struct wl_listener new_surface;
	struct wl_listener unlock;
	struct wl_listener destroy;
};

struct tw_lock_surface {
	struct wl_list link; /* tw_lock.surfaces */
	struct tw_lock *lock;
	struct wlr_session_lock_surface_v1 *lock_surface;
	/* Placed and shown by lock_surface_arrange(). The surface's own tree
	 * inside it is wlroots', shown while the surface is mapped: on that
	 * alone, a lock surface whose output left the layout before its first
	 * picture would appear at 0,0, over another output's. */
	struct wlr_scene_tree *tree;
	int width, height; /* last size sent, to avoid redundant configures */
	struct wl_listener commit; /* until its first picture, then detached */
	struct wl_listener destroy;
};

struct wlr_surface *lock_keyboard_surface(struct tw_server *server) {
	if (server->lock == NULL) {
		return NULL;
	}
	/* Prefer the surface on the output the user works on. */
	struct tw_output *primary = output_focused(server);
	struct tw_lock_surface *surface, *any = NULL;
	wl_list_for_each(surface, &server->lock->surfaces, link) {
		if (primary != NULL && surface->lock_surface->output == primary->wlr_output) {
			return surface->lock_surface->surface;
		}
		/* Then one that is on screen (lock_surface_arrange()). */
		if (any == NULL || surface->tree->node.enabled) {
			any = surface;
		}
	}
	return any != NULL ? any->lock_surface->surface : NULL;
}

void lock_confirm(struct tw_server *server) {
	struct tw_lock *lock = server->lock;
	if (lock == NULL || lock->confirmed || !server->locked) {
		return;
	}
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		/* One that is off, or that tw could not set up to draw on, shows
		 * nothing the curtain would have to cover. */
		if (output->wlr_output->enabled && !output->curtain_shown &&
				wlr_scene_get_scene_output(server->scene, output->wlr_output) != NULL) {
			return;
		}
	}
	lock->confirmed = true;
	wlr_session_lock_v1_send_locked(lock->session_lock);
	wlr_log(WLR_DEBUG, "session locked");
}

static void lock_surface_arrange(struct tw_lock_surface *surface) {
	struct tw_server *server = surface->lock->server;
	struct wlr_box box;
	wlr_output_layout_get_box(server->output_layout, surface->lock_surface->output, &box);
	/* An output out of the layout (the laptop's own screen behind a closed
	 * lid) shows nothing, and its lock surface must not land on another. */
	wlr_scene_node_set_enabled(&surface->tree->node, !wlr_box_empty(&box));
	if (wlr_box_empty(&box)) {
		return;
	}
	wlr_scene_node_set_position(&surface->tree->node, box.x, box.y);
	if (box.width != surface->width || box.height != surface->height) {
		surface->width = box.width;
		surface->height = box.height;
		wlr_session_lock_surface_v1_configure(surface->lock_surface,
			(uint32_t)box.width, (uint32_t)box.height);
	}
}

void lock_arrange(struct tw_server *server) {
	/* The curtain covers every output, whatever the lock client draws. */
	struct wlr_box extents;
	wlr_output_layout_get_box(server->output_layout, NULL, &extents);
	wlr_scene_node_set_position(&server->lock_background->node, extents.x, extents.y);
	wlr_scene_rect_set_size(server->lock_background, extents.width, extents.height);

	if (server->lock != NULL) {
		struct tw_lock_surface *surface;
		wl_list_for_each(surface, &server->lock->surfaces, link) {
			lock_surface_arrange(surface);
		}
	}
}

/* Its first picture is in the scene (wlroots' own commit listener ran
 * first). If it is under the pointer, which rests as the locker usually
 * arrives, the pointer goes to it without waiting for the mouse to move: a
 * click reaches it, and it can hide the cursor. The map signal would be too
 * early: it comes before the scene has the picture. */
static void handle_surface_commit(struct wl_listener *listener, void *data) {
	struct tw_lock_surface *surface = wl_container_of(listener, surface, commit);
	if (!surface->lock_surface->surface->mapped) {
		return;
	}
	wl_list_remove(&surface->commit.link);
	wl_list_init(&surface->commit.link);
	pointer_refocus(surface->lock->server);
}

static void handle_surface_destroy(struct wl_listener *listener, void *data) {
	struct tw_lock_surface *surface = wl_container_of(listener, surface, destroy);
	struct tw_server *server = surface->lock->server;
	wl_list_remove(&surface->commit.link);
	wl_list_remove(&surface->destroy.link);
	wl_list_remove(&surface->link);
	/* The wl_surface may outlive its role (its output was unplugged). */
	wlr_scene_node_destroy(&surface->tree->node);
	free(surface);
	focus_update(server);
}

static void handle_new_surface(struct wl_listener *listener, void *data) {
	struct tw_lock *lock = wl_container_of(listener, lock, new_surface);
	struct wlr_session_lock_surface_v1 *lock_surface = data;

	struct tw_lock_surface *surface = calloc(1, sizeof(*surface));
	if (surface == NULL) {
		wl_resource_post_no_memory(lock_surface->resource);
		return;
	}
	surface->lock = lock;
	surface->lock_surface = lock_surface;
	surface->tree = wlr_scene_tree_create(lock->tree);
	if (surface->tree == NULL ||
			wlr_scene_subsurface_tree_create(surface->tree, lock_surface->surface) == NULL) {
		if (surface->tree != NULL) {
			wlr_scene_node_destroy(&surface->tree->node);
		}
		free(surface);
		wl_resource_post_no_memory(lock_surface->resource);
		return;
	}
	/* After the scene tree's: wlroots runs listeners in order. */
	surface->commit.notify = handle_surface_commit;
	wl_signal_add(&lock_surface->surface->events.commit, &surface->commit);
	surface->destroy.notify = handle_surface_destroy;
	wl_signal_add(&lock_surface->events.destroy, &surface->destroy);
	wl_list_insert(&lock->surfaces, &surface->link);

	lock_surface_arrange(surface);
	focus_update(lock->server);
}

static void handle_unlock(struct wl_listener *listener, void *data) {
	/* The lock object is destroyed right after; handle_destroy() frees it. */
	struct tw_lock *lock = wl_container_of(listener, lock, unlock);
	struct tw_server *server = lock->server;
	server->locked = false;
	agent_lock_changed(server);
	wlr_scene_node_set_enabled(&server->lock_tree->node, false);
	wlr_log(WLR_DEBUG, "session unlocked");
	idle_unlocked(server);
}

static void handle_destroy(struct wl_listener *listener, void *data) {
	struct tw_lock *lock = wl_container_of(listener, lock, destroy);
	struct tw_server *server = lock->server;

	/* wlroots destroyed the lock surfaces first, so the list is empty. */
	wl_list_remove(&lock->new_surface.link);
	wl_list_remove(&lock->unlock.link);
	wl_list_remove(&lock->destroy.link);
	wlr_scene_node_destroy(&lock->tree->node);
	server->lock = NULL;
	free(lock);

	if (server->locked) {
		wlr_log(WLR_ERROR, "the lock client went away without unlocking; staying locked");
	}
	/* Unlocked: windows and focus come back. Abandoned: the keyboard goes
	 * nowhere until a new lock client takes over. */
	focus_update(server);
	strip_arrange(server);
}

/* Brings the curtain down: windows lose the keyboard, are hidden and are told
 * to stop drawing. */
static void lock_enter(struct tw_server *server) {
	if (server->locked) {
		return;
	}
	/* The lock screen is not a zoomed-out desktop. */
	strip_overview_close(server);
	server->locked = true;
	/* A recording of a window would go on showing it behind the curtain. */
	windows_locked(server); /* before a recording hears of its end */
	agent_lock_changed(server);
	windows_capture_stop(server);
	/* Each output's next frame shows the curtain; lock_confirm() waits for
	 * them to be on screen. */
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		output->curtain_shown = false;
		output->lock_seq = output->wlr_output->commit_seq;
	}
	lock_arrange(server);
	wlr_scene_node_set_enabled(&server->lock_tree->node, true);
	/* Whatever holds the keyboard or the pointer lets go: an open menu, a
	 * drag. focus_update() ends them as it moves the keyboard, but during a
	 * drag it is nowhere already, and may have nowhere to go yet. */
	struct wlr_seat *seat = server->seat;
	if (seat->drag != NULL && seat->drag->source != NULL) {
		/* Its program hears that it was cancelled. */
		wlr_data_source_destroy(seat->drag->source);
	}
	wlr_seat_keyboard_end_grab(seat);
	wlr_seat_pointer_end_grab(seat);
	focus_update(server);
	strip_arrange(server);
}

/* Checked each time: a key press must not run a locker that an update
 * removed, only to find out that it is gone. */
static void locker_start(struct tw_server *server) {
	server->locker_started_ms = now_ms();
	spawn_installed(locker);
}

void lock_now(struct tw_server *server) {
	if (server->locked) {
		return;
	}
	if (!program_installed(locker)) {
		wlr_log(WLR_ERROR, "not locking: the locker (%s) is not installed", locker);
		return;
	}
	lock_enter(server);
	locker_start(server);
	wlr_log(WLR_DEBUG, "session locked, waiting for the locker");
}

void action_lock(struct tw_server *server, const union tw_arg *arg) {
	lock_now(server);
}

void lock_key_pressed(struct tw_server *server) {
	if (!server->locked || server->lock != NULL) {
		return;
	}
	/* At most one a second: the locker needs a moment to arrive, and the
	 * user may well be typing a password at the black screen meanwhile. */
	if (server->locker_started_ms != 0 && now_ms() - server->locker_started_ms < 1000) {
		return;
	}
	locker_start(server);
}

static void handle_new_lock(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, new_lock);
	struct wlr_session_lock_v1 *session_lock = data;

	/* One lock client at a time. Taking over is allowed only when the
	 * previous one is gone. */
	if (server->lock != NULL) {
		wlr_session_lock_v1_destroy(session_lock);
		return;
	}
	struct tw_lock *lock = calloc(1, sizeof(*lock));
	struct wlr_scene_tree *tree = lock != NULL ? wlr_scene_tree_create(server->lock_tree) : NULL;
	if (tree == NULL) {
		free(lock);
		wlr_session_lock_v1_destroy(session_lock);
		return;
	}
	lock->server = server;
	lock->session_lock = session_lock;
	lock->tree = tree;
	wl_list_init(&lock->surfaces);

	lock->new_surface.notify = handle_new_surface;
	wl_signal_add(&session_lock->events.new_surface, &lock->new_surface);
	lock->unlock.notify = handle_unlock;
	wl_signal_add(&session_lock->events.unlock, &lock->unlock);
	lock->destroy.notify = handle_destroy;
	wl_signal_add(&session_lock->events.destroy, &lock->destroy);

	server->lock = lock;
	lock_enter(server);
	/* At once if the curtain is on screen already: a new locker taking
	 * over, or the screens are off. */
	lock_confirm(server);
}

void lock_init(struct tw_server *server) {
	static const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	server->lock_background = wlr_scene_rect_create(server->lock_tree, 0, 0, black);
	wlr_scene_node_set_enabled(&server->lock_tree->node, false);

	server->lock_manager = wlr_session_lock_manager_v1_create(server->display);
	server->new_lock.notify = handle_new_lock;
	wl_signal_add(&server->lock_manager->events.new_lock, &server->new_lock);
}

void lock_finish(struct tw_server *server) {
	wl_list_remove(&server->new_lock.link);
}

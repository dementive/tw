/*
 * What the open windows want of the graphics card: all of it while a game
 * runs, room beside others while an editor is open and somebody is there, else
 * nothing. tw says so
 * by running a command as it changes (graphics_commands), and knows nothing of
 * who listens.
 *
 * A game counts for as long as its window is there and fullscreen, also on a
 * workspace nobody looks at: somebody who looks something up in between comes
 * back to it. So this goes by the windows and not by what is on screen.
 *
 * Cost: a look over the open windows as one opens, closes, goes fullscreen or
 * leaves it, or the screens go off or on, and a process each time the answer is
 * another.
 */
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_content_type_v1.h>
#include <wlr/types/wlr_xdg_shell.h>

#include "tw.h"
#include "config.h"

static bool listed(const char *const *names, size_t count, const char *app_id) {
	for (size_t i = 0; app_id != NULL && i < count; i++) {
		if (strcmp(names[i], app_id) == 0) {
			return true;
		}
	}
	return false;
}

static enum tw_graphics window_wants(const struct tw_window *window) {
	const char *app_id = window->xdg_toplevel->app_id;
	if (listed(game_editors, LENGTH(game_editors), app_id)) {
		return TW_GRAPHICS_SHARED;
	}
	if (!window->fullscreen || listed(not_games, LENGTH(not_games), app_id)) {
		return TW_GRAPHICS_FREE;
	}
	enum wp_content_type_v1_type type = wlr_surface_get_content_type_v1(
		window->server->content_type, window->xdg_toplevel->base->surface);
	return type == WP_CONTENT_TYPE_V1_TYPE_VIDEO || type == WP_CONTENT_TYPE_V1_TYPE_PHOTO ?
		TW_GRAPHICS_FREE : TW_GRAPHICS_TAKEN;
}

static void window_look(const struct tw_window *window, void *data) {
	enum tw_graphics *most = data, wants = window_wants(window);
	*most = wants > *most ? wants : *most;
}

static int wanted(const struct tw_server *server) {
	return (int)server->graphics;
}

void graphics_update(struct tw_server *server) {
	enum tw_graphics now = TW_GRAPHICS_FREE;
	windows_each(server, window_look, &now);
	if (now == TW_GRAPHICS_SHARED && server->blanked) {
		now = TW_GRAPHICS_FREE; /* an editor left open, and nobody works in it */
	}
	if (now != server->graphics) {
		server->graphics = now;
		runner_run(&server->graphics_commands);
	}
}

void graphics_init(struct tw_server *server) {
	/* Only a tw that runs the machine, as for screen_commands (idle.c). */
	bool machine = server->session != NULL || getenv("TW_SYS") != NULL;
	server->graphics_commands = (struct tw_runner){.server = server, .state = wanted};
	for (size_t i = 0; i < TW_GRAPHICS_STATES; i++) {
		server->graphics_commands.commands[i] = machine ? graphics_commands[i] : "";
	}
}

void graphics_finish(struct tw_server *server) {
	/* The windows are gone by now: the word that the card is free may still
	 * be on its way, and finishes on its own. tw-session gives it again. */
	runner_finish(&server->graphics_commands);
}

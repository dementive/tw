/*
 * What the open windows want of the graphics card: all of it while a game
 * runs, room beside others while a program is open that shares it (Blender)
 * and somebody is there, else nothing. tw says so by running a command as it
 * changes (graphics_commands), and knows nothing of who listens.
 *
 * A game counts for as long as its window is there and fullscreen, also on a
 * workspace nobody looks at: somebody who looks something up in between comes
 * back to it. So this goes by the windows and not by what is on screen.
 *
 * A game somebody is making (own_games) runs in a window as often as not, and
 * for a minute at a time. It is known by where its program's file is, and
 * counts from its window's first commit: it has drawn nothing by then, and
 * whoever fills the card is told before the game has loaded much.
 *
 * Cost: a look over the open windows as one opens, closes, goes fullscreen or
 * leaves it, or the screens go off or on; one link read as a window opens; and
 * a process each time the answer is another.
 */
#define _GNU_SOURCE /* realpath() */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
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
	if (listed(graphics_sharers, LENGTH(graphics_sharers), app_id)) {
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
		now = TW_GRAPHICS_FREE; /* left open, and nobody works in it */
	}
	if (server->own_games > 0 && !server->blanked) {
		now = TW_GRAPHICS_TAKEN;
	}
	if (now != server->graphics) {
		server->graphics = now;
		runner_run(&server->graphics_commands);
	}
}

/* Whether the window's program is one somebody is making: its file lies in one
 * of the directories of own_games. */
static bool is_own_game(const struct tw_window *window) {
	const struct tw_server *server = window->server;
	if (server->home == NULL ||
			listed(not_games, LENGTH(not_games), window->xdg_toplevel->app_id)) {
		return false;
	}
	pid_t pid = 0;
	wl_client_get_credentials(window->xdg_toplevel->base->client->client, &pid, NULL, NULL);
	char link[32], program[PATH_MAX];
	snprintf(link, sizeof(link), "/proc/%d/exe", (int)pid);
	ssize_t length = readlink(link, program, sizeof(program) - 1);
	if (length < 0) {
		return false;
	}
	program[length] = '\0';
	size_t home = strlen(server->home);
	if (strncmp(program, server->home, home) != 0 || program[home] != '/') {
		return false;
	}
	for (size_t i = 0; i < LENGTH(own_games); i++) {
		size_t dir = strlen(own_games[i]);
		if (strncmp(program + home + 1, own_games[i], dir) == 0 &&
				program[home + 1 + dir] == '/') {
			return true;
		}
	}
	return false;
}

void graphics_window_new(struct tw_window *window) {
	/* One that was closed and shows again has a first commit again. */
	if (!window->own_game && is_own_game(window)) {
		window->own_game = true;
		window->server->own_games++;
		graphics_update(window->server);
	}
}

void graphics_window_gone(struct tw_window *window) {
	if (window->own_game) {
		window->own_game = false;
		window->server->own_games--;
		graphics_update(window->server);
	}
}

void graphics_init(struct tw_server *server) {
	const char *home = getenv("HOME");
	server->home = home != NULL && home[0] == '/' ? realpath(home, NULL) : NULL;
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
	free(server->home);
	server->home = NULL;
}

/*
 * The agent (docs/agent.md): the connection to the one tw-agent tw started,
 * which windows it works in, what it asks of tw as a whole, and the user's
 * keys for it. What is sent to a window is agent_input.c's, what it shows
 * agent_look.c's, the clipboard agent_clip.c's.
 *
 * tw starts tw-agent and the program it works for when the key is pressed, and
 * makes the global for that one connection: before, and once it is gone, there
 * is nothing of all this but a NULL pointer.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>

#include "agent.h"
#include "config.h"
#include "tw-agent-v1-protocol.h"
#include "xdg-shell-protocol.h"

/* How long after a program was started its windows are still the agent's. */
#define START_MS 60000
/* A window the user called for comes within this long. */
#define CALLED_MS 3000
#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77
#endif

/* --- Requests -------------------------------------------------------------- */

static void agent_observe(struct tw_agent_held *held, uint32_t serial);

static bool revision_equal(struct tw_agent_revision a, struct tw_agent_revision b) {
	return a.epoch == b.epoch && a.layout == b.layout && a.visual == b.visual;
}

static bool sends_input(const struct tw_agent_request *request) {
	return request->kind != TW_AGENT_SETTLE && request->kind != TW_AGENT_CAPTURE &&
		request->kind != TW_AGENT_OBSERVE;
}

static void request_free(struct tw_agent *agent, struct tw_agent_request *request) {
	if (agent->drag == request) {
		agent_let_go(agent); /* it ends in the middle */
	}
	wl_list_remove(&request->link);
	if (request->fd >= 0) {
		close(request->fd);
	}
	free(request->text);
	free(request);
}

void agent_done(struct tw_agent_held *held, const struct tw_agent_request *request,
		uint32_t status) {
	tw_agent_window_v1_send_done(held->resource, request->serial, status);
}

/* Does what can be done of the oldest request. 0 once it is answered, else in
 * how many ms to look again. */
static int request_step(struct tw_agent_held *held, struct tw_agent_request *request) {
	const struct tw_agent *agent = held->agent;
	if (request->since == 0) {
		request->since = now_ms();
	}
	if (request->kind == TW_AGENT_SETTLE) {
		return agent_settle(held, request);
	}
	uint32_t status = held->window == NULL ? TW_AGENT_V1_STATUS_GONE :
		sends_input(request) && (request->cancelled || agent->stopped) ? TW_AGENT_V1_STATUS_STOPPED :
		agent->server->locked ? TW_AGENT_V1_STATUS_LOCKED :
		request->if_still && held->came && request->steps == 0 ? (request->at > 0 ? TW_AGENT_V1_STATUS_BUSY :
		TW_AGENT_V1_STATUS_CAME) : TW_AGENT_V1_STATUS_OK;
	struct tw_agent_revision expected = request->observed, observed = held->observation;
	if (status == TW_AGENT_V1_STATUS_OK && expected.epoch != 0 &&
			!revision_equal(expected, observed)) {
		status = TW_AGENT_V1_STATUS_CAME;
	}
	if (status == TW_AGENT_V1_STATUS_OK) {
		switch (request->kind) {
		case TW_AGENT_OBSERVE:
			agent_observe(held, request->serial);
			return 0;
		case TW_AGENT_CAPTURE:
			status = agent_capture(held, request);
			break;
		case TW_AGENT_PASTE:
			status = agent_paste(held, request) ? TW_AGENT_V1_STATUS_OK : TW_AGENT_V1_STATUS_FAILED;
			break;
		default:
			return agent_input(held, request);
		}
	}
	agent_done(held, request, status);
	return 0;
}

static void agent_run(struct tw_agent_held *held) {
	int wait = 0;
	if (held->running) {
		return;
	}
	held->running = true;
	while (wait == 0 && !wl_list_empty(&held->requests)) {
		struct tw_agent_request *request = wl_container_of(held->requests.prev, request, link);
		wait = request_step(held, request);
		if (wait == 0) {
			request_free(held->agent, request);
		}
	}
	held->running = false;
	wl_event_source_timer_update(held->timer, wait);
}

static int handle_timer(void *data) {
	agent_run(data);
	return 0;
}

/* A request the client made; it is run once it is filled in. */
static struct tw_agent_request *request_new(struct wl_resource *resource, enum tw_agent_kind kind,
		uint32_t serial) {
	struct tw_agent_held *held = wl_resource_get_user_data(resource);
	struct tw_agent_request *request = calloc(1, sizeof(*request));
	if (request == NULL) {
		wl_resource_post_no_memory(resource);
		return NULL;
	}
	request->kind = kind;
	request->serial = serial;
	request->fd = -1;
	if (sends_input(request)) {
		request->scope = held->input_scope;
		request->if_still = held->next_if_still;
		held->next_if_still = false;
		request->observed = held->next_observed;
		held->next_observed = (struct tw_agent_revision){0};
	}
	wl_list_insert(&held->requests, &request->link);
	if (kind != TW_AGENT_CAPTURE && kind != TW_AGENT_OBSERVE) {
		agent_works(held);
	}
	return request;
}

static void window_click(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		int32_t x, int32_t y, uint32_t button, uint32_t count, uint32_t modifiers) {
	struct tw_agent_request *request = request_new(resource, TW_AGENT_CLICK, serial);
	if (request != NULL) {
		request->x = x;
		request->y = y;
		request->button = button;
		request->count = count < 10 ? count : 10;
		request->modifiers = modifiers;
		agent_run(wl_resource_get_user_data(resource));
	}
}

static void window_drag(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		int32_t x, int32_t y, int32_t to_x, int32_t to_y, uint32_t button, uint32_t modifiers) {
	struct tw_agent_request *request = request_new(resource, TW_AGENT_DRAG, serial);
	if (request != NULL) {
		request->x = x;
		request->y = y;
		request->to_x = to_x;
		request->to_y = to_y;
		request->button = button;
		request->modifiers = modifiers;
		agent_run(wl_resource_get_user_data(resource));
	}
}

static int notches(int32_t count) {
	return count < -100 ? -100 : count > 100 ? 100 : count;
}

static void window_scroll(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		int32_t x, int32_t y, int32_t right, int32_t down, uint32_t modifiers) {
	struct tw_agent_request *request = request_new(resource, TW_AGENT_SCROLL, serial);
	if (request != NULL) {
		request->x = x;
		request->y = y;
		request->to_x = notches(right);
		request->to_y = notches(down);
		request->modifiers = modifiers;
		agent_run(wl_resource_get_user_data(resource));
	}
}

static void window_key(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		uint32_t keysym, uint32_t modifiers) {
	struct tw_agent_request *request = request_new(resource, TW_AGENT_KEY, serial);
	if (request != NULL) {
		request->sym = keysym;
		request->modifiers = modifiers;
		agent_run(wl_resource_get_user_data(resource));
	}
}

static void window_text(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		const char *text) {
	struct tw_agent_request *request = request_new(resource, TW_AGENT_TEXT, serial);
	if (request != NULL) {
		request->text = strdup(text);
		if (request->text == NULL) {
			wl_resource_post_no_memory(resource);
			return;
		}
		agent_run(wl_resource_get_user_data(resource));
	}
}

static void window_paste(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		const char *mime_type, int32_t fd, uint32_t size) {
	struct tw_agent_request *request = request_new(resource, TW_AGENT_PASTE, serial);
	if (request == NULL) {
		close(fd);
		return;
	}
	request->fd = fd;
	request->size = size;
	request->text = strdup(mime_type);
	if (request->text == NULL) {
		wl_resource_post_no_memory(resource);
		return;
	}
	agent_run(wl_resource_get_user_data(resource));
}

static void window_settle(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		uint32_t quiet, uint32_t first, uint32_t limit) {
	enum { most = 600000 };
	struct tw_agent_request *request = request_new(resource, TW_AGENT_SETTLE, serial);
	if (request != NULL) {
		request->quiet = quiet < most ? quiet : most;
		request->first = first < most ? first : most;
		request->limit = limit < most ? limit : most;
		agent_run(wl_resource_get_user_data(resource));
	}
}

static void window_capture(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		int32_t x, int32_t y, int32_t width, int32_t height, int32_t fd, uint32_t to_width,
		uint32_t to_height) {
	struct tw_agent_request *request = request_new(resource, TW_AGENT_CAPTURE, serial);
	if (request == NULL) {
		close(fd);
		return;
	}
	request->x = x;
	request->y = y;
	request->width = width;
	request->height = height;
	request->fd = fd;
	request->to_width = to_width;
	request->to_height = to_height;
	agent_run(wl_resource_get_user_data(resource));
}

static void window_mark(struct wl_client *client, struct wl_resource *resource, uint32_t number,
		int32_t x, int32_t y, int32_t width, int32_t height) {
	struct tw_agent_held *held = wl_resource_get_user_data(resource);
	if (width > 0 && height > 0 && (held->agent->server->locked || held->agent->stopped)) {
		return;
	}
	agent_works(held);
	agent_mark(held, number, &(struct wlr_box){x, y, width, height});
}

static void window_wait(struct wl_client *client, struct wl_resource *resource, uint32_t quiet) {
	agent_wait(wl_resource_get_user_data(resource), quiet);
}

static void resource_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void window_still(struct wl_client *client, struct wl_resource *resource, uint32_t serial) {
	struct tw_agent_request *request = request_new(resource, TW_AGENT_STILL, serial);
	if (request != NULL) {
		request->guard = true;
		request->if_still = false;
		agent_run(wl_resource_get_user_data(resource));
	}
}

static void window_wait_user(struct wl_client *client, struct wl_resource *resource, uint32_t serial) {
	if (request_new(resource, TW_AGENT_STILL, serial) != NULL) {
		agent_run(wl_resource_get_user_data(resource));
	}
}

static void window_clear_marks(struct wl_client *client, struct wl_resource *resource) {
	struct tw_agent_held *held = wl_resource_get_user_data(resource);
	for (size_t i = 0; i < LENGTH(held->mark); i++) {
		if (held->mark[i].box.width > 0) {
			agent_mark(held, (uint32_t)i, &(struct wlr_box){0});
		}
	}
}

static void window_quiet(struct wl_client *client, struct wl_resource *resource) {
	agent_quiet(wl_resource_get_user_data(resource));
}

static void window_only_if_still(struct wl_client *client, struct wl_resource *resource) {
	struct tw_agent_held *held = wl_resource_get_user_data(resource);
	held->next_if_still = true;
}

static void window_observe(struct wl_client *client, struct wl_resource *resource, uint32_t serial) {
	if (request_new(resource, TW_AGENT_OBSERVE, serial) != NULL) {
		agent_run(wl_resource_get_user_data(resource));
	}
}

static void window_only_if_observed(struct wl_client *client, struct wl_resource *resource,
		uint32_t epoch, uint32_t layout, uint32_t visual) {
	struct tw_agent_held *held = wl_resource_get_user_data(resource);
	held->next_observed = (struct tw_agent_revision){epoch, layout, visual};
}

/* A commit can change several counters and the popup box. Read them together
 * once all its listeners have run. Cancellation and teardown remove the idle. */
static void notify_cancel(struct tw_agent_held *held) {
	if (held->notify_idle != NULL) {
		wl_event_source_remove(held->notify_idle);
		held->notify_idle = NULL;
	}
	held->notify_serial = 0;
}

static void notify_surface(void *data) {
	struct tw_agent_held *held = data;
	uint32_t serial = held->notify_serial;
	held->notify_idle = NULL;
	held->notify_serial = 0;
	agent_observe(held, serial);
}

void agent_changed(struct tw_agent_held *held) {
	if (held->notify_serial == 0) {
		return;
	}
	uint32_t status = held->window == NULL ? TW_AGENT_V1_STATUS_GONE :
		held->agent->server->locked ? TW_AGENT_V1_STATUS_LOCKED :
		held->agent->stopped ? TW_AGENT_V1_STATUS_STOPPED : TW_AGENT_V1_STATUS_OK;
	if (status != TW_AGENT_V1_STATUS_OK) {
		tw_agent_window_v1_send_done(held->resource, held->notify_serial, status);
		notify_cancel(held);
	} else if (held->notify_idle == NULL) {
		held->notify_idle = wl_event_loop_add_idle(held->agent->server->loop, notify_surface, held);
		if (held->notify_idle == NULL) {
			wl_resource_post_no_memory(held->resource);
		}
	}
}

static void window_notify_change(struct wl_client *client, struct wl_resource *resource,
		uint32_t serial, uint32_t epoch, uint32_t layout, uint32_t visual) {
	struct tw_agent_held *held = wl_resource_get_user_data(resource);
	notify_cancel(held);
	held->notify_serial = serial;
	if (epoch == 0 || !revision_equal(held->observation, (struct tw_agent_revision){epoch, layout, visual}) ||
			held->window == NULL || held->agent->server->locked || held->agent->stopped) {
		agent_changed(held);
	}
}

static void window_input_scope(struct wl_client *client, struct wl_resource *resource, uint32_t scope) {
	struct tw_agent_held *held = wl_resource_get_user_data(resource);
	held->input_scope = scope;
}

static const struct tw_agent_window_v1_interface window_impl = {
	.input_scope = window_input_scope,
	.clear_marks = window_clear_marks,
	.wait_user = window_wait_user,
	.quiet = window_quiet,
	.destroy = resource_destroy,
	.click = window_click,
	.drag = window_drag,
	.scroll = window_scroll,
	.key = window_key,
	.text = window_text,
	.paste = window_paste,
	.settle = window_settle,
	.capture = window_capture,
	.mark = window_mark,
	.wait = window_wait,
	.still = window_still,
	.only_if_still = window_only_if_still,
	.observe = window_observe,
	.only_if_observed = window_only_if_observed,
	.notify_change = window_notify_change,
};

/* --- Windows it works in ----------------------------------------------------- */

/* The pointer or the keyboard of the agent is in this window, or a menu of it. */
static bool surface_of(const struct wlr_surface *surface, const struct tw_agent_held *held) {
	return surface != NULL && wl_resource_get_client(surface->resource) == held->client;
}

/* The window is let go of, or gone. */
static void held_end(struct tw_agent_held *held) {
	struct tw_agent *agent = held->agent;
	struct tw_window *window = held->window;
	if (window == NULL) {
		return;
	}
	if (surface_of(agent->pointer, held) || surface_of(agent->keyboard, held)) {
		agent_let_go(agent);
	}
	/* A menu nobody would close any more. */
	struct tw_agent_menu *menu;
	wl_list_for_each(menu, &agent->menus, link) {
		if (menu->held == held) {
			xdg_popup_send_popup_done(menu->popup->resource);
			menu->held = NULL;
		}
	}
	agent_look_end(held);
	window->held = NULL;
	held->window = NULL;
}

static void held_gone(struct wl_resource *resource) {
	struct tw_agent_held *held = wl_resource_get_user_data(resource);
	struct tw_agent_request *request, *next;
	struct tw_server *server = held->agent->server;
	notify_cancel(held);
	bool was = held->window != NULL;
	held_end(held);
	wl_list_for_each_safe(request, next, &held->requests, link) {
		request_free(held->agent, request);
	}
	wl_event_source_remove(held->timer);
	wl_list_remove(&held->link);
	free(held);
	if (was) {
		strip_arrange(server); /* out of sight it is suspended again */
	}
}

void agent_window_gone(struct tw_window *window) {
	if (window->server->agent != NULL && agent_window_own(window)) {
		agent_note_end(window->server->agent, TW_AGENT_V1_NOTE_END_CLOSED);
	}
	struct tw_agent_held *held = window->held;
	if (held != NULL) {
		held_end(held);
		agent_changed(held);
		tw_agent_window_v1_send_closed(held->resource);
		agent_run(held);
	}
}

/* The window the user speaks to the agent in. What is written there is their
 * word, so the agent has no hands in it. */
bool agent_window_own(const struct tw_window *window) {
	const char *app_id = window->xdg_toplevel->app_id;
	return app_id != NULL && strcmp(app_id, agent_program.app_id) == 0;
}

static int program_of(const struct tw_agent_held *held) {
	pid_t pid = 0;
	uid_t user;
	gid_t group;
	if (!held->x11) {
		wl_client_get_credentials(held->client, &pid, &user, &group);
	}
	return pid;
}

static bool peer_alive(const struct wl_client *client) {
	int process;
	socklen_t length = sizeof(process);
	if (getsockopt(wl_client_get_fd((struct wl_client *)client), SOL_SOCKET, SO_PEERPIDFD, &process, &length) != 0) {
		return false;
	}
	struct pollfd pollfd = {.fd = process, .events = POLLIN};
	bool alive = poll(&pollfd, 1, 0) == 0;
	close(process);
	return alive;
}

struct same_title {
	const struct tw_window *window;
	pid_t pid;
	bool duplicate;
};

static void compare_title(struct tw_window *window, void *data) {
	struct same_title *same = data;
	const char *title = window->xdg_toplevel->title;
	if (same->duplicate || window == same->window || title == NULL ||
			strcmp(title, same->window->xdg_toplevel->title) != 0) {
		return;
	}
	pid_t pid = 0;
	wl_client_get_credentials(wl_resource_get_client(window->xdg_toplevel->resource), &pid, NULL, NULL);
	same->duplicate = pid == same->pid;
}

static void agent_observe(struct tw_agent_held *held, uint32_t serial) {
	struct tw_server *server = held->agent->server;
	struct tw_window *window = held->window;
	struct tw_agent_revision *observed = &held->observation;
	const struct wlr_surface_state *surface = &window->xdg_toplevel->base->surface->current;
	struct wlr_box geometry = window_geometry(window);
	if (observed->epoch == 0) {
		if (++held->agent->observation_epoch == 0) {
			held->agent->observation_epoch++;
		}
		*observed = (struct tw_agent_revision){held->agent->observation_epoch, 1, 1};
		held->changed_ms = held->drawn_ms != 0 ? held->drawn_ms : now_ms();
		held->observed_geometry = geometry;
		held->observed_surface_width = surface->width;
		held->observed_surface_height = surface->height;
		agent_observe_tree(held);
	}
	uint32_t flags = window->seen ? TW_AGENT_WINDOW_V1_SURFACE_FLAG_SEEN : 0;
	if (server->focused == window) {
		flags |= TW_AGENT_WINDOW_V1_SURFACE_FLAG_FOCUSED;
	}
	pid_t pid = program_of(held);
	const char *title = window->xdg_toplevel->title;
	if (pid > 0 && title != NULL && title[0] != '\0' && peer_alive(held->client)) {
		struct same_title same = {window, pid, false};
		windows_each(server, compare_title, &same);
		if (!same.duplicate) {
			flags |= TW_AGENT_WINDOW_V1_SURFACE_FLAG_IDENTIFIABLE;
		}
	}
	int64_t quiet = now_ms() - held->changed_ms;
	tw_agent_window_v1_send_surface(held->resource, serial, observed->epoch, observed->layout,
		observed->visual, held->commits, held->damage, quiet > UINT32_MAX ? UINT32_MAX : (uint32_t)quiet,
		flags, held->width, held->height, held->scale, held->menu_count, held->reach.x, held->reach.y,
		held->reach.width, held->reach.height, geometry.x, geometry.y, surface->width, surface->height);
}

static void agent_hold(struct wl_client *client, struct wl_resource *resource, uint32_t id,
		uint32_t window_id) {
	struct tw_agent *agent = wl_resource_get_user_data(resource);
	struct tw_window *window = window_by_id(agent->server, window_id);
	if (window != NULL && window->held != NULL) {
		wl_resource_post_error(resource, TW_AGENT_V1_ERROR_HELD, "window %u is held already",
			window_id);
		return;
	}
	struct tw_agent_held *held = calloc(1, sizeof(*held));
	if (held != NULL) {
		held->timer = wl_event_loop_add_timer(agent->server->loop, handle_timer, held);
		held->resource = wl_resource_create(client, &tw_agent_window_v1_interface,
			wl_resource_get_version(resource), id);
	}
	if (held == NULL || held->timer == NULL || held->resource == NULL) {
		if (held != NULL && held->timer != NULL) {
			wl_event_source_remove(held->timer);
		}
		free(held);
		wl_client_post_no_memory(client);
		return;
	}
	held->agent = agent;
	wl_list_init(&held->requests);
	wl_list_init(&held->watches);
	wl_list_insert(&agent->held, &held->link);
	wl_resource_set_implementation(held->resource, &window_impl, held, held_gone);
	if (window == NULL || agent_window_own(window)) {
		tw_agent_window_v1_send_closed(held->resource);
		return;
	}
	held->window = window;
	held->client = wl_resource_get_client(window->xdg_toplevel->resource);
	held->x11 = x11_client(agent->server, held->client);
	window->held = held;
	window->workspace->asleep = false;
	if (agent->user_client == held->client) {
		held->program_typed_ms = agent->user_typed_ms;
		held->program_acted_ms = agent->user_acted_ms;
		held->typed_ms = agent->user_typed == window->xdg_toplevel->base->surface ?
			agent->user_typed_ms : 0;
	}
	tw_agent_window_v1_send_program(held->resource, program_of(held));
	if (!agent_look_begin(held)) {
		wl_client_post_no_memory(client);
		return;
	}
	strip_arrange(agent->server); /* awake, wherever it is */
}

bool agent_window_wanted(const struct tw_window *window) {
	return window->held != NULL && !window->server->locked;
}

/* --- What comes of its input ---------------------------------------------------- */

/* Whether what the program does now came of the agent's input to this window
 * and not of the user's to the program: whichever was last. */
static bool caused(const struct tw_agent_held *held) {
	return held->window != NULL && held->sent_ms != 0 &&
		now_ms() - held->sent_ms < TW_AGENT_CAUSE_MS && held->sent_ms >= held->program_acted_ms;
}

/* The program a process was started for the agent with, by what is in its
 * environment, which all it starts has too. */
static struct tw_agent_start *start_of(struct tw_agent *agent, struct wl_client *client) {
	static const char name[] = "TW_AGENT_STARTED=";
	struct tw_agent_start *start, *next, *found = NULL;
	wl_list_for_each_safe(start, next, &agent->starts, link) {
		if (now_ms() - start->at_ms > START_MS) {
			wl_list_remove(&start->link);
			free(start->token);
			free(start);
		}
	}
	if (wl_list_empty(&agent->starts)) {
		return NULL; /* nothing is read of a program but in those moments */
	}
	pid_t pid;
	char path[64];
	wl_client_get_credentials(client, &pid, NULL, NULL);
	snprintf(path, sizeof(path), "/proc/%d/environ", (int)pid);
	FILE *file = fopen(path, "re");
	char *entry = NULL;
	size_t size = 0;
	while (file != NULL && found == NULL && getdelim(&entry, &size, '\0', file) > 0) {
		if (strncmp(entry, name, sizeof(name) - 1) != 0) {
			continue;
		}
		unsigned long number = strtoul(entry + sizeof(name) - 1, NULL, 10);
		wl_list_for_each(start, &agent->starts, link) {
			found = start->number == number ? start : found;
		}
	}
	free(entry);
	if (file != NULL) {
		fclose(file);
	}
	return found;
}

void agent_window_new(struct tw_window *window) {
	struct tw_agent *agent = window->server->agent;
	if (agent == NULL || window->opening.agents) {
		return;
	}
	window->opening = (struct tw_opening){0};
	struct wlr_xdg_toplevel *toplevel = window->xdg_toplevel;
	struct wl_client *client = wl_resource_get_client(toplevel->resource);
	struct tw_window *parent =
		toplevel->parent != NULL ? window_from_toplevel(toplevel->parent) : NULL;
	struct tw_agent_held *held, *from = NULL;
	wl_list_for_each(held, &agent->held, link) {
		/* Of the same program, or another's dialog for it (a portal's). */
		if (caused(held) && (held->client == client || held->window == parent) &&
				(from == NULL || held->sent_ms > from->sent_ms)) {
			from = held;
		}
	}
	struct tw_agent_start *start = start_of(agent, client);
	bool first = start != NULL && !start->seen;
	if (!first && parent == NULL && now_ms() - agent->user_called_ms < CALLED_MS) {
		agent->user_called_ms = 0;
		return; /* the one they are waiting for */
	}
	if (from != NULL) {
		window->opening = (struct tw_opening){
			.agents = true,
			.beside = parent != NULL ? parent->id : from->window->id,
			.holder = from->window->id,
		};
		return;
	}
	/* Once they have been in it, what it opens is theirs. */
	if (first || (start != NULL &&
			(agent->user_client != client || agent->user_acted_ms < start->at_ms))) {
		start->seen = true;
		window->opening = (struct tw_opening){
			.agents = true, .workspace = start->workspace, .started = start->number,
		};
	}
}

void agent_window_mapped(struct tw_window *window) {
	struct tw_agent *agent = window->server->agent;
	const struct tw_opening *opening = &window->opening;
	if (agent == NULL) {
		return;
	}
	if (opening->holder != 0) {
		struct tw_window *from = window_by_id(window->server, opening->holder);
		if (from != NULL && from->held != NULL) {
			agent_look_also(from->held, window);
			tw_agent_window_v1_send_opened(from->held->resource, window->id);
		}
	}
	const struct tw_agent_start *start;
	wl_list_for_each(start, &agent->starts, link) {
		if (start->number == opening->started && agent->resource != NULL) {
			tw_agent_v1_send_started(agent->resource, start->serial, window->id);
		}
	}
}

/* --- Tokens for the focus ----------------------------------------------------------- */

bool agent_token(const struct tw_server *server, const struct wlr_xdg_activation_token_v1 *token) {
	return server->agent != NULL && token->seat != NULL &&
		agent_serial(server->agent, token->serial) != NULL;
}

/* A program that runs already, asked by one the agent started to open a window
 * (a browser), says so with the token that one was given. */
void agent_token_used(struct tw_window *window, struct wlr_xdg_activation_token_v1 *token) {
	struct tw_server *server = window->server;
	struct tw_agent *agent = server->agent;
	struct tw_agent_start *start;
	if (agent == NULL || window->opening.agents || window->opening.started != 0) {
		return;
	}
	wl_list_for_each(start, &agent->starts, link) {
		if (start->token == NULL || strcmp(start->token, wlr_xdg_activation_token_v1_get_name(token)) != 0 ||
				window->id <= start->after) {
			continue;
		}
		start->seen = true;
		window->opening = (struct tw_opening){
			.agents = true, .workspace = start->workspace, .started = start->number,
		};
		if (window->mapped) {
			/* It is there, with the focus. */
			if (start->workspace != 0) {
				strip_send(window, start->workspace);
			}
			if (server->focused == window && server->previous != NULL) {
				window_focus(server->previous);
			}
			agent_window_mapped(window);
		}
		return;
	}
}

/* --- Menus ----------------------------------------------------------------------------- */

struct tw_agent_menu *agent_menu_of(struct tw_agent *agent, struct wlr_surface *surface) {
	struct wlr_xdg_popup *popup =
		wlr_xdg_popup_try_from_wlr_surface(wlr_surface_get_root_surface(surface));
	while (popup != NULL) {
		struct tw_agent_menu *menu;
		wl_list_for_each(menu, &agent->menus, link) {
			if (menu->popup == popup) {
				return menu;
			}
		}
		popup = popup->parent != NULL ? wlr_xdg_popup_try_from_wlr_surface(popup->parent) : NULL;
	}
	return NULL;
}

static bool menu_in(const struct tw_agent_menu *menu, const struct wl_client *client) {
	return client == NULL || wl_resource_get_client(menu->popup->resource) == client;
}

bool agent_menus_open(const struct tw_agent *agent, const struct wl_client *client) {
	const struct tw_agent_menu *menu;
	wl_list_for_each(menu, &agent->menus, link) {
		if (menu_in(menu, client)) {
			return true;
		}
	}
	return false;
}

void agent_menus_close(struct tw_agent *agent, const struct wl_client *client) {
	struct tw_agent_menu *menu;
	wl_list_for_each(menu, &agent->menus, link) {
		if (menu_in(menu, client)) {
			xdg_popup_send_popup_done(menu->popup->resource);
		}
	}
}

static void handle_menu_destroy(struct wl_listener *listener, void *data) {
	struct tw_agent_menu *menu = wl_container_of(listener, menu, destroy);
	wl_list_remove(&menu->destroy.link);
	wl_list_remove(&menu->link);
	free(menu);
}

/*
 * A menu asks for the seat: every click and key is to go to it until it
 * closes, and one beside it closes it. That is the user's seat, so a menu that
 * came of the agent's input does not get it. wlroots has just given it, this
 * being the last of the three grabs it starts, and it is taken back as if it
 * had not been asked for. The program is not told, which the protocol has no
 * words for; what the grab was to do for the menu, close it, is done by
 * agent_menus_close().
 */
static void handle_grab_begin(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, grab_begin);
	struct wlr_seat *seat = agent->server->seat;
	struct wlr_xdg_popup_grab *grab, *found = NULL;
	wl_list_for_each(grab, &agent->server->xdg_shell->popup_grabs, link) {
		found = &grab->touch_grab == data ? grab : found;
	}
	if (found == NULL || wl_list_empty(&found->popups)) {
		return;
	}
	struct wlr_xdg_popup *popup = wl_container_of(found->popups.next, popup, grab_link);
	struct tw_window *window = popup_window(popup);
	struct tw_agent_held *held = window != NULL ? window->held : NULL;
	struct wlr_surface *parent = popup->parent;
	if (held == NULL || !(caused(held) || agent_menu_of(agent, parent) != NULL)) {
		return;
	}
	struct tw_agent_menu *menu = calloc(1, sizeof(*menu));
	if (menu == NULL) {
		wlr_xdg_popup_destroy(popup);
		return;
	}
	wl_list_remove(&popup->grab_link);
	popup->seat = NULL;
	if (wl_list_empty(&found->popups)) {
		wlr_seat_pointer_end_grab(seat); /* which ends the other two */
		if (seat->drag != NULL) {
			/* The one it had taken the place of. */
			seat->pointer_state.grab = &seat->drag->pointer_grab;
			seat->keyboard_state.grab = &seat->drag->keyboard_grab;
		}
	} else {
		/* One of the user's is open: the grab is still that one's. */
		struct wlr_xdg_popup *theirs = wl_container_of(found->popups.next, theirs, grab_link);
		found->client = theirs->base->client->client;
	}
	menu->popup = popup;
	menu->held = held;
	menu->destroy.notify = handle_menu_destroy;
	wl_signal_add(&popup->events.destroy, &menu->destroy);
	wl_list_insert(&agent->menus, &menu->link);
}

/* Inside the window if it fits, wherever that is: there a picture of the
 * window has it. Else on an output's worth around it. */
bool agent_popup_box(const struct tw_window *window, const struct wlr_xdg_popup *popup,
		struct wlr_box *box) {
	if (window->held == NULL || !caused(window->held)) {
		return false;
	}
	const struct wlr_box *wanted = &popup->scheduled.geometry;
	struct wlr_box area, full;
	*box = window_geometry(window);
	if ((wanted->width > box->width || wanted->height > box->height) &&
			window->workspace != NULL && output_boxes(window_output(window), &area, &full)) {
		box->x -= (area.width - box->width) / 2;
		box->y -= (area.height - box->height) / 2;
		box->width = area.width;
		box->height = area.height;
	}
	return true;
}

/* --- The user at work -------------------------------------------------------------------- */

static void pick_end(struct tw_agent *agent, uint32_t id, int x, int y) {
	if (!agent->picking) {
		return;
	}
	agent->picking = false;
	agent->pick_window = 0;
	if (agent->pick_tree != NULL) {
		wlr_scene_node_destroy(&agent->pick_tree->node);
		agent->pick_tree = NULL;
	}
	struct wlr_box box = agent->pick_area;
	agent->pick_area = (struct wlr_box){0};
	if (id != 0 && box.width > 0 && agent->resource != NULL) {
		tw_agent_v1_send_picked_area(agent->resource, id, box.x, box.y, box.width, box.height);
	} else if (agent->resource != NULL) {
		tw_agent_v1_send_picked(agent->resource, id, x, y);
	}
	cursor_set_name(agent->server, "default");
	pointer_refocus(agent->server);
}

bool agent_picking(const struct tw_server *server) {
	return server->agent != NULL && server->agent->picking;
}

/* Whether a key may open a window or a menu: not one that writes a letter. */
static bool key_acts(const struct wlr_keyboard *keyboard, xkb_keysym_t sym) {
	return (wlr_keyboard_get_modifiers((struct wlr_keyboard *)keyboard) &
			(WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO)) != 0 ||
		sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_Menu ||
		(sym >= XKB_KEY_F1 && sym <= XKB_KEY_F35);
}

/* The user did something in a program: a letter or, `acts`, what may have it
 * open a window or copy. */
static void user_did(struct tw_agent *agent, const struct wl_client *client, bool typed, bool acts) {
	int64_t now = now_ms();
	if (agent->user_client != client) {
		agent->user_client = client;
		agent->user_typed = NULL;
		agent->user_typed_ms = agent->user_acted_ms = 0;
	}
	agent->user_typed_ms = typed ? now : agent->user_typed_ms;
	agent->user_acted_ms = acts ? now : agent->user_acted_ms;
	struct tw_agent_held *held;
	wl_list_for_each(held, &agent->held, link) {
		if (held->client == client) {
			held->program_typed_ms = typed ? now : held->program_typed_ms;
			held->program_acted_ms = acts ? now : held->program_acted_ms;
			held->came = held->came || !typed;
		}
	}
}

void agent_user_called(struct tw_server *server) {
	struct tw_agent *agent = server->agent;
	if (agent == NULL) {
		return;
	}
	agent->user_called_ms = now_ms();
	/* Which program will open it is not known. */
	struct tw_agent_held *held;
	wl_list_for_each(held, &agent->held, link) {
		held->program_acted_ms = agent->user_called_ms;
		held->came = true;
	}
}

/* A launcher, a bar, a notification: what starts there may open anywhere. */
static bool calls_from(struct wlr_surface *surface) {
	return wlr_layer_surface_v1_try_from_wlr_surface(wlr_surface_get_root_surface(surface)) != NULL;
}

bool agent_user_key(struct tw_server *server, struct wlr_keyboard *keyboard, uint32_t keycode) {
	struct tw_agent *agent = server->agent;
	if (agent == NULL) {
		return false;
	}
	xkb_keysym_t sym = keyboard->xkb_state != NULL ?
		xkb_state_key_get_one_sym(keyboard->xkb_state, keycode + 8) : XKB_KEY_NoSymbol;
	if (agent->picking && sym == XKB_KEY_Escape) {
		pick_end(agent, 0, 0, 0);
		return true;
	}
	struct wlr_surface *focus = server->seat->keyboard_state.focused_surface;
	if (focus == NULL) {
		return false;
	}
	if (key_acts(keyboard, sym) && calls_from(focus)) {
		agent_user_called(server);
	}
	agent_note_key(agent, keyboard, sym, focus);
	struct wl_client *client = wl_resource_get_client(focus->resource);
	bool taken = false;
	user_did(agent, client, true, key_acts(keyboard, sym));
	agent->user_typed = focus;
	struct tw_agent_held *held;
	const struct wlr_xdg_toplevel *other = wlr_xdg_toplevel_try_from_wlr_surface(focus);
	wl_list_for_each(held, &agent->held, link) {
		/* In a menu too, which may be this window's. */
		held->came = held->came || (held->client == client &&
			(other == NULL || held->window == NULL || other == held->window->xdg_toplevel));
		if (held->window != NULL && held->window->xdg_toplevel->base->surface == focus) {
			held->typed_ms = held->program_typed_ms;
			/* As with a menu of theirs, Escape does no more than close it. */
			const struct tw_agent_menu *menu;
			wl_list_for_each(menu, &agent->menus, link) {
				taken = taken || (menu->held == held && sym == XKB_KEY_Escape);
			}
		}
	}
	/* It would take the user's keys. */
	if (agent_menus_open(agent, client)) {
		agent_menus_close(agent, client);
		agent_keyboard_again(agent, keycode);
	}
	agent_clip_return(agent, client);
	return taken;
}

void agent_user_button(struct tw_server *server, uint32_t button, bool pressed) {
	struct tw_agent *agent = server->agent;
	struct wlr_surface *under = server->seat->pointer_state.focused_surface;
	if (agent == NULL || under == NULL) {
		return;
	}
	struct wl_client *client = wl_resource_get_client(under->resource);
	user_did(agent, client, false, true);
	if (calls_from(under)) {
		agent_user_called(server);
	}
	if (!pressed) {
		return;
	}
	agent_note_button(agent, under, button);
	if (agent_menu_of(agent, under) == NULL && agent_menus_open(agent, client)) {
		agent_menus_close(agent, client);
		agent_pointer_again(agent);
	}
	agent_clip_return(agent, client);
}

static int within(int n, int limit) {
	return n < 0 ? 0 : n > limit ? limit : n;
}

/* Hide the frame before hit testing: scene rectangles take the mouse. */
static struct tw_window *pick_target(struct tw_server *server) {
	struct tw_agent *agent = server->agent;
	if (agent->pick_tree != NULL) {
		wlr_scene_node_set_enabled(&agent->pick_tree->node, false);
	}
	if (server->locked || server->overview_open) {
		return NULL;
	}
	if (agent->pick_window != 0) {
		return window_by_id(server, agent->pick_window);
	}
	double sx, sy;
	struct wlr_surface *surface = NULL;
	return window_at(server, server->cursor->x, server->cursor->y, &surface, &sx, &sy);
}

void agent_pick_motion(struct tw_server *server) {
	struct tw_agent *agent = server->agent;
	struct tw_window *window = pick_target(server);
	agent->pick_area = (struct wlr_box){0};
	if (window == NULL || !window->seen || agent->pick_tree == NULL) {
		return;
	}
	struct wlr_box size = window_geometry(window);
	int x = within((int)(server->cursor->x - window->to.x), size.width);
	int y = within((int)(server->cursor->y - window->to.y), size.height);
	int w = size.width * 2 / 5, h = size.height * 2 / 5;
	struct wlr_box box = {within(x - w / 2, size.width - w), within(y - h / 2, size.height - h), w, h};
	if (agent->pick_window != 0) {
		int a = within(agent->pick_x, size.width), b = within(agent->pick_y, size.height);
		if (abs(x - a) >= 3 && abs(y - b) >= 3) {
			box = (struct wlr_box){x < a ? x : a, y < b ? y : b, abs(x - a), abs(y - b)};
			agent->pick_area = box;
		}
	}
	wlr_scene_node_set_position(&agent->pick_tree->node, window->to.x + box.x, window->to.y + box.y);
	for (int i = 0; i < 4; i++) {
		struct wlr_scene_rect *edge = agent->pick_edges[i];
		wlr_scene_rect_set_size(edge, i < 2 ? box.width : 2, i < 2 ? 2 : box.height);
		wlr_scene_node_set_position(&edge->node, i == 3 ? box.width - 2 : 0, i == 1 ? box.height - 2 : 0);
	}
	wlr_scene_node_set_enabled(&agent->pick_tree->node, true);
}

void agent_pick_release(struct tw_server *server) {
	struct tw_agent *agent = server->agent;
	if (agent->pick_window != 0) {
		agent_pick_motion(server);
		struct tw_window *window = pick_target(server);
		pick_end(agent, window != NULL && window->seen ? window->id : 0, agent->pick_x, agent->pick_y);
	}
}

bool agent_picks(struct tw_server *server, uint32_t button) {
	if (!agent_picking(server)) {
		return false;
	}
	struct tw_agent *agent = server->agent;
	struct tw_window *window = button == BTN_LEFT ? pick_target(server) : NULL;
	if (window == NULL) {
		pick_end(agent, 0, 0, 0);
	} else {
		agent->pick_x = (int)(server->cursor->x - window->to.x);
		agent->pick_y = (int)(server->cursor->y - window->to.y);
		agent->pick_window = window->id;
		agent_pick_motion(server);
	}
	return true;
}

static void agent_pick(struct wl_client *client, struct wl_resource *resource) {
	struct tw_agent *agent = wl_resource_get_user_data(resource);
	struct tw_server *server = agent->server;
	struct wlr_seat *seat = server->seat;
	pick_end(agent, 0, 0, 0); /* one asked for before */
	if (server->locked || server->moving || seat->drag != NULL ||
			seat->pointer_state.button_count > 0) {
		tw_agent_v1_send_picked(resource, 0, 0, 0);
		return;
	}
	strip_overview_close(server);
	wlr_seat_pointer_end_grab(seat);
	wlr_seat_pointer_notify_clear_focus(seat);
	agent->picking = true;
	if (wl_resource_get_version(resource) >= TW_AGENT_V1_PICKED_AREA_SINCE_VERSION) {
		agent->pick_tree = wlr_scene_tree_create(server->layer_trees[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY]);
		for (int i = 0; agent->pick_tree != NULL && i < 4; i++) {
			agent->pick_edges[i] = wlr_scene_rect_create(agent->pick_tree, 1, 1, agent_mark_color);
			if (agent->pick_edges[i] == NULL) {
				wlr_scene_node_destroy(&agent->pick_tree->node);
				agent->pick_tree = NULL;
			}
		}
	}
	agent_pick_motion(server);
	cursor_set_name(server, "crosshair");
}

/* --- The desktop ------------------------------------------------------------------------------ */

static void agent_start(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		const char *command, uint32_t workspace) {
	struct tw_agent *agent = wl_resource_get_user_data(resource);
	struct tw_server *server = agent->server;
	if (server->locked || agent->stopped) {
		tw_agent_v1_send_started(resource, serial, 0);
		return;
	}
	struct tw_agent_start *start = calloc(1, sizeof(*start));
	if (start == NULL) {
		wl_client_post_no_memory(client);
		return;
	}
	start->serial = serial;
	start->number = ++agent->started;
	start->workspace = workspace <= TW_WORKSPACES ? workspace : 0;
	start->at_ms = now_ms();
	start->after = server->window_ids;
	struct wlr_xdg_activation_token_v1 *token =
		wlr_xdg_activation_token_v1_create(server->activation);
	if (token != NULL) {
		start->token = strdup(wlr_xdg_activation_token_v1_get_name(token));
	}
	wl_list_insert(&agent->starts, &start->link);
	char number[16];
	snprintf(number, sizeof(number), "%u", start->number);
	spawn_with(command, (const struct tw_env[]){
		{"TW_AGENT_STARTED", number, -1},
		{start->token != NULL ? "XDG_ACTIVATION_TOKEN" : NULL, start->token, -1},
		{NULL, NULL, -1},
	});
}

static void agent_arrange(struct wl_client *client, struct wl_resource *resource, uint32_t id,
		uint32_t what, int32_t value) {
	struct tw_agent *agent = wl_resource_get_user_data(resource);
	struct tw_server *server = agent->server;
	struct tw_window *window = window_by_id(server, id);
	if (window == NULL || server->locked) {
		return;
	}
	/* What the user summoned comes also after they stopped the agent. */
	bool own = agent_window_own(window);
	if (what == TW_AGENT_V1_ARRANGE_FOCUS ? agent->stopped && !own : agent->stopped || own) {
		return;
	}
	switch (what) {
	case TW_AGENT_V1_ARRANGE_FOCUS:
		strip_overview_close(server);
		window_focus(window);
		break;
	case TW_AGENT_V1_ARRANGE_WORKSPACE:
		if (value >= 1 && value <= TW_WORKSPACES) {
			strip_send(window, (unsigned)value);
		}
		break;
	case TW_AGENT_V1_ARRANGE_WIDTH:
		strip_set_width(window, value);
		break;
	case TW_AGENT_V1_ARRANGE_FULLSCREEN:
		window_set_fullscreen(window, value != 0);
		strip_arrange(server);
		window_apply_fullscreen(window);
		break;
	case TW_AGENT_V1_ARRANGE_CLOSE:
		wlr_xdg_toplevel_send_close(window->xdg_toplevel);
		break;
	case TW_AGENT_V1_ARRANGE_ORDER:
		strip_shift(window, value);
		break;
	default:
		break;
	}
}

static void agent_resume(struct wl_client *client, struct wl_resource *resource) {
	struct tw_agent *agent = wl_resource_get_user_data(resource);
	agent->stopped = false;
}

static void agent_note_asked(struct wl_client *client, struct wl_resource *resource, uint32_t seconds) {
	agent_note(wl_resource_get_user_data(resource), seconds);
}

static void agent_identify(struct wl_client *client, struct wl_resource *resource, uint32_t serial, uint32_t id) {
	const struct tw_agent *agent = wl_resource_get_user_data(resource);
	const struct tw_server *server = agent->server;
	const struct tw_window *window = server->locked ? NULL : window_by_id(server, id);
	if (window == NULL || window_output(window) == NULL) {
		tw_agent_v1_send_identified(resource, serial, 0, 0, NULL, NULL);
		return;
	}
	char app[256], title[256];
	tw_agent_v1_send_identified(resource, serial, (uint32_t)workspace_index(window->workspace) + 1,
		window == server->focused, window_shortened(window->xdg_toplevel->app_id, &app),
		window_shortened(window->xdg_toplevel->title, &title));
}

static const struct tw_agent_v1_interface agent_impl = {
	.identify = agent_identify,
	.destroy = resource_destroy,
	.hold = agent_hold,
	.start = agent_start,
	.arrange = agent_arrange,
	.pick = agent_pick,
	.resume = agent_resume,
	.note = agent_note_asked,
};

/* --- The connection ------------------------------------------------------------------------------ */

static void send_summoned(struct tw_agent *agent) {
	const struct tw_window *focused = agent->server->focused;
	tw_agent_v1_send_summoned(agent->resource, focused != NULL ? focused->id : 0);
}

static void agent_unbound(struct wl_resource *resource) {
	struct tw_agent *agent = wl_resource_get_user_data(resource);
	agent->resource = NULL;
	pick_end(agent, 0, 0, 0);
	agent_note_end(agent, TW_AGENT_V1_NOTE_END_ASKED);
}

static void agent_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id) {
	struct tw_agent *agent = data;
	if (version < TW_AGENT_V1_IDENTIFY_SINCE_VERSION) {
		wl_client_post_implementation_error(client, "tw-agent needs updating");
		return;
	}
	struct wl_resource *resource =
		wl_resource_create(client, &tw_agent_v1_interface, (int)version, id);
	if (resource == NULL) {
		wl_client_post_no_memory(client);
		return;
	}
	if (agent->resource != NULL) {
		wl_client_post_implementation_error(client, "tw_agent_v1 is bound already");
		return;
	}
	wl_resource_set_implementation(resource, &agent_impl, agent, agent_unbound);
	agent->resource = resource;
	tw_agent_v1_send_lock_state(resource, agent->server->locked);
	if (agent->summoned) {
		agent->summoned = false;
		send_summoned(agent);
	}
}

/* The client has gone, and with it all it had made. */
static void handle_client_destroy(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, client_destroy);
	agent->server->agent = NULL;
	wl_list_remove(&agent->grab_begin.link);
	struct tw_agent_menu *menu, *next;
	wl_list_for_each_safe(menu, next, &agent->menus, link) {
		handle_menu_destroy(&menu->destroy, NULL);
	}
	struct tw_agent_start *start, *after;
	wl_list_for_each_safe(start, after, &agent->starts, link) {
		wl_list_remove(&start->link);
		free(start->token);
		free(start);
	}
	agent_let_go(agent);
	agent_clip_finish(agent);
	agent_look_finish(agent);
	agent_input_finish(agent);
	wl_global_destroy(agent->global);
	free(agent);
	wlr_log(WLR_DEBUG, "the agent has gone");
}

static bool agent_client(const struct tw_server *server, const struct wl_client *client) {
	return server->agent != NULL && server->agent->client == client;
}

bool agent_shows(const struct tw_server *server, const struct wl_client *client,
		const struct wl_global *global) {
	return wl_global_get_interface(global) != &tw_agent_v1_interface ||
		agent_client(server, client);
}

bool agent_may_go(const struct tw_server *server, const struct wl_client *client) {
	return agent_client(server, client) && !server->agent->stopped;
}

static bool agent_connect(struct tw_server *server, int fd) {
	struct tw_agent *agent = calloc(1, sizeof(*agent));
	if (agent == NULL) {
		return false;
	}
	agent->server = server;
	agent->letters.fd = -1;
	wl_list_init(&agent->held);
	wl_list_init(&agent->starts);
	wl_list_init(&agent->menus);
	agent->global = wl_global_create(server->display, &tw_agent_v1_interface,
		tw_agent_v1_interface.version, agent, agent_bind);
	agent->client = agent->global != NULL ? wl_client_create(server->display, fd) : NULL;
	if (agent->client == NULL) {
		if (agent->global != NULL) {
			wl_global_destroy(agent->global);
		}
		free(agent);
		return false;
	}
	/* The late one: after its objects, which still need this. */
	agent->client_destroy.notify = handle_client_destroy;
	wl_client_add_destroy_late_listener(agent->client, &agent->client_destroy);
	agent->grab_begin.notify = handle_grab_begin;
	wl_signal_add(&server->seat->events.touch_grab_begin, &agent->grab_begin);
	agent_clip_init(agent);
	agent->summoned = true;
	server->agent = agent;
	return true;
}

struct program_look {
	const char *app_id;
	struct tw_window *window;
};

static void program_visit(struct tw_window *window, void *data) {
	struct program_look *look = data;
	const char *app_id = window->xdg_toplevel->app_id;
	if (app_id != NULL && strcmp(app_id, look->app_id) == 0) {
		look->window = window;
	}
}

void action_agent(struct tw_server *server, const union tw_arg *arg) {
	if (server->agent != NULL) {
		if (server->agent->resource != NULL) {
			send_summoned(server->agent);
		}
		return;
	}
	/* Started by somebody else: it has no hands, but it is there. */
	struct program_look look = {.app_id = agent_program.app_id};
	windows_each(server, program_visit, &look);
	if (look.window != NULL) {
		window_focus(look.window);
		return;
	}
	if (!program_installed(agent_program.command) || !program_installed("tw-agent")) {
		wlr_log(WLR_INFO, "not installed: %s or tw-agent", agent_program.command);
		return;
	}
	int wayland[2], lines[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, wayland) != 0) {
		wlr_log_errno(WLR_ERROR, "no sockets for the agent");
		return;
	}
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, lines) != 0) {
		wlr_log_errno(WLR_ERROR, "no sockets for the agent");
		close(wayland[0]);
		close(wayland[1]);
		return;
	}
	if (agent_connect(server, wayland[0])) {
		spawn_with("tw-agent", (const struct tw_env[]){
			{"WAYLAND_SOCKET", NULL, wayland[1]},
			{"TW_AGENT_APP", NULL, lines[1]},
			{NULL, NULL, -1},
		});
		spawn_with(agent_program.command, (const struct tw_env[]){
			{"TW_AGENT", NULL, lines[0]},
			{NULL, NULL, -1},
		});
	} else {
		close(wayland[0]);
	}
	/* Theirs alone: when one goes the other hears it. */
	close(wayland[1]);
	close(lines[0]);
	close(lines[1]);
}

/* Every request that is waiting, now that nothing more is sent. */
static void run_all(struct tw_agent *agent) {
	struct tw_agent_held *held;
	wl_list_for_each(held, &agent->held, link) {
		agent_run(held);
	}
}

void action_agent_stop(struct tw_server *server, const union tw_arg *arg) {
	struct tw_agent *agent = server->agent;
	if (agent == NULL) {
		return;
	}
	agent_note_end(agent, TW_AGENT_V1_NOTE_END_STOPPED);
	if (agent->stopped) {
		return;
	}
	agent->stopped = true;
	struct tw_agent_held *held;
	wl_list_for_each(held, &agent->held, link) {
		agent_changed(held);
		struct tw_agent_request *request;
		wl_list_for_each(request, &held->requests, link) {
			request->cancelled = true; /* also if the agent is let on at once */
		}
	}
	agent_menus_close(agent, NULL);
	agent_let_go(agent);
	pick_end(agent, 0, 0, 0);
	if (agent->resource != NULL) {
		tw_agent_v1_send_stopped(agent->resource);
	}
	run_all(agent);
}

void agent_lock_changed(struct tw_server *server) {
	struct tw_agent *agent = server->agent;
	if (agent == NULL) {
		return;
	}
	if (agent->resource != NULL) {
		tw_agent_v1_send_lock_state(agent->resource, server->locked);
	}
	struct tw_agent_held *held;
	wl_list_for_each(held, &agent->held, link) {
		if (held->window != NULL && held->wait_quiet != 0) {
			agent_wait_reset(held);
		}
		if (server->locked) {
			agent_observe_layout(held);
			/* Even a notification requested before the first observation. */
			if (held->observation.epoch == 0) {
				agent_changed(held);
			}
		}
	}
	if (server->locked) {
		agent_note_end(agent, TW_AGENT_V1_NOTE_END_LOCKED);
		agent_menus_close(agent, NULL);
		agent_let_go(agent);
		pick_end(agent, 0, 0, 0);
		run_all(agent);
	}
}

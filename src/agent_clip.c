/*
 * What the agent copies and pastes.
 *
 * The user's clipboard is not touched by the agent and not shown to it. A
 * program that copies because of the agent's input (it names the serial of
 * that) gives what it has to the agent, and the seat never hears of it. Before
 * input that may paste, the program is told that the clipboard is the agent's,
 * or empty; before the user's next key or click there, that it is theirs.
 *
 * wlroots tells a program of the seat's clipboard and no other, so the offers
 * are made here. One lives for as long as the program keeps it or what it
 * offers exists, whatever becomes of the agent.
 */
#define _GNU_SOURCE /* pipe2(), memfd_create() */
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/util/log.h>

#include "agent.h"
#include "primary-selection-unstable-v1-protocol.h"
#include "tw-agent-v1-protocol.h"

/* --- Offers --------------------------------------------------------------------- */

/* Of a copy, or of a selection: one of the two is not NULL. */
struct offer {
	struct wl_resource *resource;
	struct wlr_data_source *copied;
	struct wlr_primary_selection_source *selected;
	struct wl_listener source_destroy;
};

static void offer_end(struct offer *offer) {
	wl_list_remove(&offer->source_destroy.link);
	wl_resource_set_user_data(offer->resource, NULL);
	free(offer);
}

static void handle_source_destroy(struct wl_listener *listener, void *data) {
	struct offer *offer = wl_container_of(listener, offer, source_destroy);
	offer_end(offer);
}

static void offer_gone(struct wl_resource *resource) {
	struct offer *offer = wl_resource_get_user_data(resource);
	if (offer != NULL) {
		offer_end(offer);
	}
}

static void offer_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void offer_receive(struct wl_client *client, struct wl_resource *resource,
		const char *mime_type, int32_t fd) {
	const struct offer *offer = wl_resource_get_user_data(resource);
	if (offer == NULL) {
		close(fd);
	} else if (offer->copied != NULL) {
		wlr_data_source_send(offer->copied, mime_type, fd);
	} else {
		wlr_primary_selection_source_send(offer->selected, mime_type, fd);
	}
}

/* These are for a drag and drop. */
static void offer_accept(struct wl_client *client, struct wl_resource *resource, uint32_t serial,
		const char *mime_type) {
}
static void offer_finish(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_post_error(resource, WL_DATA_OFFER_ERROR_INVALID_FINISH, "not a drag and drop");
}
static void offer_set_actions(struct wl_client *client, struct wl_resource *resource,
		uint32_t actions, uint32_t preferred) {
	wl_resource_post_error(resource, WL_DATA_OFFER_ERROR_INVALID_OFFER, "not a drag and drop");
}

static const struct wl_data_offer_interface copied_impl = {
	.accept = offer_accept,
	.receive = offer_receive,
	.destroy = offer_destroy,
	.finish = offer_finish,
	.set_actions = offer_set_actions,
};

static const struct zwp_primary_selection_offer_v1_interface selected_impl = {
	.receive = offer_receive,
	.destroy = offer_destroy,
};

/* Tells the program of a clipboard; NULL: it is empty. */
static void offer_copied(struct wl_resource *device, struct wlr_data_source *source) {
	struct offer *offer = source != NULL ? calloc(1, sizeof(*offer)) : NULL;
	if (offer != NULL) {
		offer->resource = wl_resource_create(wl_resource_get_client(device),
			&wl_data_offer_interface, wl_resource_get_version(device), 0);
	}
	if (offer == NULL || offer->resource == NULL) {
		free(offer);
		wl_data_device_send_selection(device, NULL);
		return;
	}
	offer->copied = source;
	offer->source_destroy.notify = handle_source_destroy;
	wl_signal_add(&source->events.destroy, &offer->source_destroy);
	wl_resource_set_implementation(offer->resource, &copied_impl, offer, offer_gone);
	wl_data_device_send_data_offer(device, offer->resource);
	char **type;
	wl_array_for_each(type, &source->mime_types) {
		wl_data_offer_send_offer(offer->resource, *type);
	}
	wl_data_device_send_selection(device, offer->resource);
}

static void offer_selected(struct wl_resource *device,
		struct wlr_primary_selection_source *source) {
	struct offer *offer = source != NULL ? calloc(1, sizeof(*offer)) : NULL;
	if (offer != NULL) {
		offer->resource = wl_resource_create(wl_resource_get_client(device),
			&zwp_primary_selection_offer_v1_interface, wl_resource_get_version(device), 0);
	}
	if (offer == NULL || offer->resource == NULL) {
		free(offer);
		zwp_primary_selection_device_v1_send_selection(device, NULL);
		return;
	}
	offer->selected = source;
	offer->source_destroy.notify = handle_source_destroy;
	wl_signal_add(&source->events.destroy, &offer->source_destroy);
	wl_resource_set_implementation(offer->resource, &selected_impl, offer, offer_gone);
	zwp_primary_selection_device_v1_send_data_offer(device, offer->resource);
	char **type;
	wl_array_for_each(type, &source->mime_types) {
		zwp_primary_selection_offer_v1_send_offer(offer->resource, *type);
	}
	zwp_primary_selection_device_v1_send_selection(device, offer->resource);
}

static void offer_both(struct tw_server *server, struct wlr_seat_client *client,
		struct wlr_data_source *copied, struct wlr_primary_selection_source *selected) {
	struct wl_resource *resource;
	wl_resource_for_each(resource, &client->data_devices) {
		offer_copied(resource, copied);
	}
	struct wlr_primary_selection_v1_device *device;
	wl_list_for_each(device, &server->primary_selection_manager->devices, link) {
		wl_resource_for_each(resource, &device->resources) {
			if (wl_resource_get_client(resource) == client->client) {
				offer_selected(resource, selected);
			}
		}
	}
}

/* --- What the agent has ----------------------------------------------------------- */

static void handle_lent_gone(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, lent_gone);
	wl_list_remove(&agent->lent_gone.link);
	agent->lent = NULL;
}

/* The program that was last offered what the agent has now; NULL: none was. */
static void lent_set(struct tw_agent *agent, struct wl_client *client) {
	if (agent->lent != NULL) {
		handle_lent_gone(&agent->lent_gone, NULL);
	}
	agent->lent = client;
	if (client != NULL) {
		agent->lent_gone.notify = handle_lent_gone;
		wl_client_add_destroy_listener(client, &agent->lent_gone);
	}
}

static void handle_copied_destroy(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, copied_destroy);
	wl_list_remove(&agent->copied_destroy.link);
	agent->copied = NULL;
	agent->copied_by = NULL;
}

/* What was there is over, which its program is told. */
static void copied_set(struct tw_agent *agent, struct wlr_data_source *source,
		const struct wl_client *by) {
	if (agent->copied == source) {
		return;
	}
	wlr_data_source_destroy(agent->copied); /* handle_copied_destroy() */
	agent->copied = source;
	agent->copied_by = by;
	if (source != NULL) {
		agent->copied_destroy.notify = handle_copied_destroy;
		wl_signal_add(&source->events.destroy, &agent->copied_destroy);
	}
	/* No program has been told of this one yet. */
	lent_set(agent, NULL);
}

static void handle_selected_destroy(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, selected_destroy);
	wl_list_remove(&agent->selected_destroy.link);
	agent->selected = NULL;
	agent->selected_by = NULL;
}

static void selected_set(struct tw_agent *agent, struct wlr_primary_selection_source *source,
		const struct wl_client *by) {
	if (agent->selected == source) {
		return;
	}
	wlr_primary_selection_source_destroy(agent->selected);
	agent->selected = source;
	agent->selected_by = by;
	if (source != NULL) {
		agent->selected_destroy.notify = handle_selected_destroy;
		wl_signal_add(&source->events.destroy, &agent->selected_destroy);
	}
	lent_set(agent, NULL);
}

int agent_clip_ready(struct tw_agent_held *held, const struct tw_agent_request *request) {
	struct tw_agent *agent = held->agent;
	const struct wlr_seat *seat = agent->server->seat;
	struct wlr_seat_client *client = wlr_seat_client_for_wl_client(agent->server->seat, held->client);
	bool key = request->kind == TW_AGENT_KEY;
	bool insert = key && (request->sym == XKB_KEY_Insert || request->sym == XKB_KEY_KP_Insert);
	bool middle = request->kind == TW_AGENT_CLICK && request->count > 0 && request->button == BTN_MIDDLE;
	/* A copy was made with a serial of an event that its program was sent. tw
	 * keeps none of a selection, and taking it away would unmark it. */
	if ((middle || insert) && seat->primary_selection_source != NULL && agent->selected_by != held->client &&
			wlr_seat_client_validate_event_serial(client, seat->primary_selection_serial)) {
		return -1;
	}
	if (seat->selection_source == NULL || agent->copied_by == held->client ||
			!wlr_seat_client_validate_event_serial(client, seat->selection_serial)) {
		return 0;
	}
	int taken = clipboard_take(agent->server);
	bool pastes = insert || middle || (key && (request->sym == XKB_KEY_XF86Paste ||
		(request->modifiers & (TW_AGENT_WINDOW_V1_MODIFIER_CTRL | TW_AGENT_WINDOW_V1_MODIFIER_SUPER)) != 0));
	return taken > 0 || !pastes ? 0 : taken < 0 ? -1 : 20;
}

/* Even the same client can own windows used by different conversations.
 * Offer an empty selection for a mismatch, including for a click that pastes. */
static void offer_scope(struct tw_agent *agent, struct wlr_seat_client *client, uint32_t scope) {
	offer_both(agent->server, client, agent->copied_scope == scope ? agent->copied : NULL,
		agent->selected_scope == scope ? agent->selected : NULL);
}

void agent_clip_lend(struct tw_agent *agent, struct wlr_seat_client *client) {
	/* Some toolkits read their own source directly until it is cancelled.
	 * An empty offer alone cannot isolate input to another window they own. */
	if (agent->copied_by == client->client && agent->copied_scope != agent->input_scope) {
		copied_set(agent, NULL, NULL);
	}
	if (agent->selected_by == client->client && agent->selected_scope != agent->input_scope) {
		selected_set(agent, NULL, NULL);
	}
	if (agent->lent != client->client || agent->lent_scope != agent->input_scope) {
		lent_set(agent, client->client);
		agent->lent_scope = agent->input_scope;
		offer_scope(agent, client, agent->input_scope);
	}
	if (client == agent->server->seat->keyboard_state.focused_client) {
		agent->deprived = true;
		agent->deprived_scope = agent->input_scope;
	}
}

void agent_clip_return(struct tw_agent *agent, struct wl_client *client) {
	/* A program that takes the clipboard for its own does not look at what it
	 * is offered (GTK): it is told that it is not. */
	if (agent->copied != NULL && agent->copied_by == client) {
		copied_set(agent, NULL, NULL);
	}
	if (agent->selected != NULL && agent->selected_by == client) {
		selected_set(agent, NULL, NULL);
	}
	if (agent->lent == client) {
		lent_set(agent, NULL);
	}
	/* One without the keyboard is told by wlroots as it gets that. */
	struct wlr_seat *seat = agent->server->seat;
	struct wlr_seat_client *focused = seat->keyboard_state.focused_client;
	if (agent->deprived && focused != NULL && focused->client == client) {
		agent->deprived = false;
		offer_both(agent->server, focused, seat->selection_source, seat->primary_selection_source);
	}
}

/* wlroots has just told the program with the keyboard of the user's new copy,
 * or selection: one that has the agent's keeps that. */
static void lent_again(struct tw_agent *agent) {
	struct wlr_seat_client *focused = agent->server->seat->keyboard_state.focused_client;
	if (focused != NULL && agent->deprived) {
		offer_scope(agent, focused, agent->deprived_scope);
	}
}

static void handle_selection_set(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, selection_set);
	lent_again(agent);
}

static void handle_primary_selection_set(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, primary_selection_set);
	lent_again(agent);
}

/* wlroots has just told the program that gets the keyboard of the user's. */
static void handle_keyboard_focus(struct wl_listener *listener, void *data) {
	struct tw_agent *agent = wl_container_of(listener, agent, keyboard_focus);
	const struct wlr_seat_client *focused = agent->server->seat->keyboard_state.focused_client;
	agent->deprived = false;
	if (focused != NULL && agent->lent == focused->client) {
		lent_set(agent, NULL);
	}
}

void agent_clip_init(struct tw_agent *agent) {
	struct wlr_seat *seat = agent->server->seat;
	wl_list_init(&agent->writers);
	agent->selection_set.notify = handle_selection_set;
	wl_signal_add(&seat->events.set_selection, &agent->selection_set);
	agent->primary_selection_set.notify = handle_primary_selection_set;
	wl_signal_add(&seat->events.set_primary_selection, &agent->primary_selection_set);
	agent->keyboard_focus.notify = handle_keyboard_focus;
	wl_signal_add(&seat->keyboard_state.events.focus_change, &agent->keyboard_focus);
}

/* --- Copied by a program -------------------------------------------------------------- */

/* The plainest of what is offered: text if there is any, else the first. */
static const char *plainest(const struct wl_array *types) {
	static const char *const wanted[] = {
		"text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING", "text/",
	};
	char *const *all = types->data;
	size_t count = types->size / sizeof(all[0]);
	for (size_t i = 0; i < LENGTH(wanted); i++) {
		size_t length = strlen(wanted[i]);
		for (size_t j = 0; j < count; j++) {
			if (wanted[i][length - 1] == '/' ? strncmp(all[j], wanted[i], length) == 0 :
					strcasecmp(all[j], wanted[i]) == 0) {
				return all[j];
			}
		}
	}
	return count > 0 ? all[0] : NULL;
}

bool agent_set_selection(struct tw_server *server, struct wlr_data_source *source,
		uint32_t serial) {
	struct tw_agent *agent = server->agent;
	const struct wl_client *client = agent != NULL ? agent_serial(agent, serial) : NULL;
	if (client == NULL) {
		if (agent != NULL && source != NULL && agent->copied == source) {
			/* The user's from here on: a program may give one source twice. */
			handle_copied_destroy(&agent->copied_destroy, NULL);
			lent_set(agent, NULL);
		}
		return false;
	}
	if (source != NULL && source == server->seat->selection_source) {
		return true; /* the user has it, and one source is in one place */
	}
	uint32_t scope = agent_serial_scope(agent, serial);
	if (source != NULL && source == agent->copied && scope != agent->copied_scope) {
		return true; /* a reused source still carries the text of its original conversation */
	}
	struct tw_window *window = window_by_id(server, agent_serial_window(agent, serial));
	struct tw_agent_held *held = window != NULL ? window->held : NULL;
	if (held != NULL && held->client != client) {
		held = NULL;
	}
	agent->copied_scope = scope;
	copied_set(agent, source, client);
	const char *type = source != NULL ? plainest(&source->mime_types) : NULL;
	int ends[2];
	if (held == NULL || type == NULL || pipe2(ends, O_CLOEXEC) != 0) {
		return true;
	}
	if (wl_resource_get_version(held->resource) >= TW_AGENT_WINDOW_V1_COPY_SCOPE_SINCE_VERSION) {
		tw_agent_window_v1_send_copy_scope(held->resource, agent->copied_scope);
	}
	tw_agent_window_v1_send_copied(held->resource, type, ends[0]);
	close(ends[0]);
	wlr_data_source_send(source, type, ends[1]); /* which closes it */
	return true;
}

bool agent_set_primary_selection(struct tw_server *server,
		struct wlr_primary_selection_source *source, uint32_t serial) {
	struct tw_agent *agent = server->agent;
	const struct wl_client *client = agent != NULL ? agent_serial(agent, serial) : NULL;
	if (client == NULL) {
		if (agent != NULL && source != NULL && agent->selected == source) {
			handle_selected_destroy(&agent->selected_destroy, NULL);
			lent_set(agent, NULL);
		}
		return false;
	}
	if (source != NULL && source == server->seat->primary_selection_source) {
		return true;
	}
	uint32_t scope = agent_serial_scope(agent, serial);
	if (source != NULL && source == agent->selected && scope != agent->selected_scope) {
		return true;
	}
	/* Kept, not refused: a program takes the marking off what is selected if
	 * its selection is not. */
	agent->selected_scope = scope;
	selected_set(agent, source, client);
	return true;
}

/* --- Given by the agent ------------------------------------------------------------------ */

/* The contents, which last until nobody reads them any more. */
struct contents {
	unsigned users;
	size_t size;
	char bytes[];
};

/* A file of the agent's, to be read by whoever pastes. */
struct pasted {
	struct wlr_data_source base;
	struct tw_agent *agent;
	struct contents *contents;
};

/* One program reading; it goes on also if the agent copies something else. */
struct writer {
	struct wl_list link; /* tw_agent.writers */
	struct contents *contents;
	int fd;
	size_t at;
	struct wl_event_source *source;
};

static void contents_leave(struct contents *contents) {
	if (contents != NULL && --contents->users == 0) {
		free(contents);
	}
}

static void writer_end(struct writer *writer) {
	wl_list_remove(&writer->link);
	if (writer->source != NULL) {
		wl_event_source_remove(writer->source);
	}
	close(writer->fd);
	contents_leave(writer->contents);
	free(writer);
}

/* True once there is no more to do. */
static bool writer_write(struct writer *writer) {
	const struct contents *contents = writer->contents;
	while (writer->at < contents->size) {
		ssize_t wrote = write(writer->fd, contents->bytes + writer->at,
			contents->size - writer->at);
		if (wrote < 0 && errno == EINTR) {
			continue;
		}
		if (wrote < 0) {
			return errno != EAGAIN;
		}
		writer->at += (size_t)wrote;
	}
	return true;
}

static int handle_writable(int fd, uint32_t mask, void *data) {
	struct writer *writer = data;
	if ((mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) != 0 || writer_write(writer)) {
		writer_end(writer);
	}
	return 0;
}

static void pasted_send(struct wlr_data_source *source, const char *mime_type, int32_t fd) {
	struct pasted *pasted = wl_container_of(source, pasted, base);
	bool known = false;
	char **type;
	wl_array_for_each(type, &source->mime_types) {
		known = known || strcmp(*type, mime_type) == 0;
	}
	struct writer *writer = known ? calloc(1, sizeof(*writer)) : NULL;
	int flags = fcntl(fd, F_GETFL);
	if (writer == NULL || flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
		free(writer);
		close(fd);
		return;
	}
	*writer = (struct writer){.contents = pasted->contents, .fd = fd};
	pasted->contents->users++;
	wl_list_insert(&pasted->agent->writers, &writer->link);
	if (writer_write(writer)) {
		writer_end(writer);
		return;
	}
	writer->source = wl_event_loop_add_fd(pasted->agent->server->loop, fd, WL_EVENT_WRITABLE,
		handle_writable, writer);
	if (writer->source == NULL) {
		writer_end(writer);
	}
}

static void pasted_destroy(struct wlr_data_source *source) {
	struct pasted *pasted = wl_container_of(source, pasted, base);
	contents_leave(pasted->contents);
	free(pasted);
}

static const struct wlr_data_source_impl pasted_impl = {
	.send = pasted_send,
	.destroy = pasted_destroy,
};

static bool type_add(struct wlr_data_source *source, const char *type) {
	char **place = wl_array_add(&source->mime_types, sizeof(*place));
	if (place == NULL) {
		return false;
	}
	*place = strdup(type);
	if (*place == NULL) {
		source->mime_types.size -= sizeof(*place);
		return false;
	}
	return true;
}

bool agent_paste(struct tw_agent_held *held, struct tw_agent_request *request) {
	enum { most = 64 << 20 };
	struct stat file;
	/* Only what can be read without waiting: tw stands still meanwhile. */
	if (request->size > most || fstat(request->fd, &file) != 0 || !S_ISREG(file.st_mode) ||
			file.st_size < (off_t)request->size) {
		return false;
	}
	struct pasted *pasted = calloc(1, sizeof(*pasted));
	if (pasted == NULL) {
		return false;
	}
	wlr_data_source_init(&pasted->base, &pasted_impl);
	pasted->agent = held->agent;
	struct contents *contents = calloc(1, sizeof(*contents) + request->size);
	pasted->contents = contents;
	bool ok = contents != NULL && type_add(&pasted->base, request->text);
	/* Programs that ask for text ask by one of several names. */
	if (ok && strncmp(request->text, "text/plain", strlen("text/plain")) == 0) {
		static const char *const names[] = {
			"text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "TEXT", "STRING",
		};
		for (size_t i = 0; i < LENGTH(names); i++) {
			ok = ok && (strcmp(names[i], request->text) == 0 || type_add(&pasted->base, names[i]));
		}
	}
	if (contents != NULL) {
		contents->users = 1;
	}
	while (ok && contents->size < request->size) {
		ssize_t got = pread(request->fd, contents->bytes + contents->size,
			request->size - contents->size, (off_t)contents->size);
		ok = got > 0;
		contents->size += ok ? (size_t)got : 0;
	}
	if (!ok) {
		wlr_data_source_destroy(&pasted->base);
		return false;
	}
	held->agent->copied_scope = request->scope;
	copied_set(held->agent, &pasted->base, NULL);
	return true;
}

void agent_clip_finish(struct tw_agent *agent) {
	wl_list_remove(&agent->selection_set.link);
	wl_list_remove(&agent->primary_selection_set.link);
	wl_list_remove(&agent->keyboard_focus.link);
	struct writer *writer, *next;
	wl_list_for_each_safe(writer, next, &agent->writers, link) {
		writer_end(writer);
	}
	/* A program left with the agent's clipboard has the user's again. */
	struct wlr_seat_client *focused = agent->server->seat->keyboard_state.focused_client;
	if (focused != NULL) {
		agent_clip_return(agent, focused->client);
	}
	copied_set(agent, NULL, NULL);
	selected_set(agent, NULL, NULL);
}

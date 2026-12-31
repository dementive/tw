/*
 * Window-scoped accessibility through the accessibility bus. Open only while a
 * look or target check is under way. Peer processes are matched by bus
 * credentials and top-levels by their exact title.
 */
#define _GNU_SOURCE
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../common/dbus.h"
#include "agent.h"

#define ACCESSIBLE "org.a11y.atspi.Accessible"
#define ROOT_PATH "/org/a11y/atspi/accessible/root"
#define COMPONENT "org.a11y.atspi.Component"
#define BUS_NAME "org.freedesktop.DBus"
#define BUS_PATH "/org/freedesktop/DBus"
#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

enum {
	limit_ms = 1800, call_ms = 350, children_most = 192, nodes_most = 192, lines_most = 64,
	depth_most = 16, name_most = 240, address_most = 256, path_most = 256,
	/* org.a11y.atspi.Accessible.GetState, as defined by AtspiStateType. */
	checked = 1u << 4, defunct = 1u << 6, editable = 1u << 7, enabled = 1u << 8,
	focused = 1u << 12, selected = 1u << 23, sensitive = 1u << 24, showing = 1u << 25,
	stale = 1u << 27, visible = 1u << 30,
	state_needed = visible | showing,
};

struct object {
	char peer[64], path[path_most];
};

struct box {
	int32_t x, y, width, height;
};

struct line {
	char path[path_most], name[name_most + 1];
	unsigned role, state;
	struct box box;
};

struct native_view {
	unsigned users, count;
	struct object root;
	struct surface_observation surface;
	uint32_t window;
	int pid;
	struct box bounds;
	struct text text;
	bool incomplete;
	struct line lines[lines_most];
};

struct walk {
	struct object *levels[depth_most];
	long long until;
	unsigned visited;
	bool incomplete;
};

static bool occupied;

bool native_enabled(void) {
	const char *option = getenv("TW_A11Y");
	return option != NULL && strcmp(option, "1") == 0 && hand_surface_supported();
}

int native_fd(void) {
	return dbus_fd();
}

void native_ready(void) {
	dbus_read();
}

void native_interrupt(void) {
	if (occupied) {
		dbus_close();
	}
}

static bool fail(char *why, const char *words) {
	snprintf(why, why_most, "%s", words);
	return false;
}

/* Callers hold the agent lock, released only while waiting for the socket.
 * Closing the bus before returning from a timeout also ends its callback. */
struct reply {
	bool done;
	const char *signature;
	struct text bytes;
};

static void got_reply(const struct bus_message *message, void *data) {
	struct reply *reply = data;
	if (message != NULL && message->type == BUS_RETURN && strcmp(message->signature, reply->signature) == 0 &&
			message->body.size <= 65536) {
		text_add(&reply->bytes, (const char *)message->body.data, message->body.size);
	}
	reply->done = true;
}

static bool call(struct walk *walk, const char *peer, const char *path, const char *interface, const char *member,
		const char *given_signature, const char *one, const char *two, uint32_t number, struct reply *reply) {
	long long left = walk->until - now_ms();
	if (left <= 0 || dbus_fd() < 0 || halted()) {
		walk->incomplete = true;
		return false;
	}
	struct bus_writer *body = dbus_call(peer, path, interface, member, given_signature);
	if (one != NULL) {
		bus_write_string(body, one);
	}
	if (two != NULL) {
		bus_write_string(body, two);
	}
	if (given_signature != NULL && strcmp(given_signature, "u") == 0) {
		bus_write_u32(body, number);
	}
	dbus_send(got_reply, reply);
	main_again();
	if (!wait_for(&reply->done, left > call_ms ? call_ms : (int)left)) {
		walk->incomplete = true;
		dbus_close();
	}
	return reply->bytes.data != NULL && !reply->bytes.failed && !halted();
}

static struct bus_reader reader(const struct reply *reply) {
	return (struct bus_reader){.data = (const uint8_t *)reply->bytes.data, .size = reply->bytes.length};
}

static bool string_into(char *out, size_t size, const char *words) {
	size_t length = strlen(words);
	if (length >= size) {
		return false;
	}
	memcpy(out, words, length + 1);
	return true;
}

static bool object_read(struct bus_reader *in, struct object *object) {
	bus_read_align(in, 8);
	const char *peer = bus_read_string(in), *path = bus_read_string(in);
	return !in->failed && peer[0] == ':' && path[0] == '/' && strcmp(path, "/org/a11y/atspi/null") != 0 &&
		string_into(object->peer, sizeof(object->peer), peer) && string_into(object->path, sizeof(object->path), path);
}

static size_t children(struct walk *walk, struct object node, struct object *out, size_t max) {
	struct reply reply = {.signature = "a(so)"};
	size_t count = 0;
	if (call(walk, node.peer, node.path, ACCESSIBLE, "GetChildren", NULL, NULL, NULL, 0, &reply)) {
		struct bus_reader in = reader(&reply);
		size_t end = bus_read_array(&in, 8);
		while (in.pos < end && !in.failed && count < max) {
			if (object_read(&in, &out[count])) {
				count++;
			} else {
				walk->incomplete = true;
			}
		}
		walk->incomplete |= in.failed || in.pos != end;
	} else {
		walk->incomplete = true;
	}
	text_clear(&reply.bytes);
	return count;
}

static bool peer_has_pid(struct walk *walk, const char *peer, int pid) {
	struct reply reply = {.signature = "u"};
	bool same = false;
	if (call(walk, BUS_NAME, BUS_PATH, BUS_NAME, "GetConnectionUnixProcessID", "s", peer, NULL, 0, &reply)) {
		struct bus_reader in = reader(&reply);
		same = bus_read_u32(&in) == (uint32_t)pid && !in.failed;
	}
	text_clear(&reply.bytes);
	return same;
}

static bool words(struct walk *walk, const struct object *node, const char *property, bool title,
		char *out, size_t size) {
	bool is_role = property == NULL;
	struct reply reply = {.signature = is_role ? "s" : "v"};
	bool found = false;
	if (call(walk, node->peer, node->path, is_role ? ACCESSIBLE : "org.freedesktop.DBus.Properties",
			is_role ? "GetRoleName" : "Get", is_role ? NULL : "ss", is_role ? NULL : ACCESSIBLE, property, 0, &reply)) {
		struct bus_reader in = reader(&reply);
		if (is_role || strcmp(bus_read_signature(&in), "s") == 0) {
			const char *value = bus_read_string(&in);
			if (!in.failed) {
				found = string_into(out, size, value);
				if (!found && !title) {
					/* A display prefix cannot establish that text is missing. */
					walk->incomplete = true;
					size_t length = size - 1;
					while (length > 0 && ((unsigned char)value[length] & 0xc0) == 0x80) {
						length--;
					}
					memcpy(out, value, length);
					out[length] = '\0';
					found = true;
				}
			}
		}
	}
	text_clear(&reply.bytes);
	return found;
}

static uint32_t read_state(struct walk *walk, const struct reply *reply) {
	uint32_t flags = 0;
	bool valid = false;
	if (reply->bytes.data != NULL && !reply->bytes.failed) {
		struct bus_reader in = reader(reply);
		size_t end = bus_read_array(&in, 4);
		if (end >= in.pos + 4) {
			flags = bus_read_u32(&in);
			valid = !in.failed;
		}
	}
	/* A stale container can hide a visible subtree from verification. */
	walk->incomplete |= !valid || (flags & (stale | defunct)) != 0;
	return flags;
}

static uint32_t state(struct walk *walk, const struct object *node) {
	struct reply reply = {.signature = "au"};
	call(walk, node->peer, node->path, ACCESSIBLE, "GetState", NULL, NULL, NULL, 0, &reply);
	uint32_t flags = read_state(walk, &reply);
	text_clear(&reply.bytes);
	return flags;
}

enum { batch = 4 };

struct metadata {
	char role[40];
	uint32_t flags;
	bool valid;
};

/* Only roles and states travel together. Finish every callback before
 * descending into a child, so nesting never adds outstanding calls. */
static void roles_states(struct walk *walk, const struct object *nodes, size_t count, struct metadata *info) {
	struct reply names[batch] = {0}, states[batch] = {0};
	long long until = now_ms() + call_ms;
	if (walk->until < until) {
		until = walk->until;
	}
	for (size_t i = 0; i < count; i++) {
		names[i].signature = "s";
		states[i].signature = "au";
		dbus_call(nodes[i].peer, nodes[i].path, ACCESSIBLE, "GetRoleName", NULL);
		dbus_send(got_reply, &names[i]);
		dbus_call(nodes[i].peer, nodes[i].path, ACCESSIBLE, "GetState", NULL);
		dbus_send(got_reply, &states[i]);
	}
	main_again();
	for (size_t i = 0; i < count; i++) {
		if (!wait_for(&names[i].done, (int)(until - now_ms())) ||
				!wait_for(&states[i].done, (int)(until - now_ms()))) {
			dbus_close();
			walk->incomplete = true;
		} else if (names[i].bytes.data != NULL && !names[i].bytes.failed && !halted()) {
			struct bus_reader in = reader(&names[i]);
			const char *value = bus_read_string(&in);
			info[i].valid = !in.failed && string_into(info[i].role, sizeof(info[i].role), value);
			info[i].flags = read_state(walk, &states[i]);
		}
		text_clear(&names[i].bytes);
		text_clear(&states[i].bytes);
	}
}

static bool shown(uint32_t flags) {
	return (flags & (state_needed | defunct | stale)) == state_needed;
}

static struct box bounds(struct walk *walk, const struct object *node) {
	struct reply reply = {.signature = "(iiii)"};
	struct box box = {0};
	if (call(walk, node->peer, node->path, COMPONENT, "GetExtents", "u", NULL, NULL, 1, &reply)) {
		struct bus_reader in = reader(&reply);
		box.x = (int32_t)bus_read_u32(&in);
		box.y = (int32_t)bus_read_u32(&in);
		box.width = (int32_t)bus_read_u32(&in);
		box.height = (int32_t)bus_read_u32(&in);
		if (in.failed) {
			box = (struct box){0};
		}
	}
	text_clear(&reply.bytes);
	return box;
}

static bool fits(struct box box, struct box outer) {
	return box.width > 0 && box.height > 0 && box.x >= outer.x && box.y >= outer.y &&
		(int64_t)box.x + box.width <= (int64_t)outer.x + outer.width &&
		(int64_t)box.y + box.height <= (int64_t)outer.y + outer.height;
}

static bool begin(struct walk *walk, char *why) {
	if (!native_enabled()) {
		return fail(why, "window accessibility is available with TW_A11Y=1 and a current tw compositor");
	}
	if (hands_stopped() || halted()) {
		return fail(why, "the owner stopped the agent");
	}
	if (occupied) {
		return fail(why, "another window is being read for accessibility, try again");
	}
	occupied = true;
	long long until = now_ms() + limit_ms;
	if (walk->until <= 0 || walk->until > until) {
		walk->until = until;
	}
	struct reply reply = {.signature = "s"};
	char address[address_most];
	bool found = false;
	if (dbus_open(DBUS_SESSION, NULL, NULL) &&
			call(walk, "org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress", NULL, NULL, NULL, 0, &reply)) {
		struct bus_reader in = reader(&reply);
		found = string_into(address, sizeof(address), bus_read_string(&in)) && !in.failed;
	}
	dbus_close();
	text_clear(&reply.bytes);
	if (found && !halted() && dbus_open_at(address, NULL, NULL)) {
		return true;
	}
	occupied = false;
	return fail(why, "the accessibility bus did not answer");
}

static void end(void) {
	dbus_close();
	occupied = false;
	main_again();
}

static bool target_window(struct walk *walk, int pid, const char *title, struct object *root) {
	const struct object desktop = {"org.a11y.atspi.Registry", ROOT_PATH};
	struct object *found = calloc(children_most, sizeof(*found));
	struct object *windows = calloc(children_most, sizeof(*windows));
	if (found == NULL || windows == NULL) {
		free(found);
		free(windows);
		return false;
	}
	bool unique = false, duplicate = false;
	size_t count = children(walk, desktop, found, children_most);
	for (size_t i = 0; i < count && !duplicate && !walk->incomplete; i++) {
		if (strcmp(found[i].path, ROOT_PATH) != 0 || !peer_has_pid(walk, found[i].peer, pid)) {
			continue;
		}
		size_t top_levels = children(walk, found[i], windows, children_most);
		for (size_t j = 0; j < top_levels && !duplicate && !walk->incomplete; j++) {
			struct object *top = &windows[j];
			char role[40], name[4096];
			if (strcmp(top->peer, found[i].peer) != 0 || !words(walk, top, NULL, true, role, sizeof(role)) ||
					(strcmp(role, "frame") != 0 && strcmp(role, "window") != 0 && strcmp(role, "dialog") != 0 &&
					strcmp(role, "alert") != 0) || !words(walk, top, "Name", true, name, sizeof(name)) ||
					strcmp(title, name) != 0) {
				continue;
			}
			duplicate = unique;
			unique = true;
			*root = *top;
		}
	}
	free(found);
	free(windows);
	return unique && !duplicate && !walk->incomplete;
}

static const struct { const char *name; bool actionable; } roles[] = {
	{"button", true}, {"push button", true}, {"toggle button", true}, {"check box", true}, {"radio button", true},
	{"menu item", true}, {"check menu item", true}, {"radio menu item", true}, {"page tab", true},
	{"button menu", true}, {"push button menu", true}, {"switch", true},
	{"label", false}, {"static", false}, {"heading", false}, {"text", false}, {"paragraph", false},
	{"status bar", false}, {"list item", false}, {"table cell", false}, {"link", false},
};

/* Names and descendants of controls that can hold a value are deliberately
 * excluded. Some toolkits put values in an accessible's name. */
static bool hidden_role(const char *role) {
	static const char *const excluded[] = {"password text", "entry", "autocomplete", "spin button",
		"terminal", "document web", "document email", "embedded"};
	for (size_t i = 0; i < LENGTH(excluded); i++) {
		if (strcmp(role, excluded[i]) == 0) {
			return true;
		}
	}
	return false;
}

static unsigned role_index(const char *role) {
	for (unsigned i = 0; i < LENGTH(roles); i++) {
		if (strcmp(roles[i].name, role) == 0) {
			return i;
		}
	}
	return LENGTH(roles);
}

static void read_children(struct walk *walk, struct native_view *view, struct object node, const char *query, unsigned depth);

static void visit(struct walk *walk, struct native_view *view, struct object node, const struct metadata *info,
		const char *query, unsigned depth) {
	walk->visited++;
	if (!info->valid) {
		view->incomplete = true;
		return;
	}
	const char *role = info->role;
	uint32_t flags = info->flags;
	if (hidden_role(role) || !shown(flags) || flags & editable) {
		return;
	}
	unsigned index = role_index(role);
	if (index < LENGTH(roles)) {
		struct line *line = &view->lines[view->count];
		bool named = words(walk, &node, "Name", false, line->name, sizeof(line->name));
		view->incomplete |= !named;
		if (named && line->name[0] != '\0' &&
				(query[0] == '\0' || strcasestr(line->name, query) != NULL || strcasestr(role, query) != NULL)) {
			line->role = index;
			line->state = flags;
			line->box = bounds(walk, &node);
			if (fits(line->box, view->bounds)) {
				string_into(line->path, sizeof(line->path), node.path);
				text_format(&view->text, "%s%s", view->count > 0 ? "\n" : "", line->name);
				view->count++;
			} else {
				view->incomplete = true;
			}
		}
	}
	read_children(walk, view, node, query, depth + 1);
}

static void read_children(struct walk *walk, struct native_view *view, struct object node, const char *query, unsigned depth) {
	if (depth >= depth_most || walk->visited >= nodes_most || view->count >= lines_most) {
		view->incomplete = true;
		return;
	}
	/* Siblings reuse the same list. Ancestors still need their own. */
	enum { per_level = 40 };
	if (walk->levels[depth] == NULL) {
		walk->levels[depth] = malloc(per_level * sizeof(struct object));
	}
	struct object *list = walk->levels[depth];
	if (list == NULL) {
		view->incomplete = true;
		return;
	}
	size_t count = children(walk, node, list, per_level);
	/* A capped traversal can still return the visible part already found. */
	view->incomplete |= walk->incomplete;
	walk->incomplete = false;
	for (size_t i = 0; i < count;) {
		struct metadata info[batch] = {0};
		size_t n = 0;
		while (i < count && n < batch && walk->visited + n < nodes_most && view->count + n < lines_most) {
			struct object *child = &list[i++];
			if (strcmp(child->peer, view->root.peer) == 0 && strcmp(child->path, view->root.path) != 0) {
				list[n++] = *child;
			} else {
				walk->visited++;
			}
		}
		if (n == 0 || dbus_fd() < 0 || halted() || now_ms() >= walk->until) {
			view->incomplete |= i < count || n > 0;
			return;
		}
		roles_states(walk, list, n, info);
		for (size_t j = 0; j < n; j++) {
			if (dbus_fd() < 0 || walk->visited >= nodes_most || view->count >= lines_most || now_ms() >= walk->until || halted()) {
				view->incomplete = true;
				return;
			}
			visit(walk, view, list[j], &info[j], query, depth);
		}
	}
}

static bool actionable(const struct line *line) {
	return roles[line->role].actionable && (line->state & (enabled | sensitive)) == (enabled | sensitive);
}

static void put_line(struct text *out, const struct native_view *view, unsigned i) {
	const struct line *line = &view->lines[i];
	text_format(out, "{\"ref\":%u,\"role\":", i + 1);
	text_json(out, roles[line->role].name);
	text_put(out, ",\"name\":");
	text_json(out, line->name);
	text_format(out, ",\"box\":[%d,%d,%d,%d],\"actionable\":%s,\"focused\":%s,\"checked\":%s,\"selected\":%s}",
		line->box.x - view->bounds.x, line->box.y - view->bounds.y, line->box.width, line->box.height,
		actionable(line) && view->surface.popups == 0 ? "true" : "false", line->state & focused ? "true" : "false",
		line->state & checked ? "true" : "false", line->state & selected ? "true" : "false");
}

static void put_lines(struct text *out, const struct native_view *view) {
	text_format(out, ",\"accessibility\":{\"source\":\"at-spi\",\"truncated\":%s},\"lines\":[",
		view->incomplete ? "true" : "false");
	for (unsigned i = 0; i < view->count; i++) {
		if (i > 0) {
			text_put(out, ",");
		}
		put_line(out, view, i);
	}
	text_put(out, "]");
}

static bool same_layout(const struct surface_observation *a, const struct surface_observation *b) {
	return a->revision == b->revision && a->layout_revision == b->layout_revision &&
		a->geometry_x == b->geometry_x && a->geometry_y == b->geometry_y &&
		a->surface_width == b->surface_width && a->surface_height == b->surface_height &&
		(b->flags & SURFACE_IDENTIFIABLE) != 0;
}

static bool same_surface(const struct surface_observation *a, const struct surface_observation *b) {
	return same_layout(a, b) && a->visual_revision == b->visual_revision;
}

bool native_look(uint32_t window, const char *title, const struct surface_observation *identity,
		const char *query, struct native_view **out, struct text *line, long long deadline, char *why) {
	*out = NULL;
	struct surface_observation surface;
	if (title == NULL || title[0] == '\0' || !native_enabled()) {
		return fail(why, "this window has no accessibility view");
	}
	if (!hand_surface(window, &surface, why)) {
		return false;
	}
	struct held *held = hold(window);
	if (!same_layout(identity, &surface) || held == NULL || held->pid <= 0) {
		return fail(why, "the accessibility window cannot be identified uniquely");
	}
	struct native_view *view = calloc(1, sizeof(*view));
	if (view == NULL) {
		return fail(why, "there is no memory for an accessibility view");
	}
	*view = (struct native_view){.users = 1, .surface = surface, .window = window, .pid = held->pid};
	struct walk walk = {.until = deadline};
	if (!begin(&walk, why)) {
		native_view_free(view);
		return false;
	}
	bool found = target_window(&walk, view->pid, title, &view->root);
	if (found) {
		view->bounds = bounds(&walk, &view->root);
		bool local = view->bounds.x >= 0 && view->bounds.y >= 0 &&
			(int64_t)view->bounds.x + view->bounds.width <= INT32_MAX && (int64_t)view->bounds.y + view->bounds.height <= INT32_MAX;
		if (local && view->bounds.width == surface.surface_width && view->bounds.height == surface.surface_height &&
				surface.geometry_x >= 0 && surface.geometry_y >= 0) {
			if ((int64_t)surface.geometry_x + surface.width <= view->bounds.width &&
					(int64_t)surface.geometry_y + surface.height <= view->bounds.height) {
				view->bounds = (struct box){view->bounds.x + surface.geometry_x, view->bounds.y + surface.geometry_y,
					surface.width, surface.height};
			}
		}
		found = local && view->bounds.width > 0 && view->bounds.height > 0 && view->bounds.width == surface.width &&
			view->bounds.height == surface.height && shown(state(&walk, &view->root));
		if (found) {
			read_children(&walk, view, view->root, query != NULL ? query : "", 0);
		}
	}
	end();
	for (unsigned i = 0; i < depth_most; i++) {
		free(walk.levels[i]);
	}
	struct surface_observation after;
	if (!found || !hand_surface(window, &after, why) || !same_layout(&surface, &after) || halted() || hands_stopped()) {
		native_view_free(view);
		return fail(why, "no current accessibility tree could be matched to this window");
	}
	view->incomplete |= walk.incomplete || !same_surface(&surface, &after) || after.popups != 0;
	if (line != NULL) {
		put_lines(line, view);
	}
	*out = view;
	return true;
}

struct native_view *native_view_keep(struct native_view *view) {
	if (view != NULL) {
		view->users++;
	}
	return view;
}

void native_view_free(struct native_view *view) {
	if (view != NULL && --view->users == 0) {
		text_clear(&view->text);
		explicit_bzero(view, sizeof(*view));
		free(view);
	}
}

const char *native_view_text(const struct native_view *view) {
	return view->text.data != NULL ? view->text.data : "";
}

struct surface_observation native_view_surface(const struct native_view *view) {
	return view->surface;
}

bool native_matches(const struct native_view *view, const char *text, bool *found) {
	*found = false;
	if (view == NULL || view->incomplete) {
		return false;
	}
	for (unsigned i = 0; i < view->count && !*found; i++) {
		*found = strcasestr(view->lines[i].name, text) != NULL;
	}
	return true;
}

static const struct line *find_line(const struct native_view *view, uint32_t window, unsigned ref) {
	return view != NULL && view->window == window && ref > 0 && ref <= view->count ? &view->lines[ref - 1] : NULL;
}

bool native_region(uint32_t window, const struct native_view *view, unsigned ref, double box[4], char *why) {
	const struct line *line = find_line(view, window, ref);
	if (line == NULL) {
		return fail(why, "that accessibility reference is missing from this view");
	}
	struct surface_observation now;
	if (!hand_surface(window, &now, why) || hands_stopped() || !same_surface(&view->surface, &now) || now.popups != 0) {
		return fail(why, "the window changed before the accessibility reference could be marked, look again");
	}
	box[0] = line->box.x - view->bounds.x;
	box[1] = line->box.y - view->bounds.y;
	box[2] = line->box.width;
	box[3] = line->box.height;
	return true;
}

const char *native_pick(struct native_view *view, int x, int y, struct text *line) {
	if (view->surface.popups != 0 || x < 0 || y < 0 || x >= view->bounds.width || y >= view->bounds.height) {
		return NULL;
	}
	struct box at = {view->bounds.x + x, view->bounds.y + y, 1, 1};
	unsigned hit = view->count;
	int64_t area = INT64_MAX;
	for (unsigned i = 0; i < view->count; i++) {
		struct box box = view->lines[i].box;
		int64_t size = (int64_t)box.width * box.height;
		if (size < area && fits(at, box)) {
			hit = i;
			area = size;
		}
	}
	if (hit == view->count) {
		return NULL;
	}
	view->lines[0] = view->lines[hit];
	explicit_bzero(view->lines + 1, sizeof(view->lines) - sizeof(view->lines[0]));
	view->count = 1;
	text_clear(&view->text);
	text_put(&view->text, view->lines[0].name);
	text_put(line, ",\"thing\":");
	put_line(line, view, 0);
	return view->lines[0].name;
}

static bool reference(struct walk *walk, const struct object *node, const char *member, struct object *out,
		struct box point) {
	bool parent = member == NULL;
	struct reply reply = {.signature = parent ? "v" : "(so)"};
	bool found = false;
	if (parent) {
		found = call(walk, node->peer, node->path, "org.freedesktop.DBus.Properties", "Get", "ss", ACCESSIBLE, "Parent", 0, &reply);
	} else {
		/* GetAccessibleAtPoint takes the point in top-level coordinates. */
		long long left = walk->until - now_ms();
		if (left > 0 && dbus_fd() >= 0 && !halted()) {
			struct bus_writer *writer = dbus_call(node->peer, node->path, COMPONENT, member, "iiu");
			bus_write_u32(writer, (uint32_t)point.x);
			bus_write_u32(writer, (uint32_t)point.y);
			bus_write_u32(writer, 1);
			dbus_send(got_reply, &reply);
			main_again();
			if (!wait_for(&reply.done, left > call_ms ? call_ms : (int)left)) {
				dbus_close();
			}
			found = reply.bytes.data != NULL;
		}
	}
	if (found) {
		struct bus_reader in = reader(&reply);
		found = (!parent || strcmp(bus_read_signature(&in), "(so)") == 0) && object_read(&in, out) &&
			strcmp(out->peer, node->peer) == 0;
	}
	text_clear(&reply.bytes);
	return found;
}

static bool within(struct walk *walk, struct object node, const char *ancestor) {
	for (unsigned i = 0; i < depth_most; i++) {
		if (strcmp(node.path, ancestor) == 0) {
			return true;
		}
		struct object parent;
		if (!reference(walk, &node, NULL, &parent, (struct box){0})) {
			break;
		}
		node = parent;
	}
	return false;
}

static bool at_target(struct walk *walk, struct object root, const char *target, struct box point) {
	for (unsigned i = 0; i < depth_most; i++) {
		struct object at;
		if (!reference(walk, &root, "GetAccessibleAtPoint", &at, point) || strcmp(at.path, root.path) == 0) {
			break;
		}
		if (within(walk, at, target)) {
			return true;
		}
		root = at;
	}
	return false;
}

bool native_place(uint32_t window, const char *title, const struct surface_observation *identity,
		const struct native_view *view, unsigned ref, double *x, double *y, char *why) {
	const struct line *line = find_line(view, window, ref);
	if (line == NULL || title == NULL) {
		return fail(why, "that accessibility reference is missing from this view");
	}
	if (!actionable(line)) {
		return fail(why, "that accessibility reference is read-only");
	}
	struct surface_observation before, after;
	if (!hand_surface(window, &before, why) || !same_layout(identity, &before) ||
			!same_surface(&view->surface, &before) || before.popups != 0) {
		return fail(why, "the window layout or menu changed, look again");
	}
	struct walk walk = {0};
	if (!begin(&walk, why)) {
		return false;
	}
	struct object root, target = view->root;
	string_into(target.path, sizeof(target.path), line->path);
	char name[name_most + 1], role[40];
	struct box now = {0};
	uint32_t flags;
	bool match = target_window(&walk, view->pid, title, &root) && strcmp(root.peer, view->root.peer) == 0 &&
		strcmp(root.path, view->root.path) == 0 && within(&walk, target, root.path) &&
		words(&walk, &target, NULL, true, role, sizeof(role)) && strcmp(role, roles[line->role].name) == 0 &&
		shown(flags = state(&walk, &target)) && (flags & (enabled | sensitive | editable)) == (enabled | sensitive) &&
		(flags & (checked | selected)) == (line->state & (checked | selected)) &&
		words(&walk, &target, "Name", true, name, sizeof(name)) && strcmp(name, line->name) == 0 &&
		fits(now = bounds(&walk, &target), view->bounds) && memcmp(&now, &line->box, sizeof(now)) == 0;
	struct box center = {0};
	if (match) {
		center = (struct box){.x = now.x + now.width / 2, .y = now.y + now.height / 2};
		match = at_target(&walk, root, target.path, center);
	}
	end();
	if (!match || !hand_surface(window, &after, why) || !same_surface(&before, &after) || halted()) {
		return fail(why, "the accessibility reference changed or cannot be clicked safely, look again");
	}
	*x = center.x - view->bounds.x;
	*y = center.y - view->bounds.y;
	hand_guard_surface(window, &after);
	return true;
}

/*
 * Stands in for tw-agent in the tests: does what a pipe tells it, a line at a
 * time, and says what tw answers. Started by tw as tw-agent (tests/agent.sh
 * puts a script of that name on tw's PATH), with the pipe as its argument.
 *
 *   hold <id> | release <id>
 *   click <id> <x> <y> <button> <count> <modifiers>
 *   drag <id> <x> <y> <to x> <to y> <button> <modifiers>
 *   scroll <id> <x> <y> <right> <down> <modifiers>
 *   key <id> <keysym's name> <modifiers>
 *   text <id> <text>, with \n for a new line, \t for a tab and \0 for a zero
 *           in two bytes, which no text has
 *   paste <id> <MIME type> <text>
 *   settle <id> <quiet> <first> <limit> | observe <id> | notify <id> <epoch> <layout> <visual> | if_observed <id> <epoch> <layout> <visual>
 *   capture <id> <x> <y> <width> <height> <to width> <to height> [<x>,<y> ...]
 *           says the colours at those places of the picture, and leaves it in
 *           the file $TW_TEST_PICTURE, if that is set
 *   mark <id> <number> <x> <y> <width> <height>
 *   start <workspace> <command>
 *   arrange <id> <what> <value>
 *   pick | resume | focus <id> | show <monitor> <workspace> | quit
 *   note <seconds> | wait <id> <quiet>
 *   sync    says "synced" once tw has read all before it
 *
 * What it says: "done click ok" for the click asked for, "settled quiet
 * <ms>", "size <id> <w>x<h> <scale>", "menus <id> <count> <x>,<y> <w>x<h>",
 * and the other events by name.
 *
 * With `look` for its argument it is any other program, and says "shown" or
 * "not shown" of tw_agent_v1.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "tw-agent-v1-client-protocol.h"
#include "tw-windows-v1-client-protocol.h"

static struct wl_display *display;
static struct tw_agent_v1 *agent;
static struct tw_windows_v1 *windows;

static struct held {
	uint32_t id;
	struct tw_agent_window_v1 *window;
} held[32];

/* What each serial was for, and of a picture where it is and where to look. */
static struct asked {
	char what[16];
	void *memory;
	int width, height;
	char places[256];
} asked[4096];
static uint32_t serial;

static const char *const statuses[] = {
	"ok", "gone", "nothing_there", "busy", "stopped", "locked", "failed", "came",
};
static const char *const rests[] = {"quiet", "unchanged", "restless", "gone"};

static double ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec * 1000 + (double)now.tv_nsec / 1e6;
}

static void event_size(void *data, struct tw_agent_window_v1 *window, int32_t width,
		int32_t height, uint32_t scale) {
	printf("size %u %dx%d %u\n", ((struct held *)data)->id, width, height, scale);
}
static void event_closed(void *data, struct tw_agent_window_v1 *window) {
	printf("closed %u\n", ((struct held *)data)->id);
}
static void event_opened(void *data, struct tw_agent_window_v1 *window, uint32_t id) {
	printf("opened %u\n", id);
}
static void event_menus(void *data, struct tw_agent_window_v1 *window, uint32_t count, int32_t x,
		int32_t y, int32_t width, int32_t height) {
	printf("menus %u %u %d,%d %dx%d\n", ((struct held *)data)->id, count, x, y, width, height);
}

static void event_copied(void *data, struct tw_agent_window_v1 *window, const char *mime_type,
		int32_t fd) {
	char text[256];
	size_t length = 0;
	ssize_t got;
	while (length < sizeof(text) - 1 &&
			(got = read(fd, text + length, sizeof(text) - 1 - length)) > 0) {
		length += (size_t)got;
	}
	text[length] = '\0';
	close(fd);
	printf("copied %s %s\n", mime_type, text);
}

static void event_done(void *data, struct tw_agent_window_v1 *window, uint32_t which,
		uint32_t status) {
	struct asked *what = &asked[which % 4096];
	printf("done %s %s\n", what->what, statuses[status]);
	if (what->memory == NULL) {
		return;
	}
	const uint32_t *pixels = what->memory;
	size_t size = (size_t)what->width * (size_t)what->height * 4;
	const char *file = getenv("TW_TEST_PICTURE");
	int fd = file != NULL ? open(file, O_WRONLY | O_CREAT | O_TRUNC, 0600) : -1;
	if (fd >= 0) {
		if (write(fd, pixels, size) != (ssize_t)size) {
			printf("the picture could not be written\n");
		}
		close(fd);
	}
	int x, y, used;
	for (const char *at = what->places; sscanf(at, " %d,%d%n", &x, &y, &used) == 2; at += used) {
		printf("pixel %d,%d %06x\n", x, y, pixels[y * what->width + x] & 0xffffff);
	}
	munmap(what->memory, size);
	what->memory = NULL;
}

static void event_settled(void *data, struct tw_agent_window_v1 *window, uint32_t which,
		uint32_t rest, uint32_t took) {
	printf("settled %s %u\n", rests[rest], took);
}

static void event_program(void *data, struct tw_agent_window_v1 *window, int32_t pid) {
	printf("program %u %d\n", ((struct held *)data)->id, pid);
}
static void event_rested(void *data, struct tw_agent_window_v1 *window) {
	printf("rested %u\n", ((struct held *)data)->id);
}

static void event_surface(void *data, struct tw_agent_window_v1 *window, uint32_t which,
		uint32_t epoch, uint32_t layout, uint32_t visual, uint32_t commits, uint32_t damage,
		uint32_t quiet, uint32_t flags, int32_t width, int32_t height, uint32_t scale,
		uint32_t popups, int32_t x, int32_t y, int32_t popup_width, int32_t popup_height,
		int32_t geometry_x, int32_t geometry_y, int32_t surface_width, int32_t surface_height) {
	if (strcmp(asked[which % 4096].what, "notify") == 0) {
		printf("changed %u %u %u %u\n", ((struct held *)data)->id, epoch, layout, visual);
		return;
	}
	printf("surface %u %u %u %u %u %u %u %u %dx%d %u %u %d,%d %dx%d\n", ((struct held *)data)->id,
		epoch, layout, visual, commits, damage, quiet, flags, width, height, scale, popups, x, y, popup_width, popup_height);
}

static void event_copy_scope(void *data, struct tw_agent_window_v1 *window, uint32_t scope) {
	printf("copy_scope %u\n", scope);
	printf("copy_window %u\n", ((struct held *)data)->id);
}

static const struct tw_agent_window_v1_listener window_listener = {
	.copy_scope = event_copy_scope,
	.size = event_size,
	.closed = event_closed,
	.opened = event_opened,
	.menus = event_menus,
	.copied = event_copied,
	.done = event_done,
	.settled = event_settled,
	.program = event_program,
	.rested = event_rested,
	.surface = event_surface,
};

static void event_started(void *data, struct tw_agent_v1 *proxy, uint32_t which, uint32_t id) {
	printf("started %u\n", id);
}
static void event_area(void *data, struct tw_agent_v1 *proxy, uint32_t id, int32_t x, int32_t y, int32_t w, int32_t h) {
	printf("area %u %d,%d %dx%d\n", id, x, y, w, h);
}

static void event_picked(void *data, struct tw_agent_v1 *proxy, uint32_t id, int32_t x, int32_t y) {
	printf("picked %u %d,%d\n", id, x, y);
}
static void event_summoned(void *data, struct tw_agent_v1 *proxy, uint32_t id) {
	printf("summoned %u\n", id);
}
static void event_stopped(void *data, struct tw_agent_v1 *proxy) {
	printf("stopped\n");
}
static void event_noted(void *data, struct tw_agent_v1 *proxy, uint32_t what, uint32_t id, int32_t x, int32_t y,
		uint32_t detail, uint32_t modifiers) {
	static const char *const whats[] = {"click", "key", "text"};
	char name[64] = "";
	if (what == TW_AGENT_V1_NOTED_KEY) {
		xkb_keysym_get_name(detail, name, sizeof(name));
	} else {
		snprintf(name, sizeof(name), "%u", detail);
	}
	printf("noted %s %u %d,%d %s %u\n", whats[what], id, x, y, name, modifiers);
}
static void event_note_over(void *data, struct tw_agent_v1 *proxy, uint32_t why) {
	static const char *const whys[] = {"asked", "time", "locked", "stopped", "closed"};
	printf("note over %s\n", whys[why]);
}
static void event_identified(void *data, struct tw_agent_v1 *proxy, uint32_t which, uint32_t workspace,
		uint32_t focused, const char *app, const char *title) {
	printf("identified %u %u %s %s\n", workspace, focused, app ? app : "-", title ? title : "-");
}

static void event_lock_state(void *data, struct tw_agent_v1 *proxy, uint32_t locked) {
	printf("lock %u\n", locked);
}

static const struct tw_agent_v1_listener agent_listener = {
	.identified = event_identified,
	.lock_state = event_lock_state,
	.started = event_started,
	.picked = event_picked,
	.picked_area = event_area,
	.summoned = event_summoned,
	.stopped = event_stopped,
	.noted = event_noted,
	.note_over = event_note_over,
};

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	if (strcmp(interface, tw_agent_v1_interface.name) == 0) {
		agent = wl_registry_bind(registry, name, &tw_agent_v1_interface, 6);
		tw_agent_v1_add_listener(agent, &agent_listener, NULL);
	} else if (strcmp(interface, tw_windows_v1_interface.name) == 0) {
		windows = wl_registry_bind(registry, name, &tw_windows_v1_interface, 1);
	}
}
static void registry_remove(void *data, struct wl_registry *registry, uint32_t name) {
}
static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_remove,
};

static void synced(void *data, struct wl_callback *callback, uint32_t value) {
	wl_callback_destroy(callback);
	printf("synced\n");
}
static const struct wl_callback_listener sync_listener = {.done = synced};

static int memory_file(const void *contents, size_t size) {
	int fd = memfd_create("tw-test-agent", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (ftruncate(fd, (off_t)size) != 0 ||
			(contents != NULL && write(fd, contents, size) != (ssize_t)size) ||
			fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) != 0) {
		perror("tw-test-agent: a file in memory");
		exit(1);
	}
	return fd;
}

/* Puts \n, \t and \0 in a text. */
static void unescape(char *text) {
	char *to = text;
	for (; *text != '\0'; text++) {
		if (text[0] == '\\' && (text[1] == 'n' || text[1] == 't')) {
			*to++ = *++text == 'n' ? '\n' : '\t';
		} else if (text[0] == '\\' && text[1] == '0') {
			*to++ = (char)0xc0;
			*to++ = (char)0x80;
			text++;
		} else {
			*to++ = *text;
		}
	}
	*to = '\0';
}

static struct held *held_find(uint32_t id) {
	for (size_t i = 0; i < 32; i++) {
		if (held[i].window != NULL && held[i].id == id) {
			return &held[i];
		}
	}
	return NULL;
}

static bool obey(char *line) {
	char what[16] = "", name[128];
	int used = 0, more = 0;
	uint32_t id = 0;
	int n[7] = {0};
	sscanf(line, "%15s%n", what, &used);
	char *rest = line + used;
	if (strcmp(what, "quit") == 0) {
		return false;
	} else if (strcmp(what, "sync") == 0) {
		wl_callback_add_listener(wl_display_sync(display), &sync_listener, NULL);
		return true;
	} else if (strcmp(what, "pick") == 0) {
		tw_agent_v1_pick(agent);
		return true;
	} else if (strcmp(what, "resume") == 0) {
		tw_agent_v1_resume(agent);
		return true;
	} else if (strcmp(what, "start") == 0) {
		sscanf(rest, "%u %n", &id, &more);
		tw_agent_v1_start(agent, ++serial, rest + more, id);
		return true;
	} else if (strcmp(what, "show") == 0) {
		sscanf(rest, "%127s %u", name, &id);
		tw_windows_v1_show(windows, name, id);
		return true;
	}
	if (sscanf(rest, "%u %n", &id, &more) != 1) {
		fprintf(stderr, "tw-test-agent: what is: %s\n", line);
		return true;
	}
	rest += more;
	if (strcmp(what, "identify") == 0) {
		tw_agent_v1_identify(agent, ++serial, id);
		return true;
	}
	struct held *of = held_find(id);
	if (strcmp(what, "hold") == 0) {
		if (of != NULL) {
			return true;
		}
		for (size_t i = 0; i < 32 && of == NULL; i++) {
			of = held[i].window == NULL ? &held[i] : NULL;
		}
		if (of == NULL) {
			fprintf(stderr, "tw-test-agent: too many windows\n");
			return true;
		}
		*of = (struct held){id, tw_agent_v1_hold(agent, id)};
		tw_agent_window_v1_add_listener(of->window, &window_listener, of);
		return true;
	} else if (strcmp(what, "focus") == 0) {
		tw_windows_v1_focus(windows, id);
		return true;
	} else if (strcmp(what, "note") == 0) {
		tw_agent_v1_note(agent, id);
		return true;
	} else if (strcmp(what, "arrange") == 0) {
		sscanf(rest, "%d %d", &n[0], &n[1]);
		tw_agent_v1_arrange(agent, id, (uint32_t)n[0], n[1]);
		return true;
	} else if (of == NULL) {
		fprintf(stderr, "tw-test-agent: window %u is not held\n", id);
		return true;
	}
	struct tw_agent_window_v1 *window = of->window;
	if (strcmp(what, "release") == 0) {
		tw_agent_window_v1_destroy(window);
		of->window = NULL;
		return true;
	} else if (strcmp(what, "wait") == 0) {
		tw_agent_window_v1_wait(window, (uint32_t)strtoul(rest, NULL, 10));
		return true;
	} else if (strcmp(what, "if_still") == 0) {
		tw_agent_window_v1_only_if_still(window);
		return true;
	} else if (strcmp(what, "scope") == 0) {
		tw_agent_window_v1_input_scope(window, (uint32_t)strtoul(rest, NULL, 10));
		return true;
	} else if (strcmp(what, "if_observed") == 0) {
		uint32_t epoch, layout, visual;
		if (sscanf(rest, "%u %u %u", &epoch, &layout, &visual) == 3) {
			tw_agent_window_v1_only_if_observed(window, epoch, layout, visual);
		}
		return true;
	} else if (strcmp(what, "clear_marks") == 0) {
		tw_agent_window_v1_clear_marks(window);
		return true;
	} else if (strcmp(what, "mark") == 0) {
		sscanf(rest, "%d %d %d %d %d", &n[0], &n[1], &n[2], &n[3], &n[4]);
		tw_agent_window_v1_mark(window, (uint32_t)n[0], n[1], n[2], n[3], n[4]);
		return true;
	}
	struct asked *asks = &asked[++serial % 4096];
	snprintf(asks->what, sizeof(asks->what), "%s", what);
	if (strcmp(what, "still") == 0) {
		tw_agent_window_v1_still(window, serial);
	} else if (strcmp(what, "wait_user") == 0) {
		tw_agent_window_v1_wait_user(window, serial);
	} else if (strcmp(what, "observe") == 0) {
		tw_agent_window_v1_observe(window, serial);
	} else if (strcmp(what, "notify") == 0) {
		uint32_t epoch, layout, visual;
		if (sscanf(rest, "%u %u %u", &epoch, &layout, &visual) == 3) {
			tw_agent_window_v1_notify_change(window, serial, epoch, layout, visual);
		}
	} else if (strcmp(what, "text") == 0) {
		unescape(rest);
		tw_agent_window_v1_text(window, serial, rest);
	} else if (strcmp(what, "key") == 0) {
		sscanf(rest, "%127s %d", name, &n[0]);
		tw_agent_window_v1_key(window, serial, xkb_keysym_from_name(name, XKB_KEYSYM_NO_FLAGS),
			(uint32_t)n[0]);
	} else if (strcmp(what, "paste") == 0) {
		sscanf(rest, "%127s %n", name, &more);
		int fd = memory_file(rest + more, strlen(rest + more));
		tw_agent_window_v1_paste(window, serial, name, fd, (uint32_t)strlen(rest + more));
		close(fd);
	} else if (strcmp(what, "much") == 0) { /* a text so long */
		sscanf(rest, "%127s %d", name, &n[0]);
		char *letters = malloc((size_t)n[0]);
		memset(letters, 'x', (size_t)n[0]);
		int fd = memory_file(letters, (size_t)n[0]);
		tw_agent_window_v1_paste(window, serial, name, fd, (uint32_t)n[0]);
		close(fd);
		free(letters);
	} else if (strcmp(what, "capture") == 0) {
		sscanf(rest, "%d %d %d %d %d %d %n", &n[0], &n[1], &n[2], &n[3], &n[4], &n[5], &more);
		size_t size = (size_t)n[4] * (size_t)n[5] * 4;
		int fd = memory_file(NULL, size);
		asks->memory = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		asks->width = n[4];
		asks->height = n[5];
		snprintf(asks->places, sizeof(asks->places), "%s", rest + more);
		tw_agent_window_v1_capture(window, serial, n[0], n[1], n[2], n[3], fd, (uint32_t)n[4],
			(uint32_t)n[5]);
		close(fd);
	} else {
		sscanf(rest, "%d %d %d %d %d %d %d", &n[0], &n[1], &n[2], &n[3], &n[4], &n[5], &n[6]);
		if (strcmp(what, "click") == 0) {
			tw_agent_window_v1_click(window, serial, n[0], n[1], (uint32_t)n[2], (uint32_t)n[3],
				(uint32_t)n[4]);
		} else if (strcmp(what, "drag") == 0) {
			tw_agent_window_v1_drag(window, serial, n[0], n[1], n[2], n[3], (uint32_t)n[4],
				(uint32_t)n[5]);
		} else if (strcmp(what, "scroll") == 0) {
			tw_agent_window_v1_scroll(window, serial, n[0], n[1], n[2], n[3], (uint32_t)n[4]);
		} else if (strcmp(what, "settle") == 0) {
			tw_agent_window_v1_settle(window, serial, (uint32_t)n[0], (uint32_t)n[1],
				(uint32_t)n[2]);
		} else {
			fprintf(stderr, "tw-test-agent: what is: %s\n", line);
		}
	}
	return true;
}

/* A number that tw put in the environment, or -1. */
static int given(const char *name) {
	const char *value = getenv(name);
	return value != NULL ? atoi(value) : -1;
}

int main(int argc, char *argv[]) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	int app = given("TW_AGENT_APP");
	display = wl_display_connect(NULL);
	if (display == NULL || argc != 2) {
		fprintf(stderr, "tw-test-agent: no display, or no pipe given\n");
		return 1;
	}
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (strcmp(argv[1], "look") == 0) {
		printf("%s\n", agent != NULL ? "shown" : "not shown");
		return 0;
	}
	/* For writing too: it does not end when the one who writes does. */
	int orders = open(argv[1], O_RDWR | O_CLOEXEC);
	if (agent == NULL || orders < 0 || app < 0) {
		fprintf(stderr, "tw-test-agent: not started by tw\n");
		return 1;
	}
	printf("ready\n");
	static char buffer[1 << 16];
	size_t length = 0;
	for (;;) {
		struct pollfd fds[] = {
			{.fd = wl_display_get_fd(display), .events = POLLIN},
			{.fd = orders, .events = POLLIN},
			{.fd = app, .events = POLLIN},
		};
		while (wl_display_dispatch_pending(display) > 0) {
		}
		wl_display_flush(display);
		if (poll(fds, 3, -1) < 0 && errno != EINTR) {
			return 1;
		}
		if (fds[0].revents != 0 && wl_display_dispatch(display) < 0) {
			printf("disconnected\n");
			return 1;
		}
		if (fds[1].revents & POLLIN) {
			ssize_t got = read(orders, buffer + length, sizeof(buffer) - 1 - length);
			length += got > 0 ? (size_t)got : 0;
			buffer[length] = '\0';
			char *line = buffer, *end;
			while ((end = strchr(line, '\n')) != NULL) {
				*end = '\0';
				if (getenv("TW_TEST_TIMES") != NULL) {
					printf("%.1f %s\n", ms(), line);
				}
				if (!obey(line)) {
					return 0;
				}
				line = end + 1;
			}
			length -= (size_t)(line - buffer);
			memmove(buffer, line, length);
		}
		if (fds[2].revents & (POLLHUP | POLLERR)) {
			printf("the program has gone\n");
			return 0;
		}
	}
}

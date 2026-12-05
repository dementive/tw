#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <wayland-client.h>

#include "box.h"
#include "fractional-scale-v1-client-protocol.h"
#include "keys.h"
#include "seat.h"
#include "viewporter-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

static const struct box_app *app;
static bool verbose;

static void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *format, ...) {
	if (verbose) {
		va_list args;
		va_start(args, format);
		vfprintf(stderr, format, args);
		va_end(args);
		fputc('\n', stderr);
	}
}

static struct wl_display *display;
static struct wl_registry *registry;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct wp_viewporter *viewporter;
static struct wp_fractional_scale_manager_v1 *scale_manager;
static struct xdg_activation_v1 *activation;

static struct wl_surface *surface;
static struct zwlr_layer_surface_v1 *layer_surface;
static struct wp_viewport *viewport;
static struct wp_fractional_scale_v1 *fractional;
static struct wl_buffer *buffer;
static bool configured, dirty, running;
static bool closed; /* the compositor closed the box; acted on after the dispatch */
static uint32_t scale = 120; /* of the screen the box is on, in 120ths */
static int timer_fd = -1;

int box_px(int logical) {
	return (logical * (int)scale + 60) / 120;
}

void box_redraw(void) {
	dirty = true;
}

void box_quit(void) {
	running = false;
}

void box_timer(int ms) {
	struct itimerspec spec = {.it_value = {ms / 1000, (long)(ms % 1000) * 1000000}};
	if (timer_fd >= 0) {
		timerfd_settime(timer_fd, 0, &spec, NULL);
	}
}

/* --- The picture ------------------------------------------------------------- */

static void paint(void) {
	dirty = false;
	if (!configured) {
		return;
	}
	font_open(app->font, verbose); /* once */
	struct picture picture;
	if (!picture_open(&picture, box_px(app->width), box_px(app->height))) {
		fprintf(stderr, "%s: no memory for the picture\n", program_invocation_short_name);
		running = false;
		return;
	}
	app->draw(&picture);
	struct wl_buffer *drawn = picture_close(&picture, shm);
	wl_surface_attach(surface, drawn, 0, 0);
	if (viewport != NULL) {
		wp_viewport_set_destination(viewport, app->width, app->height);
	}
	wl_surface_damage_buffer(surface, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_commit(surface);
	if (buffer != NULL) {
		wl_buffer_destroy(buffer);
	}
	buffer = drawn;
	say("draw %dx%d", box_px(app->width), box_px(app->height));
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *layer, uint32_t serial,
		uint32_t width, uint32_t height) {
	zwlr_layer_surface_v1_ack_configure(layer, serial);
	if (!configured) {
		configured = true;
		dirty = true;
	}
}

static void box_close(void) {
	struct wl_proxy *proxies[] = {
		(struct wl_proxy *)buffer, (struct wl_proxy *)fractional, (struct wl_proxy *)viewport,
		(struct wl_proxy *)layer_surface, (struct wl_proxy *)surface,
	};
	for (size_t i = 0; i < LENGTH(proxies); i++) {
		if (proxies[i] != NULL) {
			wl_proxy_destroy(proxies[i]);
		}
	}
	buffer = NULL;
	fractional = NULL;
	viewport = NULL;
	layer_surface = NULL;
	surface = NULL;
	configured = false;
}

/*
 * The screen it was on went away. Acted on once every event read with this
 * one has been handled: events about the box's surface come in the same
 * batch (the keyboard and the pointer leaving it), and libwayland (1.26)
 * loses a reference to a surface destroyed while an event naming it waits
 * in the queue, so that the surface is never freed.
 */
static void layer_closed(void *data, struct zwlr_layer_surface_v1 *layer) {
	closed = true;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
	.configure = layer_configure,
	.closed = layer_closed,
};

static void scale_preferred(void *data, struct wp_fractional_scale_v1 *object, uint32_t value) {
	if (value != scale && value != 0) {
		scale = value;
		dirty = true;
	}
}

static const struct wp_fractional_scale_v1_listener scale_listener = {
	.preferred_scale = scale_preferred,
};

void box_open(void) {
	if (surface != NULL) {
		box_close();
	}
	surface = wl_compositor_create_surface(compositor);
	/* On the overlay layer, above a fullscreen window too, taking every key
	 * while it is open. No anchor: the compositor centres it, and no output
	 * named: on the screen in use. */
	layer_surface = zwlr_layer_shell_v1_get_layer_surface(layer_shell, surface, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, app->name);
	zwlr_layer_surface_v1_add_listener(layer_surface, &layer_listener, NULL);
	zwlr_layer_surface_v1_set_size(layer_surface, (uint32_t)app->width, (uint32_t)app->height);
	zwlr_layer_surface_v1_set_keyboard_interactivity(layer_surface, 1);
	if (viewporter != NULL && scale_manager != NULL) {
		viewport = wp_viewporter_get_viewport(viewporter, surface);
		fractional = wp_fractional_scale_manager_v1_get_fractional_scale(scale_manager, surface);
		wp_fractional_scale_v1_add_listener(fractional, &scale_listener, NULL);
	}
	wl_surface_commit(surface);
}

/* --- Keys and the mouse ------------------------------------------------------ */

bool box_repeated(void) {
	return keys_repeated();
}

static void key(xkb_keysym_t sym, const char *text, unsigned mods) {
	app->key(sym, text, (mods & KEYS_CTRL) != 0, (mods & KEYS_ALT) != 0);
}

static void keyboard_entered(void) {
	say("keyboard");
}

static const struct keys_app keys = {
	.key = key,
	.entered = keyboard_entered,
};

static void button(int x, int y, uint32_t which, bool pressed) {
	if (which == BTN_LEFT && pressed && app->click != NULL) {
		app->click(x, y);
	}
}

static void scroll(int x, int y, int steps, bool wheel) {
	if (app->scroll != NULL) {
		app->scroll(x, y, steps);
	}
}

static const struct seat_app seat = {
	.keyboard = keys_listen,
	.button = button,
	.scroll = scroll,
	/* A step for each of these a finger goes: a little under a row. */
	.finger_step = 24,
};

/* --- Activation tokens ------------------------------------------------------- */

static void token_done(void *data, struct xdg_activation_token_v1 *made, const char *token) {
	void (*done)(const char *) = data;
	xdg_activation_token_v1_destroy(made);
	done(token);
}

static const struct xdg_activation_token_v1_listener token_listener = {
	.done = token_done,
};

void box_token(void (*done)(const char *token)) {
	if (activation == NULL || surface == NULL) {
		done(NULL);
		return;
	}
	struct xdg_activation_token_v1 *token = xdg_activation_v1_get_activation_token(activation);
	xdg_activation_token_v1_add_listener(token, &token_listener, (void *)done);
	xdg_activation_token_v1_set_serial(token, seat_serial(), seat_get());
	xdg_activation_token_v1_set_surface(token, surface);
	xdg_activation_token_v1_commit(token);
}

/* --- The connection ---------------------------------------------------------- */

static void registry_global(void *data, struct wl_registry *from, uint32_t name,
		const char *interface, uint32_t version) {
	if (strcmp(interface, wl_compositor_interface.name) == 0 && version >= 4) {
		compositor = wl_registry_bind(from, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(from, name, &wl_shm_interface, 1);
	} else if (seat_global(&seat, from, name, interface, version)) {
		return;
	} else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
		layer_shell = wl_registry_bind(from, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
		viewporter = wl_registry_bind(from, name, &wp_viewporter_interface, 1);
	} else if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0) {
		scale_manager = wl_registry_bind(from, name,
			&wp_fractional_scale_manager_v1_interface, 1);
	} else if (strcmp(interface, xdg_activation_v1_interface.name) == 0) {
		activation = wl_registry_bind(from, name, &xdg_activation_v1_interface, 1);
	} else if (app->global != NULL) {
		app->global(from, name, interface, version);
	}
}

static void registry_global_remove(void *data, struct wl_registry *from, uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

bool box_connect(const struct box_app *with, bool say_more) {
	app = with;
	verbose = say_more;
	bool keys_ready = keys_open(&keys);
	timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	display = wl_display_connect(NULL);
	if (display == NULL) {
		fprintf(stderr, "%s: no Wayland compositor\n", program_invocation_short_name);
		return false;
	}
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	if (wl_display_roundtrip(display) < 0 || compositor == NULL || shm == NULL ||
			seat_get() == NULL || layer_shell == NULL || !keys_ready) {
		fprintf(stderr, "%s: this compositor has no layer shell\n", program_invocation_short_name);
		return false;
	}
	return true;
}

bool box_roundtrip(void) {
	return wl_display_roundtrip(display) >= 0;
}

static struct {
	int fd;
	void (*ready)(void);
} watched[4];

void box_watch(int fd, void (*ready)(void)) {
	for (size_t i = 0; i < LENGTH(watched); i++) {
		if (watched[i].ready != NULL && watched[i].fd == fd) {
			watched[i].ready = ready;
			return;
		}
	}
	for (size_t i = 0; ready != NULL && i < LENGTH(watched); i++) {
		if (watched[i].ready == NULL) {
			watched[i].fd = fd;
			watched[i].ready = ready;
			return;
		}
	}
}

bool box_only_one(const char *name, bool say_more) {
	verbose = say_more;
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	char path[4096];
	if (runtime == NULL || snprintf(path, sizeof(path), "%s/%s.pid", runtime, name) >=
			(int)sizeof(path)) {
		return true;
	}
	int lock = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (lock < 0) {
		return true;
	}
	if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
		char text[32] = "";
		ssize_t length = read(lock, text, sizeof(text) - 1);
		long pid = length > 0 ? strtol(text, NULL, 10) : 0;
		if (pid > 0) {
			kill((pid_t)pid, SIGTERM);
			say("closed the one that was open");
		}
		close(lock);
		return false;
	}
	char text[32];
	int length = snprintf(text, sizeof(text), "%d\n", (int)getpid());
	if (ftruncate(lock, 0) != 0 || write(lock, text, (size_t)length) != length) {
		say("could not write %s", path);
	}
	return true; /* the lock stays open, and held, until the exit */
}

pid_t box_compositor_pid(void) {
	struct ucred peer;
	socklen_t size = sizeof(peer);
	if (display == NULL || getsockopt(wl_display_get_fd(display), SOL_SOCKET, SO_PEERCRED,
			&peer, &size) != 0) {
		return 0;
	}
	return peer.pid;
}

void box_run(void) {
	running = true;
	while (running) {
		if (dirty) {
			paint();
		}
		if (wl_display_flush(display) < 0 && errno != EAGAIN) {
			break;
		}
		struct pollfd fds[3 + LENGTH(watched)] = {
			{wl_display_get_fd(display), POLLIN, 0},
			{keys_fd(), POLLIN, 0},
			{timer_fd, POLLIN, 0},
		};
		for (size_t i = 0; i < LENGTH(watched); i++) {
			fds[3 + i] = (struct pollfd){watched[i].ready != NULL ? watched[i].fd : -1, POLLIN, 0};
		}
		if (poll(fds, LENGTH(fds), -1) < 0) {
			if (errno == EINTR) {
				continue;
			}
			break;
		}
		if (fds[0].revents != 0 && wl_display_dispatch(display) < 0) {
			break;
		}
		if (closed) {
			closed = false;
			if (app->closed != NULL) {
				app->closed();
			} else {
				running = false;
			}
		}
		uint64_t fired;
		if ((fds[1].revents & POLLIN) != 0 && running) {
			keys_repeat();
		}
		if ((fds[2].revents & POLLIN) != 0 &&
				read(timer_fd, &fired, sizeof(fired)) == sizeof(fired) && app->timer != NULL) {
			app->timer();
		}
		for (size_t i = 0; i < LENGTH(watched); i++) {
			if (fds[3 + i].revents != 0 && watched[i].ready != NULL && running) {
				watched[i].ready();
			}
		}
	}
}

void box_disconnect(void) {
	if (display != NULL) {
		box_close();
		struct wl_proxy *proxies[] = {
			(struct wl_proxy *)compositor, (struct wl_proxy *)shm,
			(struct wl_proxy *)layer_shell, (struct wl_proxy *)viewporter,
			(struct wl_proxy *)scale_manager, (struct wl_proxy *)activation,
			(struct wl_proxy *)registry,
		};
		/* Only our side of each: the compositor drops its own with the
		 * connection. */
		seat_finish();
		for (size_t i = 0; i < LENGTH(proxies); i++) {
			if (proxies[i] != NULL) {
				wl_proxy_destroy(proxies[i]);
			}
		}
		wl_display_flush(display);
		wl_display_disconnect(display);
		display = NULL;
	}
	keys_close();
	if (timer_fd >= 0) {
		close(timer_fd);
	}
	timer_fd = -1;
	font_close();
}

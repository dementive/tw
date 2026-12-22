/*
 * tw-lock: the lock screen, a client of ext-session-lock-v1 (tw's half is in
 * src/lock.c). It covers every screen with a black picture and a box in the
 * middle, takes the password, and asks PAM to check it. Nothing else runs:
 * no animation, no helper but a child that waits for PAM's answer, and no
 * timer but the one that limits how long that answer is waited for.
 *
 * The password is checked against a PAM service by name (config.h): the
 * machine's own stack, the same one a console login uses. It runs in a child
 * of its own, so PAM's failure delay (FAIL_DELAY in /etc/login.defs, three
 * seconds on this machine) does not keep the lock screen from drawing or
 * from reading keys.
 *
 *   -d    say what it does, on stderr
 *
 * It is started by tw when the session locks (src/lock.c) and by tw-control's
 * Session row; it is not meant to be started by hand.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-client.h>

#include "file.h"
#include "animals.h"
#include "config.h"
#include "draw.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "keys.h"
#include "say.h"
#include "seat.h"
#include "surface.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))


static struct wl_display *display;
static struct wl_registry *registry;
static struct ext_session_lock_manager_v1 *lock_manager;
static struct ext_session_lock_v1 *session_lock;

/* One per screen, in the order they were announced. */
struct screen {
	struct wl_output *output;
	uint32_t global; /* its name in the registry, to know it went */
	struct surface surface;
	struct ext_session_lock_surface_v1 *lock_surface;
	int width, height; /* as configured, in logical pixels */
	bool configured;
	bool gone; /* unplugged or turned off; closed after the dispatch */
	struct screen *next;
};
static struct screen *screens;

static bool locked;   /* the compositor sent the locked event */
static bool running;
static bool refused;  /* the compositor said finished before locking */

/* A password is with PAM. What is typed meanwhile is the next attempt, kept
 * until the answer: nothing of it is lost, and the box does not change. */
static bool checking;
static size_t checked_characters; /* of the password being checked */
static bool entered_ahead;        /* ...and Return has been pressed on the next one */
static bool granted;  /* the password was right before tw had said "locked" */

static char password[max_password + 1];
static size_t password_length;
static size_t whole = animal_keys; /* characters that draw a whole animal */
static size_t animal = LENGTH(animals); /* which of animals[] the box draws; none yet */

/* The check under way, one child per attempt. */
static int auth_fd = -1;
static pid_t auth_pid = -1;
static int check_timer = -1; /* made for the first check, armed only during one */

static void redraw(void);
static void auth_start(void);
static void password_clear(void);

/* --- The picture ------------------------------------------------------------- */

/* Logical pixels to the picture's, at the scale of the screen it is on. */
static int screen_px(const struct screen *screen, int logical) {
	return surface_px(&screen->surface, logical);
}

static size_t password_characters(void) {
	size_t count = 0;
	for (size_t i = 0; i < password_length; i++) {
		if ((password[i] & 0xc0) != 0x80) {
			count++;
		}
	}
	return count;
}

/*
 * What tw-lock keeps between two locks, in the user's state directory
 * ($XDG_STATE_HOME, else ~/.local/state), each a small file only the user can
 * read: `tw-lock` holds the length of the password, and `tw-lock-seen` which
 * animals have been shown since all of them were. A missing or unreadable
 * file is not an error; tw-lock goes without.
 */
static bool state_path(char *path, size_t size, const char *name) {
	const char *state = getenv("XDG_STATE_HOME");
	const char *home = getenv("HOME");
	int length;
	if (state != NULL && state[0] == '/') {
		length = snprintf(path, size, "%s/%s", state, name);
	} else if (home != NULL && home[0] == '/') {
		length = snprintf(path, size, "%s/.local/state/%s", home, name);
	} else {
		return false;
	}
	return length > 0 && (size_t)length < size;
}

/* What is in the file, as text; false if there is none. */
static bool state_read(const char *name, char *text, size_t size) {
	char path[PATH_MAX];
	if (!state_path(path, sizeof(path), name)) {
		return false;
	}
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	ssize_t got = read(fd, text, size - 1);
	close(fd);
	if (got <= 0) {
		return false;
	}
	text[got] = '\0';
	return true;
}

static void state_write(const char *name, const char *text) {
	char path[PATH_MAX];
	struct file_write file;
	if (!state_path(path, sizeof(path), name)) {
		return;
	}
	if (!file_write_open(&file, path, 0600)) {
		say("cannot keep %s: %s", name, strerror(errno));
		return;
	}
	fchmod(fileno(file.stream), 0600); /* also one that was there with another */
	fputs(text, file.stream);
	if (!file_write_close(&file)) {
		say("cannot keep %s: %s", name, strerror(errno));
	}
}

/*
 * The length of the password, learned: tw-lock cannot tell which character is
 * the last, but it knows the length of one that has just unlocked the
 * session, and keeps it for the next lock. Until there is one, and when it is
 * not a sensible number, `animal_keys` is used.
 */
static void whole_load(void) {
	char text[32];
	if (state_read("tw-lock", text, sizeof(text))) {
		unsigned long value = strtoul(text, NULL, 10);
		if (value >= 1 && value <= max_password) {
			whole = value;
		}
	}
}

static void whole_save(size_t typed) {
	if (typed != whole && typed >= 1 && typed <= max_password) {
		char text[32];
		whole = typed;
		snprintf(text, sizeof(text), "%zu\n", typed);
		state_write("tw-lock", text);
		say("kept the length %zu", typed);
	}
}

/*
 * A new animal: one that has not been shown since every animal was, so that
 * none comes round again before the others have. Which have been shown is a
 * bit for each, kept between locks as hexadecimal bytes. A file from before
 * there were more animals, or one that is nonsense, only means some are
 * counted as not shown.
 */
static unsigned char seen[(LENGTH(animals) + 7) / 8];

static bool animal_seen(size_t i) {
	return (seen[i / 8] >> (i % 8) & 1) != 0;
}

static void seen_load(void) {
	char text[2 * sizeof(seen) + 2];
	if (!state_read("tw-lock-seen", text, sizeof(text))) {
		return;
	}
	for (size_t i = 0; i < sizeof(seen) && isxdigit((unsigned char)text[2 * i]) &&
			isxdigit((unsigned char)text[2 * i + 1]); i++) {
		char pair[3] = {text[2 * i], text[2 * i + 1], '\0'};
		seen[i] = (unsigned char)strtoul(pair, NULL, 16);
	}
}

static void seen_save(void) {
	char text[2 * sizeof(seen) + 2];
	for (size_t i = 0; i < sizeof(seen); i++) {
		snprintf(text + 2 * i, 3, "%02x", seen[i]);
	}
	strcat(text, "\n");
	state_write("tw-lock-seen", text);
}

static void animal_pick(void) {
	size_t left = 0;
	for (size_t i = 0; i < LENGTH(animals); i++) {
		left += !animal_seen(i);
	}
	if (left == 0) {
		/* All have been; start over, not with the one on the screen. */
		memset(seen, 0, sizeof(seen));
		if (animal < LENGTH(animals)) {
			seen[animal / 8] |= (unsigned char)(1u << (animal % 8));
			left = LENGTH(animals) - 1;
		} else {
			left = LENGTH(animals);
		}
	}
	uint32_t random = 0;
	if (getrandom(&random, sizeof(random), 0) != (ssize_t)sizeof(random)) {
		random = (uint32_t)getpid() * 2654435761u;
	}
	size_t skip = left > 1 ? random % left : 0;
	size_t pick = 0;
	for (size_t i = 0; i < LENGTH(animals); i++) {
		if (!animal_seen(i) && skip-- == 0) {
			pick = i;
			break;
		}
	}
	animal = pick;
	seen[pick / 8] |= (unsigned char)(1u << (pick % 8));
	if (left == 1) {
		/* That was the last: the next round starts with it counted. */
		memset(seen, 0, sizeof(seen));
		seen[pick / 8] |= (unsigned char)(1u << (pick % 8));
	}
	seen_save();
}

static unsigned cell_dots(const char **at) {
	uint32_t code = text_character(at);
	return code >= 0x2800 && code <= 0x28ff ? code - 0x2800 : 0;
}

/* Paints the whole screen: black, and the box with the animal in it. */
static void draw_screen(struct screen *screen) {
	if (!screen->configured) {
		return;
	}
	/* The configured size is the surface's, whatever the pixels behind it. */
	int width = screen_px(screen, screen->width);
	int height = screen_px(screen, screen->height);
	struct picture picture;
	if (!picture_open(&picture, width, height)) {
		fprintf(stderr, "%s: no memory for the picture\n", program_invocation_short_name);
		running = false;
		return;
	}
	picture_fill(&picture, 0, 0, width, height, colour_screen);

	/* The animal: the more is typed the more of it is there, all of it from
	 * `whole` characters on. It is made of braille cells, two dots wide
	 * and four high (animals.h), and each dot is a square here. The dots
	 * appear a line of dots at a time from the top. */
	const char *art = animals[animal];
	size_t dots = 0, rows = 0, columns = 0;
	for (const char *row = art; *row != '\0'; row++, rows++) {
		size_t cells = 0;
		while (*row != '\n') {
			dots += (size_t)__builtin_popcount(cell_dots(&row));
			cells++;
		}
		columns = cells > columns ? cells : columns;
	}
	size_t characters = checking ? checked_characters : password_characters();
	size_t shown = characters >= whole ? dots : dots * characters / whole;

	int dot = screen_px(screen, dot_size);
	int pitch = screen_px(screen, dot_pitch);
	int pad = screen_px(screen, padding);
	int box_w = screen_px(screen, box_width);
	int box_h = 2 * pad + (int)rows * 4 * pitch;
	int box_x = (width - box_w) / 2;
	int box_y = (height - box_h) / 2;
	int edge = screen_px(screen, border);
	picture_fill(&picture, box_x, box_y, box_w, box_h, colour_border);
	picture_fill(&picture, box_x + edge, box_y + edge, box_w - 2 * edge, box_h - 2 * edge,
		colour_background);

	static const unsigned char bit[2][4] = {{1, 2, 4, 64}, {8, 16, 32, 128}};
	int x0 = box_x + (box_w - (int)columns * 2 * pitch) / 2;
	int y0 = box_y + pad;
	size_t left = shown;
	const char *row = art;
	for (int line = 0; left > 0 && *row != '\0'; line++, row += strcspn(row, "\n") + 1) {
		for (int dy = 0; dy < 4 && left > 0; dy++) {
			const char *at = row;
			for (int column = 0; *at != '\n' && left > 0; column += 2) {
				unsigned cell = cell_dots(&at);
				for (int dx = 0; dx < 2 && left > 0; dx++) {
					if ((cell & bit[dx][dy]) != 0) {
						picture_fill(&picture, x0 + (column + dx) * pitch,
							y0 + (line * 4 + dy) * pitch, dot, dot, colour_text);
						left--;
					}
				}
			}
		}
	}

	surface_show(&screen->surface, &picture, screen->width, screen->height);
	say("draw %dx%d animal %zu marks %zu/%zu", width, height, animal, shown, dots);
}

static void redraw(void) {
	for (struct screen *screen = screens; screen != NULL; screen = screen->next) {
		draw_screen(screen);
	}
}

/* --- The lock surfaces ------------------------------------------------------- */

static void lock_surface_configure(void *data, struct ext_session_lock_surface_v1 *lock_surface,
		uint32_t serial, uint32_t width, uint32_t height) {
	struct screen *screen = data;
	ext_session_lock_surface_v1_ack_configure(lock_surface, serial);
	screen->width = (int)width;
	screen->height = (int)height;
	screen->configured = true;
	say("surface %dx%d", screen->width, screen->height);
	draw_screen(screen);
}

static const struct ext_session_lock_surface_v1_listener lock_surface_listener = {
	.configure = lock_surface_configure,
};

static void rescaled(void *data) {
	draw_screen(data);
}

/* Gives the screen a surface of the lock, once there is a lock to give. */
static void screen_open(struct screen *screen) {
	if (session_lock == NULL || screen->surface.wl != NULL) {
		return;
	}
	surface_open(&screen->surface, rescaled, screen);
	screen->lock_surface = ext_session_lock_v1_get_lock_surface(session_lock,
		screen->surface.wl, screen->output);
	ext_session_lock_surface_v1_add_listener(screen->lock_surface, &lock_surface_listener,
		screen);
}

static void screen_close(struct screen *screen) {
	if (screen->lock_surface != NULL) {
		ext_session_lock_surface_v1_destroy(screen->lock_surface);
	}
	surface_close(&screen->surface);
	if (screen->output != NULL) {
		wl_output_destroy(screen->output);
	}
}

/* --- The session lock -------------------------------------------------------- */

static void unlock(void) {
	if (session_lock != NULL) {
		ext_session_lock_v1_unlock_and_destroy(session_lock);
		session_lock = NULL;
		/* The protocol asks for the server to have taken it before the
		 * connection goes (wl_display.sync, as a roundtrip). */
		if (wl_display_roundtrip(display) < 0) {
			say("the compositor went away while unlocking");
		}
	}
	running = false;
}

static void handle_locked(void *data, struct ext_session_lock_v1 *lock) {
	locked = true;
	say("locked");
}

static void handle_finished(void *data, struct ext_session_lock_v1 *lock) {
	/* Sent at once if the compositor will not lock for us (another lock
	 * client holds the session), or later if it gives the lock up. */
	say(locked ? "finished" : "refused");
	refused = !locked;
	if (session_lock != NULL) {
		if (locked) {
			ext_session_lock_v1_unlock_and_destroy(session_lock);
		} else {
			ext_session_lock_v1_destroy(session_lock);
		}
		session_lock = NULL;
	}
	running = false;
}

static const struct ext_session_lock_v1_listener session_lock_listener = {
	.locked = handle_locked,
	.finished = handle_finished,
};

/* --- Checking the password --------------------------------------------------- */

struct auth {
	const char *username;
	const char *password;
	bool taken;
};

static void responses_free(struct pam_response *responses, int count) {
	for (int i = 0; responses != NULL && i < count; i++) {
		free(responses[i].resp);
	}
	free(responses);
}

static int conversation(int count, const struct pam_message **messages,
		struct pam_response **responses, void *data) {
	struct auth *auth = data;
	struct pam_response *reply = calloc((size_t)count, sizeof(*reply));
	if (reply == NULL) {
		return PAM_BUF_ERR;
	}
	for (int i = 0; i < count; i++) {
		switch (messages[i]->msg_style) {
		case PAM_PROMPT_ECHO_OFF:
			/* The password once. A module that asks again is one retrying
			 * with what was just refused (pam_systemd_home does), and the
			 * answer would not change. */
			if (auth->taken) {
				responses_free(reply, i);
				return PAM_CONV_ERR;
			}
			reply[i].resp = strdup(auth->password);
			if (reply[i].resp == NULL) {
				responses_free(reply, i);
				return PAM_BUF_ERR;
			}
			auth->taken = true;
			break;
		case PAM_PROMPT_ECHO_ON:
			reply[i].resp = strdup(auth->username);
			if (reply[i].resp == NULL) {
				responses_free(reply, i);
				return PAM_BUF_ERR;
			}
			break;
		case PAM_ERROR_MSG:
		case PAM_TEXT_INFO:
			break;
		default: /* PAM_BINARY_PROMPT: not offered */
			responses_free(reply, i);
			return PAM_CONV_ERR;
		}
	}
	*responses = reply;
	return PAM_SUCCESS;
}

/* In the child: one attempt's PAM status. */
static int pam_check(const char *typed) {
	struct passwd *passwd = getpwuid(getuid());
	const char *username = passwd != NULL ? passwd->pw_name : getenv("USER");
	if (username == NULL) {
		return PAM_USER_UNKNOWN;
	}
	struct auth auth = {.username = username, .password = typed};
	const struct pam_conv conv = {.conv = conversation, .appdata_ptr = &auth};
	pam_handle_t *handle = NULL;
	const char *confdir = getenv("TW_LOCK_PAM_CONFDIR"); /* the tests */
	int status = confdir != NULL ?
		pam_start_confdir(pam_service, username, &conv, confdir, &handle) :
		pam_start(pam_service, username, &conv, &handle);
	if (status != PAM_SUCCESS) {
		return status;
	}
	status = pam_authenticate(handle, 0);
	if (status == PAM_SUCCESS) {
		/* Hands what the auth modules kept to the ones that want it at
		 * unlock (a keyring). */
		pam_setcred(handle, PAM_REFRESH_CRED);
	}
	pam_end(handle, status);
	return status;
}

static void check_timer_set(int seconds) {
	if (check_timer < 0) {
		check_timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
	}
	if (check_timer >= 0) {
		const struct itimerspec spec = {.it_value = {.tv_sec = seconds}};
		timerfd_settime(check_timer, 0, &spec, NULL);
	}
}

static int check_limit(void) {
	/* Shorter for the tests, which have a PAM stack of their own. */
	const char *test = getenv("TW_LOCK_PAM_CONFDIR") != NULL ? getenv("TW_LOCK_CHECK_SECONDS") : NULL;
	return test != NULL && atoi(test) > 0 ? atoi(test) : check_seconds;
}

static void auth_start(void) {
	int fds[2];
	if (pipe2(fds, O_CLOEXEC) != 0) {
		fprintf(stderr, "%s: pipe: %s\n", program_invocation_short_name, strerror(errno));
		return;
	}
	pid_t pid = fork();
	if (pid < 0) {
		fprintf(stderr, "%s: fork: %s\n", program_invocation_short_name, strerror(errno));
		close(fds[0]);
		close(fds[1]);
		return;
	}
	if (pid == 0) {
		close(fds[0]);
		setpgid(0, 0); /* what PAM starts goes with it, should it be given up */
		/* The password is a copy from the fork; it does not leave this
		 * process, and it goes before the process does. */
		int status = pam_check(password);
		ssize_t written = write(fds[1], &status, sizeof(status));
		(void)written;
		close(fds[1]);
		explicit_bzero(password, sizeof(password));
		_exit(0);
	}
	setpgid(pid, pid); /* by whichever gets there first */
	close(fds[1]);
	auth_fd = fds[0];
	auth_pid = pid;
	checked_characters = password_characters();
	checking = true;
	entered_ahead = false;
	password_clear(); /* the child has it; from here on, the next one */
	check_timer_set(check_limit());
	say("checking");
}

static void password_accepted(void) {
	say("unlocked");
	unlock();
}

/* The child is done with, answered or not. */
static void auth_end(void) {
	close(auth_fd);
	auth_fd = -1;
	while (waitpid(auth_pid, NULL, 0) < 0 && errno == EINTR) {
	}
	auth_pid = -1;
	check_timer_set(0);
}

static void auth_refused(int status) {
	say("authentication failed: %d", status);
	/* Wrong or not, the animal is gone: that is how the screen says so. */
	checking = false;
	animal_pick();
	redraw();
	if (entered_ahead && password_length > 0) {
		auth_start();
		redraw();
	}
}

static void auth_ready(void) {
	int status = -1;
	size_t got = 0;
	while (got < sizeof(status)) {
		ssize_t n = read(auth_fd, (char *)&status + got, sizeof(status) - got);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			break;
		}
		got += (size_t)n;
	}
	auth_end();

	if (got == sizeof(status) && status == PAM_SUCCESS) {
		password_clear();
		whole_save(checked_characters);
		/* Unlocking what tw has not yet called locked is a protocol
		 * error, which would leave the session locked: run() does it once
		 * tw has. Still "checking" meanwhile, and no more keys are taken. */
		granted = true;
		if (locked) {
			password_accepted();
		}
		return;
	}
	auth_refused(got == sizeof(status) ? status : -1);
}

/* It has taken too long: ended, with whatever it had started. */
static void auth_timeout(void) {
	uint64_t fired;
	if (read(check_timer, &fired, sizeof(fired)) != sizeof(fired) || auth_pid <= 0) {
		return;
	}
	say("check timed out");
	kill(-auth_pid, SIGKILL);
	kill(auth_pid, SIGKILL);
	auth_end();
	auth_refused(-1);
}

/* --- Keys -------------------------------------------------------------------- */

static void password_erase_character(void) {
	if (password_length == 0) {
		return;
	}
	password_length--;
	while (password_length > 0 && (password[password_length] & 0xc0) == 0x80) {
		password_length--;
	}
	password[password_length] = '\0';
}

static void password_erase_word(void) {
	while (password_length > 0 && password[password_length - 1] == ' ') {
		password_erase_character();
	}
	while (password_length > 0 && password[password_length - 1] != ' ') {
		password_erase_character();
	}
}

static void password_clear(void) {
	explicit_bzero(password, sizeof(password));
	password_length = 0;
}

/* The box shows what is typed, unless a check has its attention. */
static void typed_changed(void) {
	if (!checking) {
		redraw();
	}
}

static void key_handle(xkb_keysym_t sym, const char *text, bool ctrl) {
	if (granted || (entered_ahead && sym != XKB_KEY_Escape)) {
		return; /* it is unlocking, or the next attempt is complete */
	}
	switch (sym) {
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		if (password_length > 0) {
			if (checking) {
				entered_ahead = true;
			} else {
				auth_start();
			}
		}
		return;
	case XKB_KEY_Escape:
		password_clear();
		entered_ahead = false;
		typed_changed();
		return;
	case XKB_KEY_BackSpace:
		if (ctrl) {
			password_erase_word();
		} else {
			password_erase_character();
		}
		typed_changed();
		return;
	default:
		break;
	}
	if (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U)) {
		password_clear();
		typed_changed();
		return;
	}
	if (!ctrl && text[0] != '\0' && password_length + strlen(text) <= max_password) {
		memcpy(password + password_length, text, strlen(text));
		password_length += strlen(text);
		password[password_length] = '\0';
		typed_changed();
	}
}

static void key(xkb_keysym_t sym, const char *text, unsigned mods) {
	key_handle(sym, text, (mods & KEYS_CTRL) != 0);
}

static void keyboard_entered(void) {
	say("keyboard");
}

static const struct keys_app keys = {
	.key = key,
	.entered = keyboard_entered,
};

/* The mouse does nothing here; it has no cursor either (main()). */
static const struct seat_app seat = {
	.keyboard = keys_listen,
};

/* --- The connection ---------------------------------------------------------- */

/* The lock surface's configure says the size; nothing else of a screen is
 * used, but the object must be bound to lock its surface. */
static void output_geometry(void *data, struct wl_output *output, int32_t x, int32_t y,
		int32_t physical_width, int32_t physical_height, int32_t subpixel,
		const char *make, const char *model, int32_t transform) {
}

static void output_mode(void *data, struct wl_output *output, uint32_t flags,
		int32_t width, int32_t height, int32_t refresh) {
}

static void output_done(void *data, struct wl_output *output) {
}

static const struct wl_output_listener output_listener = {
	.geometry = output_geometry,
	.mode = output_mode,
	.done = output_done,
};

static void registry_global(void *data, struct wl_registry *from, uint32_t name,
		const char *interface, uint32_t version) {
	if (surface_global(from, name, interface, version) ||
			seat_global(&seat, from, name, interface, version)) {
		return;
	}
	if (strcmp(interface, ext_session_lock_manager_v1_interface.name) == 0) {
		lock_manager = wl_registry_bind(from, name,
			&ext_session_lock_manager_v1_interface, 1);
	} else if (strcmp(interface, wl_output_interface.name) == 0) {
		struct screen *screen = calloc(1, sizeof(*screen));
		if (screen == NULL) {
			return;
		}
		screen->global = name;
		screen->output = wl_registry_bind(from, name, &wl_output_interface, 1);
		wl_output_add_listener(screen->output, &output_listener, screen);
		screen->next = screens;
		screens = screen;
	}
}

static void registry_global_remove(void *data, struct wl_registry *from, uint32_t name) {
	for (struct screen *screen = screens; screen != NULL; screen = screen->next) {
		if (screen->global == name) {
			screen->gone = true; /* surface_close() has to wait */
		}
	}
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

/* --- Running ----------------------------------------------------------------- */

/* Closes the surfaces of the screens that went. */
static void screens_sweep(void) {
	struct screen **at = &screens;
	while (*at != NULL) {
		struct screen *screen = *at;
		if (screen->gone) {
			*at = screen->next;
			screen_close(screen);
			free(screen);
		} else {
			at = &screen->next;
		}
	}
}

static int run(void) {
	while (running) {
		/* A screen that has come since gets its lock surface here, after
		 * those of the screens that went have been destroyed: one that went
		 * and came back is one output to the compositor, which takes a second
		 * surface for it as an error. */
		for (struct screen *screen = screens; screen != NULL; screen = screen->next) {
			screen_open(screen);
		}
		if (wl_display_flush(display) < 0 && errno != EAGAIN) {
			return 1;
		}
		struct pollfd fds[] = {
			{wl_display_get_fd(display), POLLIN, 0},
			{keys_fd(), POLLIN, 0},
			{auth_fd, POLLIN, 0},
			{check_timer, POLLIN, 0},
		};
		if (poll(fds, LENGTH(fds), -1) < 0) {
			if (errno == EINTR) {
				continue;
			}
			return 1;
		}
		if ((fds[0].revents & POLLIN) != 0 && wl_display_dispatch(display) < 0) {
			return 1;
		}
		screens_sweep();
		if (granted && locked && running) {
			password_accepted();
		}
		if ((fds[1].revents & POLLIN) != 0 && running) {
			keys_repeat();
		}
		/* A check that died without an answer closes the pipe: no POLLIN. */
		if (fds[2].revents != 0 && auth_fd >= 0) {
			auth_ready();
		} else if ((fds[3].revents & POLLIN) != 0 && auth_fd >= 0) {
			auth_timeout();
		}
	}
	return 0;
}

int main(int argc, char *argv[]) {
	int status = 1;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-d") == 0) {
			verbose = true;
			continue;
		}
		fprintf(stderr, "usage: %s [-d]\n"
			"Locks the session. tw starts it when the lock is due; it is not\n"
			"meant to be started by hand.\n"
			"  -d  say what it does\n", argv[0]);
		return 1;
	}
	/* PAM must run as the user; a setuid tw-lock would be a way in. */
	if (getuid() != geteuid() || getgid() != getegid()) {
		fprintf(stderr, "%s: setuid is not supported\n", program_invocation_short_name);
		return 1;
	}
	/* The password is typed into this process's memory: no core file of it,
	 * and no other program of the user reads it with ptrace or /proc. */
	prctl(PR_SET_DUMPABLE, 0);
	setrlimit(RLIMIT_CORE, &(const struct rlimit){0, 0});

	whole_load();
	seen_load();
	animal_pick();
	bool keys_ready = keys_open(&keys);
	seat_cursor(SEAT_CURSOR_NONE);
	display = wl_display_connect(NULL);
	if (display == NULL) {
		fprintf(stderr, "%s: no Wayland compositor\n", program_invocation_short_name);
		goto out;
	}
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	if (wl_display_roundtrip(display) < 0) {
		fprintf(stderr, "%s: the compositor went away\n", program_invocation_short_name);
		goto out;
	}
	if (!surface_globals() || seat_get() == NULL || lock_manager == NULL ||
			!keys_ready) {
		fprintf(stderr, "%s: this compositor has no session lock\n",
			program_invocation_short_name);
		goto out;
	}
	/* The seat is bound in the roundtrip above; its capabilities, and with
	 * them the keyboard, may arrive a roundtrip later. The lock surfaces
	 * are given the keyboard as they are created, and the compositor sends
	 * the enter to a keyboard its side has made, so have the keyboard asked
	 * for, and the request processed, before asking for the lock. */
	for (int i = 0; i < 4 && !seat_has_keyboard(); i++) {
		if (wl_display_roundtrip(display) < 0) {
			goto out;
		}
	}
	if (!seat_has_keyboard() || wl_display_roundtrip(display) < 0) {
		goto out;
	}

	session_lock = ext_session_lock_manager_v1_lock(lock_manager);
	ext_session_lock_v1_add_listener(session_lock, &session_lock_listener, NULL);
	for (struct screen *screen = screens; screen != NULL; screen = screen->next) {
		screen_open(screen);
	}
	running = true;
	/* The protocol has every lock surface created at once; tw confirms the
	 * lock once its curtain is on every screen, not before. */
	if (wl_display_roundtrip(display) < 0) {
		running = false;
	}
	if (running) {
		status = run();
	}

out:
	for (struct screen *screen = screens; screen != NULL;) {
		struct screen *next = screen->next;
		screen_close(screen);
		free(screen);
		screen = next;
	}
	screens = NULL;
	if (auth_fd >= 0) {
		close(auth_fd);
	}
	if (auth_pid > 0) {
		/* Waiting for PAM would hold a session that is already leaving. */
		kill(-auth_pid, SIGKILL);
		kill(auth_pid, SIGKILL);
		while (waitpid(auth_pid, NULL, 0) < 0 && errno == EINTR) {
		}
	}
	if (check_timer >= 0) {
		close(check_timer);
	}
	explicit_bzero(password, sizeof(password));
	if (session_lock != NULL) {
		/* A session that stays locked, because the compositor went or the
		 * picture could not be drawn: forget the object here, send nothing,
		 * and tw sees the connection go and keeps the session locked. */
		wl_proxy_destroy((struct wl_proxy *)session_lock);
	}
	if (display != NULL) {
		struct wl_proxy *proxies[] = {
			(struct wl_proxy *)lock_manager, (struct wl_proxy *)registry,
		};
		seat_finish();
		surfaces_finish();
		for (size_t i = 0; i < LENGTH(proxies); i++) {
			if (proxies[i] != NULL) {
				wl_proxy_destroy(proxies[i]);
			}
		}
		wl_display_flush(display);
		wl_display_disconnect(display);
	}
	keys_close();
	return status == 0 && !refused ? 0 : 1;
}

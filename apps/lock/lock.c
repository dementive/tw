/*
 * tw-lock: the lock screen, a client of ext-session-lock-v1 (tw's half is in
 * src/lock.c). It covers every screen with a black picture and a box in the
 * middle, takes the password, and asks PAM to check it. Nothing else runs:
 * no timer, no animation, no helper but a child that waits for PAM's answer.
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
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "animals.h"
#include "config.h"
#include "draw.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

#define LENGTH(a) (sizeof(a) / sizeof((a)[0]))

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
static struct wl_seat *seat;
static struct wl_keyboard *keyboard;
static struct wl_pointer *pointer;
static struct ext_session_lock_manager_v1 *lock_manager;
static struct ext_session_lock_v1 *session_lock;
static struct wp_viewporter *viewporter;
static struct wp_fractional_scale_manager_v1 *scale_manager;

/* One per screen, in the order they were announced. */
struct screen {
	struct wl_output *output;
	uint32_t global; /* its name in the registry, to know it went */
	struct wl_surface *surface;
	struct ext_session_lock_surface_v1 *lock_surface;
	struct wp_viewport *viewport;
	struct wp_fractional_scale_v1 *fractional;
	struct wl_buffer *buffer; /* the picture it shows now */
	int width, height;        /* as configured, in logical pixels */
	uint32_t scale;           /* of its screen, in 120ths */
	bool configured;
	struct screen *next;
};
static struct screen *screens;

static bool locked;   /* the compositor sent the locked event */
static bool running;
static bool refused;  /* the compositor said finished before locking */

/* The password is with PAM, and keys wait for its answer. */
static bool checking;
static bool granted;  /* the password was right before tw had said "locked" */

static char password[max_password + 1];
static size_t password_length;
static size_t whole = animal_keys; /* characters that draw a whole animal */
static size_t animal = LENGTH(animals); /* which of animals[] the box draws; none yet */

/* The check under way, one child per attempt. */
static int auth_fd = -1;
static pid_t auth_pid = -1;

static void redraw(void);
static void auth_start(void);

/* --- The picture ------------------------------------------------------------- */

/* Logical pixels to the picture's, at the scale of the screen it is on. */
static int screen_px(const struct screen *screen, int logical) {
	return (logical * (int)screen->scale + 60) / 120;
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
	if (!state_path(path, sizeof(path), name)) {
		return;
	}
	/* The directory, and the ones above it that a fresh home lacks. */
	for (char *at = strchr(path + 1, '/'); at != NULL; at = strchr(at + 1, '/')) {
		*at = '\0';
		mkdir(path, 0700);
		*at = '/';
	}
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) {
		say("cannot keep %s: %s", name, strerror(errno));
		return;
	}
	size_t length = strlen(text);
	if (fchmod(fd, 0600) != 0 || write(fd, text, length) != (ssize_t)length) {
		say("cannot keep %s", name);
	}
	close(fd);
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
	/* The configured size is the surface's, whatever the pixels behind it:
	 * the viewport takes the picture there. Without a viewport it is one to
	 * one. */
	int width = screen->viewport != NULL ? screen_px(screen, screen->width) : screen->width;
	int height = screen->viewport != NULL ? screen_px(screen, screen->height) : screen->height;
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
	size_t characters = password_characters();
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

	struct wl_buffer *drawn = picture_close(&picture, shm);
	wl_surface_attach(screen->surface, drawn, 0, 0);
	if (screen->viewport != NULL) {
		wp_viewport_set_destination(screen->viewport, screen->width, screen->height);
	}
	wl_surface_damage_buffer(screen->surface, 0, 0, INT32_MAX, INT32_MAX);
	wl_surface_commit(screen->surface);
	if (screen->buffer != NULL) {
		wl_buffer_destroy(screen->buffer);
	}
	screen->buffer = drawn;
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

static void scale_preferred(void *data, struct wp_fractional_scale_v1 *object, uint32_t value) {
	struct screen *screen = data;
	if (value != 0 && value != screen->scale) {
		screen->scale = value;
		draw_screen(screen);
	}
}

static const struct wp_fractional_scale_v1_listener scale_listener = {
	.preferred_scale = scale_preferred,
};

/* Gives the screen a surface of the lock, once there is a lock to give. */
static void screen_open(struct screen *screen) {
	if (session_lock == NULL || screen->surface != NULL) {
		return;
	}
	screen->surface = wl_compositor_create_surface(compositor);
	screen->lock_surface = ext_session_lock_v1_get_lock_surface(session_lock,
		screen->surface, screen->output);
	ext_session_lock_surface_v1_add_listener(screen->lock_surface, &lock_surface_listener,
		screen);
	if (viewporter != NULL && scale_manager != NULL) {
		screen->viewport = wp_viewporter_get_viewport(viewporter, screen->surface);
		screen->fractional = wp_fractional_scale_manager_v1_get_fractional_scale(
			scale_manager, screen->surface);
		wp_fractional_scale_v1_add_listener(screen->fractional, &scale_listener, screen);
	}
}

static void screen_close(struct screen *screen) {
	if (screen->buffer != NULL) {
		wl_buffer_destroy(screen->buffer);
	}
	if (screen->fractional != NULL) {
		wp_fractional_scale_v1_destroy(screen->fractional);
	}
	if (screen->viewport != NULL) {
		wp_viewport_destroy(screen->viewport);
	}
	if (screen->lock_surface != NULL) {
		ext_session_lock_surface_v1_destroy(screen->lock_surface);
	}
	if (screen->surface != NULL) {
		wl_surface_destroy(screen->surface);
	}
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
		/* The password is a copy from the fork; it does not leave this
		 * process, and it goes before the process does. */
		int status = pam_check(password);
		ssize_t written = write(fds[1], &status, sizeof(status));
		(void)written;
		close(fds[1]);
		explicit_bzero(password, sizeof(password));
		_exit(0);
	}
	close(fds[1]);
	auth_fd = fds[0];
	auth_pid = pid;
	checking = true;
	say("checking");
}

static void password_accepted(void) {
	say("unlocked");
	unlock();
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
	close(auth_fd);
	auth_fd = -1;
	while (waitpid(auth_pid, NULL, 0) < 0 && errno == EINTR) {
	}
	auth_pid = -1;
	size_t typed = password_characters();
	explicit_bzero(password, sizeof(password));
	password_length = 0;

	if (got == sizeof(status) && status == PAM_SUCCESS) {
		whole_save(typed);
		/* Unlocking what tw has not yet called locked is a protocol
		 * error, which would leave the session locked: run() does it once
		 * tw has. Still "checking" meanwhile, so no more keys are taken. */
		granted = true;
		if (locked) {
			password_accepted();
		}
		return;
	}
	say("authentication failed: %d", status);
	/* Wrong or not, the animal is gone: that is how the screen says so. */
	checking = false;
	animal_pick();
	redraw();
}

/* --- Keys -------------------------------------------------------------------- */

static struct xkb_context *xkb;
static struct xkb_keymap *keymap;
static struct xkb_state *xkb_state;
static int repeat_rate = 25, repeat_delay = 600;
static uint32_t repeat_key;
static int repeat_fd = -1;

static void arm(int fd, int first_ms, int every_ms) {
	struct itimerspec spec = {
		.it_value = {first_ms / 1000, (long)(first_ms % 1000) * 1000000},
		.it_interval = {every_ms / 1000, (long)(every_ms % 1000) * 1000000},
	};
	if (fd >= 0) {
		timerfd_settime(fd, 0, &spec, NULL);
	}
}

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

static void key_handle(xkb_keysym_t sym, const char *text, bool ctrl) {
	if (checking) {
		/* The check has the password; nothing more until it answers. */
		return;
	}
	switch (sym) {
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
		if (password_length > 0) {
			auth_start();
		}
		return;
	case XKB_KEY_Escape:
		password_clear();
		redraw();
		return;
	case XKB_KEY_BackSpace:
		if (ctrl) {
			password_erase_word();
		} else {
			password_erase_character();
		}
		redraw();
		return;
	default:
		break;
	}
	if (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U)) {
		password_clear();
		redraw();
		return;
	}
	if (!ctrl && text[0] != '\0' && password_length + strlen(text) <= max_password) {
		memcpy(password + password_length, text, strlen(text));
		password_length += strlen(text);
		password[password_length] = '\0';
		redraw();
	}
}

static void key_from_code(uint32_t code) {
	char text[16];
	int length = xkb_state_key_get_utf8(xkb_state, code, text, sizeof(text));
	if (length <= 0 || length >= (int)sizeof(text) || (unsigned char)text[0] < 0x20 ||
			text[0] == 0x7f) {
		text[0] = '\0';
	}
	bool ctrl = xkb_state_mod_name_is_active(xkb_state, XKB_MOD_NAME_CTRL,
		XKB_STATE_MODS_EFFECTIVE) > 0;
	key_handle(xkb_state_key_get_one_sym(xkb_state, code), text, ctrl);
}

static void keyboard_keymap(void *data, struct wl_keyboard *wl_keyboard, uint32_t format,
		int32_t fd, uint32_t size) {
	char *text = format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 ?
		mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
	close(fd);
	if (text == MAP_FAILED) {
		return;
	}
	struct xkb_keymap *made = xkb_keymap_new_from_string(xkb, text,
		XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	munmap(text, size);
	if (made == NULL) {
		return;
	}
	xkb_state_unref(xkb_state);
	xkb_keymap_unref(keymap);
	keymap = made;
	xkb_state = xkb_state_new(keymap);
}

static void keyboard_enter(void *data, struct wl_keyboard *wl_keyboard, uint32_t serial,
		struct wl_surface *entered, struct wl_array *keys) {
	say("keyboard");
}

static void keyboard_leave(void *data, struct wl_keyboard *wl_keyboard, uint32_t serial,
		struct wl_surface *left) {
	/* The protocol promises no release for keys held as the focus went, so
	 * a repeat left armed would type into the password by itself. */
	repeat_key = 0;
	arm(repeat_fd, 0, 0);
}

static void keyboard_key(void *data, struct wl_keyboard *wl_keyboard, uint32_t serial,
		uint32_t time, uint32_t key, uint32_t key_state) {
	if (xkb_state == NULL) {
		return;
	}
	uint32_t code = key + 8; /* evdev to XKB */
	if (key_state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		key_from_code(code);
		/* Held, it repeats by the compositor's settings, until let go. */
		bool repeats = repeat_rate > 0 && xkb_keymap_key_repeats(keymap, code);
		repeat_key = repeats ? code : 0;
		arm(repeat_fd, repeats ? (repeat_delay > 0 ? repeat_delay : 1) : 0,
			repeats ? 1000 / repeat_rate : 0);
	} else if (code == repeat_key) {
		repeat_key = 0;
		arm(repeat_fd, 0, 0);
	}
}

static void keyboard_modifiers(void *data, struct wl_keyboard *wl_keyboard, uint32_t serial,
		uint32_t depressed, uint32_t latched, uint32_t locked_mods, uint32_t group) {
	if (xkb_state == NULL) {
		return;
	}
	xkb_state_update_mask(xkb_state, depressed, latched, locked_mods, 0, 0, group);
}

static void keyboard_repeat_info(void *data, struct wl_keyboard *wl_keyboard,
		int32_t rate, int32_t delay) {
	repeat_rate = rate;
	repeat_delay = delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
	.keymap = keyboard_keymap,
	.enter = keyboard_enter,
	.leave = keyboard_leave,
	.key = keyboard_key,
	.modifiers = keyboard_modifiers,
	.repeat_info = keyboard_repeat_info,
};

/* --- The pointer ------------------------------------------------------------- */

static void pointer_enter(void *data, struct wl_pointer *wl_pointer, uint32_t serial,
		struct wl_surface *entered, wl_fixed_t x, wl_fixed_t y) {
	/* No cursor on the lock screen. */
	wl_pointer_set_cursor(wl_pointer, serial, NULL, 0, 0);
}

static void pointer_leave(void *data, struct wl_pointer *wl_pointer, uint32_t serial,
		struct wl_surface *left) {
}

static void pointer_motion(void *data, struct wl_pointer *wl_pointer, uint32_t time,
		wl_fixed_t x, wl_fixed_t y) {
}

static void pointer_button(void *data, struct wl_pointer *wl_pointer, uint32_t serial,
		uint32_t time, uint32_t button, uint32_t button_state) {
}

static void pointer_axis(void *data, struct wl_pointer *wl_pointer, uint32_t time,
		uint32_t axis, wl_fixed_t value) {
}

static const struct wl_pointer_listener pointer_listener = {
	.enter = pointer_enter,
	.leave = pointer_leave,
	.motion = pointer_motion,
	.button = pointer_button,
	.axis = pointer_axis,
};

/* --- The connection ---------------------------------------------------------- */

static void seat_capabilities(void *data, struct wl_seat *wl_seat, uint32_t capabilities) {
	if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) != 0 && keyboard == NULL) {
		keyboard = wl_seat_get_keyboard(wl_seat);
		wl_keyboard_add_listener(keyboard, &keyboard_listener, NULL);
	}
	if ((capabilities & WL_SEAT_CAPABILITY_POINTER) != 0 && pointer == NULL) {
		pointer = wl_seat_get_pointer(wl_seat);
		wl_pointer_add_listener(pointer, &pointer_listener, NULL);
	}
}

static void seat_name(void *data, struct wl_seat *wl_seat, const char *name) {
}

static const struct wl_seat_listener seat_listener = {
	.capabilities = seat_capabilities,
	.name = seat_name,
};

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
	if (strcmp(interface, wl_compositor_interface.name) == 0 && version >= 4) {
		compositor = wl_registry_bind(from, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(from, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, wl_seat_interface.name) == 0 && seat == NULL && version >= 4) {
		/* 4: the keyboard says how keys repeat. */
		seat = wl_registry_bind(from, name, &wl_seat_interface, 4);
		wl_seat_add_listener(seat, &seat_listener, NULL);
	} else if (strcmp(interface, ext_session_lock_manager_v1_interface.name) == 0) {
		lock_manager = wl_registry_bind(from, name,
			&ext_session_lock_manager_v1_interface, 1);
	} else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
		viewporter = wl_registry_bind(from, name, &wp_viewporter_interface, 1);
	} else if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0) {
		scale_manager = wl_registry_bind(from, name,
			&wp_fractional_scale_manager_v1_interface, 1);
	} else if (strcmp(interface, wl_output_interface.name) == 0) {
		struct screen *screen = calloc(1, sizeof(*screen));
		if (screen == NULL) {
			return;
		}
		screen->global = name;
		screen->scale = 120;
		screen->output = wl_registry_bind(from, name, &wl_output_interface, 1);
		wl_output_add_listener(screen->output, &output_listener, screen);
		screen->next = screens;
		screens = screen;
		/* Before the lock, this does nothing: main() gives every screen its
		 * surface once the lock exists. One that comes later gets it now. */
		screen_open(screen);
	}
}

static void registry_global_remove(void *data, struct wl_registry *from, uint32_t name) {
	struct screen **at = &screens;
	while (*at != NULL) {
		if ((*at)->global == name) {
			struct screen *screen = *at;
			*at = screen->next;
			screen_close(screen);
			free(screen);
			return;
		}
		at = &(*at)->next;
	}
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

/* --- Running ----------------------------------------------------------------- */

static int run(void) {
	while (running) {
		if (wl_display_flush(display) < 0 && errno != EAGAIN) {
			return 1;
		}
		struct pollfd fds[] = {
			{wl_display_get_fd(display), POLLIN, 0},
			{repeat_fd, POLLIN, 0},
			{auth_fd, POLLIN, 0},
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
		if (granted && locked && running) {
			password_accepted();
		}
		uint64_t fired;
		if ((fds[1].revents & POLLIN) != 0 &&
				read(repeat_fd, &fired, sizeof(fired)) == sizeof(fired)) {
			while (fired-- > 0 && running && repeat_key != 0) {
				key_from_code(repeat_key);
			}
		}
		/* A check that died without an answer closes the pipe: no POLLIN. */
		if (fds[2].revents != 0 && auth_fd >= 0) {
			auth_ready();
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

	whole_load();
	seen_load();
	animal_pick();
	xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	repeat_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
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
	if (compositor == NULL || shm == NULL || seat == NULL || lock_manager == NULL ||
			xkb == NULL || repeat_fd < 0) {
		fprintf(stderr, "%s: this compositor has no session lock\n",
			program_invocation_short_name);
		goto out;
	}
	/* The seat is bound in the roundtrip above; its capabilities, and with
	 * them the keyboard, may arrive a roundtrip later. The lock surfaces
	 * are given the keyboard as they are created, and the compositor sends
	 * the enter to a keyboard its side has made, so have the keyboard asked
	 * for, and the request processed, before asking for the lock. */
	for (int i = 0; i < 4 && keyboard == NULL; i++) {
		if (wl_display_roundtrip(display) < 0) {
			goto out;
		}
	}
	if (keyboard == NULL || wl_display_roundtrip(display) < 0) {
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
		kill(auth_pid, SIGKILL);
		while (waitpid(auth_pid, NULL, 0) < 0 && errno == EINTR) {
		}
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
			(struct wl_proxy *)keyboard, (struct wl_proxy *)pointer,
			(struct wl_proxy *)seat, (struct wl_proxy *)lock_manager,
			(struct wl_proxy *)compositor, (struct wl_proxy *)shm,
			(struct wl_proxy *)viewporter, (struct wl_proxy *)scale_manager,
			(struct wl_proxy *)registry,
		};
		for (size_t i = 0; i < LENGTH(proxies); i++) {
			if (proxies[i] != NULL) {
				wl_proxy_destroy(proxies[i]);
			}
		}
		wl_display_flush(display);
		wl_display_disconnect(display);
	}
	xkb_state_unref(xkb_state);
	xkb_keymap_unref(keymap);
	xkb_context_unref(xkb);
	if (repeat_fd >= 0) {
		close(repeat_fd);
	}
	return status == 0 && !refused ? 0 : 1;
}

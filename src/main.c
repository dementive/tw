#define _GNU_SOURCE /* close_range(), syscall() for pidfd_open */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wlr/backend.h>
#include <wlr/backend/multi.h>
#include <wlr/backend/session.h>
#include <wlr/backend/wayland.h>
#include <wlr/config.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xdg_foreign_registry.h>
#include <wlr/types/wlr_xdg_foreign_v1.h>
#include <wlr/types/wlr_xdg_foreign_v2.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/util/log.h>

#include "../apps/common/sysroot.h"
#include "tw.h"
#include "config.h"

int64_t now_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void child_reset(void) {
	/* The event loop blocks SIGINT/SIGTERM for its signalfd, and a blocked
	 * signal mask survives exec. */
	sigset_t set;
	sigemptyset(&set);
	sigprocmask(SIG_SETMASK, &set, NULL);
	/* So does a signal that is ignored, see main(). */
	signal(SIGPIPE, SIG_DFL);
	/* tw's own files are close-on-exec, but not necessarily those of the
	 * libraries it loads (a GPU driver's) or those tw was started with. A
	 * GPU device left open in a program would keep that GPU from being
	 * switched off for as long as the program runs. */
	close_range(3, ~0u, CLOSE_RANGE_CLOEXEC);
	/* Not the console tw may have been started from: a program that
	 * outlives tw would read the keys typed there next. */
	int null = open("/dev/null", O_RDONLY);
	if (null > STDIN_FILENO) {
		dup2(null, STDIN_FILENO);
		close(null);
	}
}

struct wl_event_source *child_watch(struct tw_server *server, pid_t pid,
		wl_event_loop_fd_func_t func, void *data) {
	/* The event source keeps a duplicate of the pidfd. */
	int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
	struct wl_event_source *source = pidfd < 0 ? NULL : wl_event_loop_add_fd(
		server->loop, pidfd, WL_EVENT_READABLE, func, data);
	if (pidfd >= 0) {
		close(pidfd);
	}
	if (source == NULL) {
		/* Its exit could not be learnt without blocking tw. */
		kill(pid, SIGKILL);
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
		}
	}
	return source;
}

void spawn_with(const char *cmd, const struct tw_env env[]) {
	pid_t pid = fork();
	if (pid < 0) {
		wlr_log_errno(WLR_ERROR, "fork failed");
		return;
	}
	if (pid == 0) {
		child_reset();
		setsid();
		/* Fork twice so the command is reparented to init: no zombies to
		 * reap, so no SIGCHLD handler and no wakeups when children exit. */
		pid_t command = fork();
		if (command == 0) {
			for (; env->name != NULL; env++) {
				char number[16];
				if (env->value == NULL) {
					snprintf(number, sizeof(number), "%d", env->fd);
					fcntl(env->fd, F_SETFD, 0);
				}
				setenv(env->name, env->value != NULL ? env->value : number, 1);
			}
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
			_exit(127);
		}
		_exit(command < 0 ? 1 : 0);
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
		wlr_log(WLR_ERROR, "not started (fork failed): %s", cmd);
	}
}

void spawn(const char *cmd) {
	spawn_with(cmd, &(const struct tw_env){0});
}

/* A file that can be run: a directory can be "executed" too. */
static bool executable(const char *path) {
	struct stat st;
	return access(path, X_OK) == 0 && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool program_find(const char *command, char *path, size_t size) {
	size_t length = strcspn(command, " \t");
	const char *dirs = getenv("PATH");
	if (length == 0 || length >= size) {
		return false;
	}
	if (memchr(command, '/', length) != NULL || dirs == NULL) {
		/* A path is used as it is. */
		memcpy(path, command, length);
		path[length] = '\0';
		return executable(path);
	}
	while (*dirs != '\0') {
		size_t dir_length = strcspn(dirs, ":");
		if (dir_length > 0 && dir_length + 1 + length < size) {
			snprintf(path, size, "%.*s/%.*s", (int)dir_length, dirs, (int)length, command);
			if (executable(path)) {
				return true;
			}
		}
		dirs += dir_length;
		if (*dirs == ':') {
			dirs++;
		}
	}
	return false;
}

bool program_installed(const char *command) {
	char path[PATH_MAX];
	return program_find(command, path, sizeof(path));
}

bool spawn_installed(const char *cmd) {
	if (cmd[0] == '\0') {
		return false;
	}
	if (!program_installed(cmd)) {
		wlr_log(WLR_INFO, "not installed: %s", cmd);
		return false;
	}
	spawn(cmd);
	return true;
}

static int handle_runner_exit(int fd, uint32_t mask, void *data) {
	struct tw_runner *runner = data;
	int status = 0;
	while (waitpid(runner->pid, &status, 0) < 0 && errno == EINTR) {
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		wlr_log(WLR_ERROR, "failed: %s", runner->commands[runner->ran]);
	}
	wl_event_source_remove(runner->exit);
	runner->exit = NULL;
	/* The state changed while it ran: what holds now is what is set last. */
	if (runner->state(runner->server) != runner->ran) {
		runner_run(runner);
	}
	return 0;
}

void runner_run(struct tw_runner *runner) {
	if (runner->exit != NULL) {
		return; /* handle_runner_exit() runs the next one */
	}
	int state = runner->state(runner->server);
	const char *cmd = runner->commands[state];
	if (cmd[0] == '\0') {
		return;
	}
	if (!program_installed(cmd)) {
		wlr_log(WLR_INFO, "not installed: %s", cmd);
		return;
	}
	pid_t pid = fork();
	if (pid < 0) {
		wlr_log_errno(WLR_ERROR, "fork failed");
		return;
	}
	if (pid == 0) {
		child_reset();
		setsid();
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	struct wl_event_source *source = child_watch(runner->server, pid,
		handle_runner_exit, runner);
	if (source == NULL) {
		/* It was stopped: the command runs unordered instead. */
		spawn(cmd);
		return;
	}
	runner->pid = pid;
	runner->exit = source;
	runner->ran = state;
}

void runner_finish(struct tw_runner *runner) {
	/* A command still running finishes on its own; init reaps it. */
	if (runner->exit != NULL) {
		wl_event_source_remove(runner->exit);
		runner->exit = NULL;
	}
}

void action_spawn(struct tw_server *server, const union tw_arg *arg) {
	agent_user_called(server);
	spawn(arg->s);
}

static int handle_level_exit(int fd, uint32_t mask, void *data) {
	struct tw_level *level = data;
	while (waitpid(level->pid, NULL, 0) < 0 && errno == EINTR) {
	}
	wl_event_source_remove(level->exit);
	level->exit = NULL;
	window_levels_changed(level->server);
	return 0;
}

void action_set_level(struct tw_server *server, const union tw_arg *arg) {
	struct tw_level *level = NULL;
	for (size_t i = 0; i < LENGTH(server->levels) && level == NULL; i++) {
		level = server->levels[i].exit == NULL ? &server->levels[i] : NULL;
	}
	/* Nobody to tell, or keys faster than their commands: there is no end to
	 * wait for, and one of those watched ends later. */
	if (wl_list_empty(&server->window_listers) || level == NULL) {
		spawn(arg->s);
		return;
	}
	pid_t pid = fork();
	if (pid < 0) {
		wlr_log_errno(WLR_ERROR, "fork failed");
		return;
	}
	if (pid == 0) {
		child_reset();
		setsid();
		execl("/bin/sh", "sh", "-c", arg->s, (char *)NULL);
		_exit(127);
	}
	struct wl_event_source *source = child_watch(server, pid, handle_level_exit, level);
	if (source == NULL) {
		spawn(arg->s); /* it was stopped: it runs unwatched instead */
		return;
	}
	*level = (struct tw_level){server, pid, source};
}

/* Stops watching those still running. */
static void levels_finish(struct tw_server *server) {
	/* What still runs finishes on its own; init reaps it. */
	for (size_t i = 0; i < LENGTH(server->levels); i++) {
		if (server->levels[i].exit != NULL) {
			wl_event_source_remove(server->levels[i].exit);
			server->levels[i].exit = NULL;
		}
	}
}

void action_quit(struct tw_server *server, const union tw_arg *arg) {
	wl_display_terminate(server->display);
}

static int handle_signal(int signo, void *data) {
	struct tw_server *server = data;
	wl_display_terminate(server->display);
	return 0;
}

/*
 * The seat went away under tw: libseat lost seatd or logind, and wlroots
 * destroyed the session, taking the GPUs and input devices with it. Nothing
 * can bring them back, so tw exits rather than sit there with a black
 * screen and no keyboard; the session script and the login manager then
 * see it end.
 */
static void handle_session_destroy(struct wl_listener *listener, void *data) {
	struct tw_server *server = wl_container_of(listener, server, session_destroy);
	wlr_log(WLR_ERROR, "the seat was lost (seatd or logind went away), exiting");
	/* wlroots asserts that nothing listens to the session once it is
	 * gone, so idle.c's listener goes here too; with session NULL,
	 * idle_finish() leaves it alone. */
	wl_list_remove(&server->session_destroy.link);
	wl_list_remove(&server->session_active.link);
	server->session = NULL;
	wl_display_terminate(server->display);
}

static void usage(FILE *out, const char *name, const struct tw_machine *machine) {
	fprintf(out, "Usage: %s [-h] [-d] [-i seconds] [-b seconds] [-l seconds] [-z seconds] [-x seconds]\n"
		"          [-m seconds] [-c seconds] [-a seconds] [-s startup-command]\n"
		"  -i  darken an OLED screen after this long without input (0: never;\n"
		"      default %d)\n"
		"  -b  turn the screen off after this long without input (0: never;\n"
		"      default %d)\n"
		"  -l  lock the session after this long without input (0: never;\n"
		"      default %d)\n"
		"  -z  send the machine to sleep after this long without input, once\n"
		"      nothing holds that off (0: never; default %d on this machine)\n"
		"  -x  stop the X11 server when no X11 program has been connected for\n"
		"      this long (0: never; default %d)\n"
		"  -m  wait this long for a monitor that went away before its windows go\n"
		"      to the focused one (0: at once; default %d)\n"
		"  -c  hide the pointer after this long without moving it (0: never;\n"
		"      default %d)\n"
		"  -a  how long a workspace takes to slide in and the overview to open\n"
		"      (0: no time; for the tests)\n"
		"  -d  log debug output\n"
		"  -s  run a shell command once the compositor is up\n"
		"  -h  show this help\n",
		name, dim_after_seconds, blank_after_seconds, lock_after_seconds, machine->sleep_after_seconds,
		x11_idle_seconds, monitor_wait_seconds, hide_cursor_after_seconds);
}

/*
 * The machines.h entry for the machine tw runs on, by the board name its
 * firmware gives (the tests point TW_SYS at a made-up machine): the entry of
 * that name, else the last, for every other machine.
 */
static const struct tw_machine *machine_pick(void) {
	char path[PATH_MAX], board[128] = "";
	snprintf(path, sizeof(path), "%s/class/dmi/id/board_name", sys_root());
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		ssize_t length = read(fd, board, sizeof(board) - 1);
		board[length > 0 ? length : 0] = '\0';
		board[strcspn(board, "\n")] = '\0';
		close(fd);
	}
	const struct tw_machine *machine = &machines[LENGTH(machines) - 1];
	for (size_t i = 0; i + 1 < LENGTH(machines); i++) {
		if (strcmp(machines[i].board, board) == 0) {
			machine = &machines[i];
			break;
		}
	}
	return machine;
}

/* A number of seconds given on the command line: digits and nothing else. */
static bool parse_seconds(const char *text, int *seconds) {
	char *end;
	errno = 0;
	long value = strtol(text, &end, 10);
	if (end == text || *end != '\0' || errno != 0 || value < 0 || value > INT_MAX) {
		return false;
	}
	*seconds = (int)value;
	return true;
}

/* A timeout in seconds as the milliseconds a timer takes. 0 stays 0, which
 * is never; a day is the most, so that the result fits. */
static int seconds_to_ms(int seconds) {
	return seconds <= 0 ? 0 : (seconds > 86400 ? 86400 : seconds) * 1000;
}

/* What programs see of tw's globals: each that is there only for some, or only
 * at times, is kept from the rest here. There is one such filter in a display. */
static bool global_shown(const struct wl_client *client, const struct wl_global *global,
		void *data) {
	const struct tw_server *server = data;
	return hdr_shows(server, global) && agent_shows(server, client, global);
}

static void backend_nested(struct wlr_backend *backend, void *data) {
	if (wlr_backend_is_wl(backend)) {
		*(bool *)data = true;
	}
}

int main(int argc, char *argv[]) {
	const char *startup_cmd = NULL;
	enum wlr_log_importance verbosity = WLR_ERROR;
	const struct tw_machine *machine = machine_pick();
	int dim_after = dim_after_seconds;
	int blank_after = blank_after_seconds;
	int lock_after = lock_after_seconds;
	int sleep_after = machine->sleep_after_seconds;
	int x11_idle = x11_idle_seconds;
	int monitor_wait = monitor_wait_seconds;
	int hide_cursor = hide_cursor_after_seconds;
	int motion = -1;

	int c;
	while ((c = getopt(argc, argv, "a:b:c:di:l:m:s:x:z:h")) != -1) {
		int *seconds = NULL;
		switch (c) {
		case 'i':
			seconds = &dim_after;
			break;
		case 'b':
			seconds = &blank_after;
			break;
		case 'l':
			seconds = &lock_after;
			break;
		case 'z':
			seconds = &sleep_after;
			break;
		case 'c':
			seconds = &hide_cursor;
			break;
		case 'a':
			seconds = &motion;
			break;
		case 'x':
			seconds = &x11_idle;
			break;
		case 'm':
			seconds = &monitor_wait;
			break;
		case 'd':
			verbosity = WLR_DEBUG;
			break;
		case 's':
			startup_cmd = optarg;
			break;
		case 'h':
			usage(stdout, argv[0], machine);
			return 0;
		default:
			usage(stderr, argv[0], machine);
			return 1;
		}
		if (seconds != NULL && !parse_seconds(optarg, seconds)) {
			fprintf(stderr, "%s: -%c takes a number of seconds, not '%s'\n", argv[0], c, optarg);
			return 1;
		}
	}
	if (optind < argc) {
		usage(stderr, argv[0], machine);
		return 1;
	}
	wlr_log_init(verbosity, NULL);
	wlr_log(WLR_DEBUG, "machine %s", machine->board != NULL ? machine->board : "other");

	struct tw_server server = {0};
	server.machine = machine;
	server.dim_after_ms = seconds_to_ms(dim_after);
	server.blank_after_ms = seconds_to_ms(blank_after);
	server.lock_after_ms = seconds_to_ms(lock_after);
	server.sleep_after_ms = seconds_to_ms(sleep_after);
	server.x11_idle_ms = seconds_to_ms(x11_idle);
	server.monitor_wait_ms = seconds_to_ms(monitor_wait);
	server.hide_cursor_ms = seconds_to_ms(hide_cursor);
	server.motion_ms = motion < 0 ? -1 : seconds_to_ms(motion);

	/* A program that pastes may close its end before tw has written all
	 * of a copy it keeps (clipboard.c), and writing to a closed pipe kills
	 * the writer unless this signal is ignored. */
	signal(SIGPIPE, SIG_IGN);

	int status = 1;
	server.display = wl_display_create();
	if (server.display == NULL) {
		wlr_log(WLR_ERROR, "failed to create the Wayland display");
		return 1;
	}
	server.loop = wl_display_get_event_loop(server.display);
	server.sigint = wl_event_loop_add_signal(server.loop, SIGINT, handle_signal, &server);
	server.sigterm = wl_event_loop_add_signal(server.loop, SIGTERM, handle_signal, &server);

	/* Picks DRM+libinput on a TTY, a window when nested, or whatever
	 * WLR_BACKENDS says (the tests use "headless"). */
	server.backend = wlr_backend_autocreate(server.loop, &server.session);
	if (server.backend == NULL) {
		wlr_log(WLR_ERROR, "failed to create the backend");
		goto teardown_base;
	}
	if (server.session != NULL) {
		server.session_destroy.notify = handle_session_destroy;
		wl_signal_add(&server.session->events.destroy, &server.session_destroy);
	}
	/* In a window inside another session the host compositor owns Super,
	 * so Mod is Alt there. Told from the backend, not from the environment,
	 * which a console login may have inherited a DISPLAY into. */
	bool nested = false;
	wlr_multi_for_each_backend(server.backend, backend_nested, &nested);
	server.mod = nested ? WLR_MODIFIER_ALT : WLR_MODIFIER_LOGO;
	server.renderer = wlr_renderer_autocreate(server.backend);
	if (server.renderer == NULL) {
		wlr_log(WLR_ERROR, "failed to create the renderer");
		goto teardown_base;
	}
	renderer_release_compiler(server.renderer);
	/* Shared-memory buffers always; GPU buffers when the renderer has a GPU.
	 * This is wlr_renderer_init_wl_display() spelled out, to keep the
	 * dmabuf global for the scene (see output_init()). */
	if (!wlr_renderer_init_wl_shm(server.renderer, server.display)) {
		wlr_log(WLR_ERROR, "failed to offer shared-memory buffers");
		goto teardown_base;
	}
	if (wlr_renderer_get_texture_formats(server.renderer, WLR_BUFFER_CAP_DMABUF) != NULL &&
			wlr_renderer_get_drm_fd(server.renderer) >= 0) {
		server.linux_dmabuf =
			wlr_linux_dmabuf_v1_create_with_renderer(server.display, 4, server.renderer);
	}
	/*
	 * Explicit sync: a client hands over, with each buffer, the point at
	 * which its GPU will have finished drawing it, rather than the kernel
	 * guessing (implicit sync). NVIDIA's driver depends on it; without it
	 * programs drawing there flicker or stutter. Only where the GPU that
	 * draws and every GPU that shows can wait on such points.
	 */
	int drm_fd = wlr_renderer_get_drm_fd(server.renderer);
	if (drm_fd >= 0 && server.renderer->features.timeline && server.backend->features.timeline &&
			wlr_linux_drm_syncobj_manager_v1_create(server.display, 1, drm_fd) != NULL) {
		wlr_log(WLR_DEBUG, "explicit sync: offered");
	} else {
		wlr_log(WLR_DEBUG, "explicit sync: not offered, a GPU cannot do it");
	}
	server.allocator = wlr_allocator_autocreate(server.backend, server.renderer);
	if (server.allocator == NULL) {
		wlr_log(WLR_ERROR, "failed to create the allocator");
		goto teardown_base;
	}

	wl_display_set_global_filter(server.display, global_shown, &server);

	/*
	 * Globals wlroots implements entirely on its own. Each one is a few
	 * hundred bytes and does nothing until a client uses it.
	 */
	server.compositor = wlr_compositor_create(server.display, 6, server.renderer);
	wlr_subcompositor_create(server.display);
	wlr_data_device_manager_create(server.display);
	wlr_viewporter_create(server.display);
	wlr_fractional_scale_manager_v1_create(server.display, 1);
	wlr_single_pixel_buffer_manager_v1_create(server.display);
	wlr_presentation_create(server.display, server.backend, 2);
	/* Screenshots and screen recording (grim, wf-recorder, portals); window
	 * capture is window.c's. */
	server.screencopy = wlr_screencopy_manager_v1_create(server.display);
	server.image_copy_capture = wlr_ext_image_copy_capture_manager_v1_create(server.display, 1);
	wlr_ext_output_image_capture_source_manager_v1_create(server.display, 1);
	/* A window of one program named as the parent of another program's: the
	 * portal's file dialog says whose it is, and floats over it as that
	 * program's own dialog would (wants_float()). Toolkits use either
	 * version. */
	struct wlr_xdg_foreign_registry *foreign = wlr_xdg_foreign_registry_create(server.display);
	if (foreign != NULL) {
		wlr_xdg_foreign_v1_create(server.display, foreign);
		wlr_xdg_foreign_v2_create(server.display, foreign);
	}
	/* Clipboard tools and managers (wl-copy, cliphist). */
	wlr_data_control_manager_v1_create(server.display);
	wlr_ext_data_control_manager_v1_create(server.display, 1);

	output_init(&server);
	hdr_init();
	/* Logical output geometry, which screenshot tools and some toolkits use. */
	wlr_xdg_output_manager_v1_create(server.display, server.output_layout);
	layer_init(&server);
	window_init(&server);
	strip_init(&server);
	input_init(&server);
	clipboard_init(&server);
	idle_init(&server);
	graphics_init(&server);
	lock_init(&server);
	power_init(&server);

	/* From here on listeners are attached, so every exit goes through the
	 * full teardown below. */
	const char *socket = wl_display_add_socket_auto(server.display);
	if (socket == NULL) {
		wlr_log(WLR_ERROR, "failed to open a Wayland socket (is XDG_RUNTIME_DIR set?)");
		goto teardown;
	}
	if (!wlr_backend_start(server.backend)) {
		wlr_log(WLR_ERROR, "failed to start the backend");
		goto teardown;
	}

	setenv("WAYLAND_DISPLAY", socket, true);
	x11_init(&server);
	/* The outputs came up as the backend started: now what the monitors
	 * tool saved for them can be put back. */
	server.started = true;
	outputs_restore(&server);
	if (startup_cmd != NULL) {
		spawn(startup_cmd);
	}
	for (size_t i = 0; autostart[i] != NULL; i++) {
		spawn_installed(autostart[i]);
	}

	wlr_log(WLR_INFO, "running on WAYLAND_DISPLAY=%s", socket);
	struct wlr_session *session = server.session;
	wl_display_run(server.display);
	/* A failure if what stopped it was losing the seat. */
	status = session != NULL && server.session == NULL;

teardown:
	/* wlroots asserts that every listener was removed before the object it
	 * listens on is destroyed, so the order here matters. */
	wl_display_destroy_clients(server.display);
	levels_finish(&server);
	x11_finish(&server);
	power_finish(&server);
	lock_finish(&server);
	idle_finish(&server);
	graphics_finish(&server);
	clipboard_finish(&server);
	input_finish(&server);
	window_finish(&server);
	layer_finish(&server);
	strip_finish(&server);
	hdr_finish(&server);
	output_finish(&server);
	wlr_scene_node_destroy(&server.scene->tree.node);

teardown_base:
	/* What exists before any listener does. A start that failed early has
	 * only some of it; wlroots takes NULL for all but the event sources. */
	if (server.sigint != NULL) {
		wl_event_source_remove(server.sigint);
	}
	if (server.sigterm != NULL) {
		wl_event_source_remove(server.sigterm);
	}
	wlr_allocator_destroy(server.allocator);
	wlr_renderer_destroy(server.renderer);
	wlr_backend_destroy(server.backend);
	/* The session itself goes with the display's event loop, and wlroots
	 * asserts that nothing listens to it by then. */
	if (server.session != NULL) {
		wl_list_remove(&server.session_destroy.link);
	}
	wl_display_destroy(server.display);
	return status;
}

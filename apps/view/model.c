/*
 * 3D meshes. The file is read in a child of the viewer (mesh.c), which hands
 * the triangles over in shared memory; the viewer draws them itself with a
 * software rasterizer (raster.c): no graphics chip, no library, and nothing
 * running while the model is still. While it is turned or moved it is drawn
 * quickly (every few triangles if there are very many, no smoothing); a
 * moment after it stops it is drawn again at twice the size and brought down.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/close_range.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/format.h"
#include "../common/path.h"
#include "../common/ui.h"
#include "config.h"
#include "core.h"
#include "mesh.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

struct reply {
	int32_t ok;
	uint64_t triangles, points;
	float lower[3], upper[3];
	int32_t up, has_colours, truncated;
	double volume, area;
	char format[24];
	char error[160];
};

enum state {
	MODEL_LOADING,
	MODEL_READY,
	MODEL_FAILED,
};

struct model {
	char *path;
	enum state state;
	pid_t pid;
	int socket;
	char error[160];
	struct meshdata mesh;      /* its arrays are in `map` */
	void *map;
	size_t map_size;
	struct camera camera;
	struct view_options options;
	bool smooth;               /* the picture on screen was drawn the slow way */
	bool dragging, panning;
	int drag_x, drag_y;
};

static struct model *shown;

static int score(const char *path, const char *mime, const unsigned char *head, size_t head_length) {
	(void)mime;
	(void)head;
	(void)head_length;
	return mesh_supported(path) ? 100 : 0;
}

/* --- The child --------------------------------------------------------------------------------------- */

static void child_run(const char *path, int socket) {
	struct meshdata mesh;
	struct reply reply = {0};
	char error[160];
	int fd = -1;
	if (!mesh_load(path, &mesh, error, sizeof(error))) {
		snprintf(reply.error, sizeof(reply.error), "%s", error);
	} else {
		size_t corners = mesh.triangles > 0 ? mesh.triangles * 3 : mesh.points;
		fd = memfd_create("tw-view-mesh", MFD_CLOEXEC);
		bool ok = fd >= 0 && write(fd, mesh.positions, corners * 12) == (ssize_t)(corners * 12);
		if (ok && mesh.triangles > 0) {
			ok = write(fd, mesh.normals, corners * 12) == (ssize_t)(corners * 12);
		}
		if (ok && mesh.colours != NULL) {
			ok = write(fd, mesh.colours, corners * 4) == (ssize_t)(corners * 4);
		}
		if (!ok) {
			snprintf(reply.error, sizeof(reply.error), "Could not hand the model over");
		} else {
			reply.ok = 1;
			reply.triangles = mesh.triangles;
			reply.points = mesh.points;
			memcpy(reply.lower, mesh.lower, sizeof(reply.lower));
			memcpy(reply.upper, mesh.upper, sizeof(reply.upper));
			reply.up = mesh.up;
			reply.has_colours = mesh.colours != NULL;
			reply.truncated = mesh.truncated;
			reply.volume = mesh.volume;
			reply.area = mesh.area;
			snprintf(reply.format, sizeof(reply.format), "%s", mesh.format);
		}
	}
	struct iovec iov = {&reply, sizeof(reply)};
	char control[CMSG_SPACE(sizeof(int))] = {0};
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1};
	if (reply.ok && fd >= 0) {
		header.msg_control = control;
		header.msg_controllen = sizeof(control);
		struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cmsg), &fd, sizeof(int));
	}
	if (sendmsg(socket, &header, MSG_NOSIGNAL) < 0) {
		_exit(1);
	}
	_exit(0);
}

static void ready(void) {
	struct model *m = shown;
	if (m == NULL || m->state != MODEL_LOADING) {
		return;
	}
	struct reply reply;
	char control[CMSG_SPACE(sizeof(int))];
	struct iovec iov = {&reply, sizeof(reply)};
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof(control)};
	ssize_t got = recvmsg(m->socket, &header, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
		return;
	}
	int fd = -1;
	for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header); cmsg != NULL; cmsg = CMSG_NXTHDR(&header, cmsg)) {
		if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
			memcpy(&fd, CMSG_DATA(cmsg), sizeof(int));
		}
	}
	core_watch(m->socket, NULL);
	close(m->socket);
	waitpid(m->pid, NULL, 0);
	m->socket = -1;
	m->pid = 0;
	m->state = MODEL_FAILED;
	if (got != (ssize_t)sizeof(reply)) {
		snprintf(m->error, sizeof(m->error), "The reader ended without a model (it may have crashed on this file)");
	} else if (!reply.ok) {
		reply.error[sizeof(reply.error) - 1] = '\0';
		snprintf(m->error, sizeof(m->error), "%s", reply.error);
	} else if (fd >= 0) {
		size_t corners = reply.triangles > 0 ? (size_t)reply.triangles * 3 : (size_t)reply.points;
		size_t bytes = corners * 12 + (reply.triangles > 0 ? corners * 12 : 0) + (reply.has_colours ? corners * 4 : 0);
		void *map = corners > 0 && corners <= (size_t)mesh_triangles_max * 3 ? mmap(NULL, bytes, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
		if (map != MAP_FAILED) {
			m->map = map;
			m->map_size = bytes;
			m->mesh = (struct meshdata){.triangles = (size_t)reply.triangles, .points = (size_t)reply.points,
				.positions = map, .up = reply.up, .volume = reply.volume, .area = reply.area, .truncated = reply.truncated != 0};
			size_t at = corners * 12;
			if (reply.triangles > 0) {
				m->mesh.normals = (float *)((char *)map + at);
				at += corners * 12;
			}
			if (reply.has_colours) {
				m->mesh.colours = (uint32_t *)((char *)map + at);
			}
			memcpy(m->mesh.lower, reply.lower, sizeof(reply.lower));
			memcpy(m->mesh.upper, reply.upper, sizeof(reply.upper));
			reply.format[sizeof(reply.format) - 1] = '\0';
			snprintf(m->mesh.format, sizeof(m->mesh.format), "%s", reply.format);
			camera_front(&m->camera, &m->mesh);
			m->state = MODEL_READY;
			core_say("model %s %zu triangles %s", path_base(m->path), m->mesh.triangles, m->mesh.format);
		} else {
			snprintf(m->error, sizeof(m->error), "Could not map the model");
		}
	}
	if (fd >= 0) {
		close(fd);
	}
	if (m->state == MODEL_FAILED) {
		core_say("model %s failed", path_base(m->path));
	}
	m->smooth = false;
	core_redraw();
}

/* --- Opening ------------------------------------------------------------------------------------------- */

static void *model_open(const char *path, char *error, size_t error_length) {
	struct model *m = calloc(1, sizeof(*m));
	if (m == NULL) {
		return NULL;
	}
	m->path = strdup(path);
	m->options = (struct view_options){.wire = false, .cull = false, .axes = true, .background = colour_background,
		.surface = model_surface};
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) != 0) {
		snprintf(error, error_length, "Cannot start reading it");
		free(m->path);
		free(m);
		return NULL;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(pair[0]);
		close(pair[1]);
		snprintf(error, error_length, "Cannot start reading it");
		free(m->path);
		free(m);
		return NULL;
	}
	if (pid == 0) {
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		dup2(pair[1], 3);
		syscall(SYS_close_range, 4, ~0u, 0);
		child_run(path, 3);
	}
	close(pair[1]);
	m->pid = pid;
	m->socket = pair[0];
	m->state = MODEL_LOADING;
	shown = m;
	core_watch(m->socket, ready);
	return m;
}

static void model_close(void *state) {
	struct model *m = state;
	if (m->state == MODEL_LOADING) {
		kill(m->pid, SIGKILL);
		waitpid(m->pid, NULL, 0);
		core_watch(m->socket, NULL);
		close(m->socket);
	}
	if (m->map != NULL) {
		munmap(m->map, m->map_size);
	}
	if (shown == m) {
		shown = NULL;
	}
	core_timer(0);
	mesh_render_release();
	free(m->path);
	free(m);
}

/* --- Drawing ------------------------------------------------------------------------------------------------ */

static void model_draw(void *state, int width, int height) {
	struct model *m = state;
	struct picture *canvas = ui_canvas();
	int area_h = ui_px(height - status_height);
	ui_font(font_size);
	if (m->state != MODEL_READY) {
		ui_font(font_size + 2);
		ui_text(padding * 2, padding * 2, path_base(m->path), width - 4 * padding, colour_text);
		ui_font(font_size);
		ui_text(padding * 2, padding * 2 + ui_line_height() * 2, m->state == MODEL_LOADING ? "Reading the model\xe2\x80\xa6" : m->error,
			width - 4 * padding, colour_dim);
		core_draw_status(m->state == MODEL_LOADING ? "Reading" : "Cannot show it");
		return;
	}
	/* The first picture, and each one after the person has stopped, is the careful one. */
	bool careful = !m->dragging;
	size_t total = m->mesh.triangles > 0 ? m->mesh.triangles : m->mesh.points;
	size_t step = careful ? 1 : MAX(1, total / model_moving_triangles);
	uint32_t *pixels = canvas->pixels;
	if (canvas->width == ui_width_px() && area_h <= canvas->height) {
		if (careful && total <= model_smooth_triangles) {
			mesh_render_smooth(&m->mesh, &m->camera, &m->options, pixels, canvas->width, area_h);
		} else {
			mesh_render(&m->mesh, &m->camera, &m->options, pixels, canvas->width, area_h, step);
		}
	}
	m->smooth = careful;
	char status[300], size[3][24];
	for (int k = 0; k < 3; k++) {
		snprintf(size[k], sizeof(size[k]), "%g", (double)(m->mesh.upper[k] - m->mesh.lower[k]));
	}
	snprintf(status, sizeof(status), "%s   %zu %s   %s \xc3\x97 %s \xc3\x97 %s%s%s%s", path_base(m->path), total,
		m->mesh.triangles > 0 ? "triangles" : "points", size[0], size[1], size[2],
		m->options.wire ? "   wire" : "", m->camera.orthographic ? "   orthographic" : "", m->mesh.truncated ? "   (cut off)" : "");
	core_draw_status(status);
}

/* --- Input ------------------------------------------------------------------------------------------------------ */

/* A change the person made: drawn quickly now, carefully a moment after they stop. */
static void changed(struct model *m) {
	m->smooth = false;
	core_timer(model_settle_ms);
	core_redraw();
}

static void model_timer(void *state) {
	struct model *m = state;
	m->dragging = false;
	core_redraw();
}

static void view_set(struct model *m, float yaw, float pitch) {
	camera_front(&m->camera, &m->mesh);
	m->camera.yaw = yaw;
	m->camera.pitch = pitch;
}

static bool model_key(void *state, xkb_keysym_t sym, const char *text, unsigned mods) {
	struct model *m = state;
	(void)text;
	if (m->state != MODEL_READY) {
		return false;
	}
	const float pi = 3.14159265f;
	if ((mods & WIN_SHIFT) != 0 && (sym == XKB_KEY_Left || sym == XKB_KEY_Right || sym == XKB_KEY_Up || sym == XKB_KEY_Down)) {
		m->camera.yaw += sym == XKB_KEY_Left ? -pi / 12 : sym == XKB_KEY_Right ? pi / 12 : 0;
		m->camera.pitch = MIN(MAX(m->camera.pitch + (sym == XKB_KEY_Up ? -pi / 12 : sym == XKB_KEY_Down ? pi / 12 : 0), -1.55f), 1.55f);
		changed(m);
		return true;
	}
	if ((mods & ~(unsigned)WIN_SHIFT) != 0) {
		return false;
	}
	switch (sym) {
	case XKB_KEY_f:
	case XKB_KEY_0:
		camera_front(&m->camera, &m->mesh);
		break;
	case XKB_KEY_1: view_set(m, 0, 0); break;                    /* front */
	case XKB_KEY_2: view_set(m, pi, 0); break;                   /* back */
	case XKB_KEY_3: view_set(m, -pi / 2, 0); break;              /* right */
	case XKB_KEY_4: view_set(m, pi / 2, 0); break;               /* left */
	case XKB_KEY_5: view_set(m, 0, pi / 2 - 0.01f); break;       /* top */
	case XKB_KEY_6: view_set(m, 0, -pi / 2 + 0.01f); break;      /* bottom */
	case XKB_KEY_7: view_set(m, -pi / 4, 0.6f); break;           /* from a corner */
	case XKB_KEY_w:
		m->options.wire = !m->options.wire;
		break;
	case XKB_KEY_b:
		m->options.cull = !m->options.cull;
		break;
	case XKB_KEY_o:
		m->camera.orthographic = !m->camera.orthographic;
		break;
	case XKB_KEY_a:
		m->options.axes = !m->options.axes;
		break;
	case XKB_KEY_u:
		m->mesh.up = m->mesh.up == 2 ? 1 : 2; /* the file's up axis was not the one it was made with */
		break;
	case XKB_KEY_equal:
	case XKB_KEY_plus:
	case XKB_KEY_KP_Add:
		m->camera.zoom = MIN(m->camera.zoom * 1.25f, 200);
		break;
	case XKB_KEY_minus:
	case XKB_KEY_KP_Subtract:
		m->camera.zoom = MAX(m->camera.zoom / 1.25f, 0.02f);
		break;
	default:
		return false;
	}
	changed(m);
	return true;
}

static bool model_button(void *state, int x, int y, unsigned button, bool pressed, unsigned mods) {
	struct model *m = state;
	if (m->state != MODEL_READY) {
		return false;
	}
	if (!pressed) {
		if (m->dragging) {
			m->dragging = false;
			core_timer(model_settle_ms);
			core_redraw();
		}
		return true;
	}
	/* Left turns, the right and middle buttons (or Shift) move it. */
	if (button == 0x110 || button == 0x111 || button == 0x112) {
		m->dragging = true;
		m->panning = button != 0x110 || (mods & WIN_SHIFT) != 0;
		m->drag_x = x;
		m->drag_y = y;
		core_timer(0);
		return true;
	}
	return false;
}

static void model_motion(void *state, int x, int y, unsigned mods) {
	struct model *m = state;
	(void)mods;
	if (!m->dragging || m->state != MODEL_READY) {
		return;
	}
	int dx = x - m->drag_x, dy = y - m->drag_y;
	m->drag_x = x;
	m->drag_y = y;
	if (m->panning) {
		m->camera.pan_x += (float)dx / (float)MAX(core_width(), 1);
		m->camera.pan_y -= (float)dy / (float)MAX(core_height(), 1);
	} else {
		m->camera.yaw += (float)dx * 0.008f;
		m->camera.pitch = MIN(MAX(m->camera.pitch + (float)dy * 0.008f, -1.55f), 1.55f);
	}
	core_redraw();
}

static bool model_scroll(void *state, int x, int y, int delta, bool wheel, unsigned mods) {
	struct model *m = state;
	(void)x;
	(void)y;
	(void)mods;
	if (m->state != MODEL_READY) {
		return false;
	}
	m->camera.zoom = MIN(MAX(m->camera.zoom * (float)pow(wheel ? 1.15 : 1.01, -delta), 0.02f), 200);
	changed(m);
	return true;
}

static void model_info(void *state, struct infobuf *out) {
	struct model *m = state;
	if (m->state != MODEL_READY) {
		return;
	}
	info_add(out, "Format", "%s", m->mesh.format);
	if (m->mesh.triangles > 0) {
		info_add(out, "Triangles", "%zu%s", m->mesh.triangles, m->mesh.truncated ? " (the file has more)" : "");
	} else {
		info_add(out, "Points", "%zu", m->mesh.points);
	}
	info_add(out, "Size", "%g \xc3\x97 %g \xc3\x97 %g", (double)(m->mesh.upper[0] - m->mesh.lower[0]),
		(double)(m->mesh.upper[1] - m->mesh.lower[1]), (double)(m->mesh.upper[2] - m->mesh.lower[2]));
	if (m->mesh.triangles > 0) {
		info_add(out, "Surface area", "%g", m->mesh.area);
		if (m->mesh.volume > 0) {
			info_add(out, "Volume", "%g (if the surface is closed)", m->mesh.volume);
		}
	}
	info_add(out, "Colours", "%s", m->mesh.colours != NULL ? "in the file" : "none: one colour");
	info_add(out, "Up axis", "%s", m->mesh.up == 2 ? "Z" : "Y");
}

const struct renderer renderer_model = {
	.name = "model",
	.score = score,
	.open = model_open,
	.close = model_close,
	.draw = model_draw,
	.key = model_key,
	.button = model_button,
	.motion = model_motion,
	.scroll = model_scroll,
	.timer = model_timer,
	.info = model_info,
};

#include <drm_fourcc.h>
#include <libdisplay-info/info.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <wlr/backend.h>
#include <wlr/render/color.h>
#include <wlr/render/gles2.h>
#include <wlr/render/vulkan.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_color_management_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>

#include "tw.h"
#include "config.h"

/*
 * HDR (HDR10: BT.2020 colours, the PQ curve, ten bits), for each monitor by
 * itself and off until it is asked for: by its rule in machines.h or
 * action_hdr(). Only wlroots' Vulkan renderer can turn one curve and one set
 * of colours into another, so while a monitor shows HDR everything is drawn
 * by that one, and by the GLES2 one otherwise: with HDR off nothing of Vulkan
 * is even loaded. The change happens in the middle of a session
 * (renderer_change() in output.c), which textures_carry() makes safe for the
 * windows. What programs need to draw HDR themselves (color-management-v1) is
 * offered only while a monitor shows it.
 */

/* --- What a monitor can show ------------------------------------------------- */

static bool output_takes_hdr(const struct wlr_output *output) {
	return (output->supported_primaries & WLR_COLOR_NAMED_PRIMARIES_BT2020) &&
		(output->supported_transfer_functions & WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ);
}

/* How bright the monitor says it gets, in cd/m²: a small part of it, and all
 * of it at once. wlroots reads its EDID but does not hand that on, so it is
 * read again, from /sys. Left at 0 where the monitor does not say. */
static void read_luminance(const struct wlr_output *output, double *peak, double *average) {
	const char *sys = getenv("TW_SYS");
	struct stat card;
	int drm_fd = wlr_backend_get_drm_fd(output->backend);
	unsigned number = drm_fd >= 0 && fstat(drm_fd, &card) == 0 ? minor(card.st_rdev) : 0;
	char path[256];
	snprintf(path, sizeof(path), "%s/class/drm/card%u-%s/edid", sys != NULL ? sys : "/sys",
		number, output->name);
	FILE *file = fopen(path, "re");
	if (file == NULL) {
		return;
	}
	char edid[32 * 1024];
	size_t size = fread(edid, 1, sizeof(edid), file);
	fclose(file);
	struct di_info *info = size > 0 ? di_info_parse_edid(edid, size) : NULL;
	if (info == NULL) {
		return;
	}
	const struct di_hdr_static_metadata *said = di_info_get_hdr_static_metadata(info);
	*peak = said->desired_content_max_luminance;
	*average = said->desired_content_max_frame_avg_luminance;
	di_info_destroy(info);
}

/* What the monitor is told of the picture, and programs of the monitor: that
 * it was made for exactly what this monitor can show, so that it does not dim
 * the picture to fit a brighter one in, and a program that asks fits its own
 * picture to the monitor. */
static struct wlr_output_image_description hdr_description(const struct wlr_output *output) {
	struct wlr_output_image_description description = {
		.primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
		.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
	};
	double peak = 0, average = 0;
	read_luminance(output, &peak, &average);
	if (output->default_primaries != NULL) {
		description.mastering_display_primaries = *output->default_primaries;
	}
	description.mastering_luminance.max = peak;
	description.max_cll = peak;
	description.max_fall = average < peak ? average : peak;
	return description;
}

/* --- The pictures of the windows ----------------------------------------------- */

static bool texture_has_alpha(struct wlr_texture *texture) {
	if (wlr_texture_is_gles2(texture)) {
		struct wlr_gles2_texture_attribs attribs;
		wlr_gles2_texture_get_attribs(texture, &attribs);
		return attribs.has_alpha;
	}
	return !wlr_texture_is_vk(texture) || wlr_vk_texture_has_alpha(texture);
}

/* The same picture as a texture of another renderer, by way of memory. */
static struct wlr_texture *texture_copy(struct wlr_texture *old, struct wlr_renderer *renderer) {
	static const uint32_t formats[][2] = {
		{DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888},
		{DRM_FORMAT_ABGR8888, DRM_FORMAT_XBGR8888},
	};
	uint32_t stride = old->width * 4;
	void *pixels = calloc(old->height, stride);
	struct wlr_texture *copy = NULL;
	for (size_t i = 0; pixels != NULL && copy == NULL && i < 2; i++) {
		if (wlr_texture_read_pixels(old, &(struct wlr_texture_read_pixels_options){
				.data = pixels, .format = formats[i][0], .stride = stride})) {
			/* Without an alpha of its own, what was read for it is noise. */
			copy = wlr_texture_from_pixels(renderer, formats[i][texture_has_alpha(old) ? 0 : 1],
				stride, old->width, old->height, pixels);
		}
	}
	free(pixels);
	return copy;
}

static bool buffer_carry(struct wlr_client_buffer *buffer, struct wlr_renderer *renderer) {
	if (buffer->texture == NULL) {
		return false;
	}
	if (buffer->texture->renderer == renderer) {
		return true;
	}
	/* What a program drew with the GPU is still there to be taken again. What
	 * it drew in memory may be its own again by now, for the next picture. */
	struct wlr_dmabuf_attributes dmabuf;
	struct wlr_texture *texture = NULL;
	if (buffer->source != NULL && wlr_buffer_get_dmabuf(buffer->source, &dmabuf)) {
		texture = wlr_texture_from_buffer(renderer, buffer->source);
	}
	if (texture == NULL) {
		texture = texture_copy(buffer->texture, renderer);
	}
	if (texture == NULL) {
		return false;
	}
	/* wlroots has no call for this: the buffer forgets its texture as the
	 * renderer it listens to goes, which is the new one from here on. */
	struct wl_listener *renderer_destroy = &buffer->WLR_PRIVATE.renderer_destroy;
	wl_list_remove(&renderer_destroy->link);
	wl_signal_add(&renderer->events.destroy, renderer_destroy);
	wlr_texture_destroy(buffer->texture);
	buffer->texture = texture;
	return true;
}

static bool node_carry(struct wlr_scene_node *node, struct wlr_renderer *renderer) {
	bool all = true;
	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_node *child;
		wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
			all = node_carry(child, renderer) && all;
		}
	} else if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_buffer *buffer = wlr_scene_buffer_from_node(node)->buffer;
		struct wlr_client_buffer *client = buffer != NULL ? wlr_client_buffer_get(buffer) : NULL;
		all = client == NULL || buffer_carry(client, renderer);
	}
	return all;
}

bool textures_carry(struct tw_server *server, struct wlr_renderer *renderer) {
	bool all = node_carry(&server->scene->tree.node, renderer);
	if (server->cursor_surface != NULL && server->cursor_surface->buffer != NULL) {
		buffer_carry(server->cursor_surface->buffer, renderer);
	}
	return all;
}

/* --- Turning it on and off ------------------------------------------------------ */

/* A program starting now sees color-management-v1 only while there is a use
 * for it: without the renderer that understands them, colours a program names
 * would be shown as if it had not. */
static bool global_shown(const struct wl_client *client, const struct wl_global *global,
		void *data) {
	const struct tw_server *server = data;
	return server->hdr || server->color_manager == NULL ||
		global != server->color_manager->global;
}

static struct wlr_color_manager_v1 *color_manager_new(struct tw_server *server) {
	static const enum wp_color_manager_v1_render_intent intent =
		WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL;
	struct wlr_color_manager_v1_options options = {
		.features = {.parametric = true, .set_mastering_display_primaries = true},
		.render_intents = &intent,
		.render_intents_len = 1,
	};
	enum wp_color_manager_v1_transfer_function *curves =
		wlr_color_manager_v1_transfer_function_list_from_renderer(server->renderer,
			&options.transfer_functions_len);
	enum wp_color_manager_v1_primaries *primaries =
		wlr_color_manager_v1_primaries_list_from_renderer(server->renderer,
			&options.primaries_len);
	options.transfer_functions = curves;
	options.primaries = primaries;
	struct wlr_color_manager_v1 *manager = NULL;
	if (curves != NULL && primaries != NULL) {
		manager = wlr_color_manager_v1_create(server->display, 2, &options);
	}
	free(curves);
	free(primaries);
	return manager;
}

/* The Vulkan renderer, and with it what programs name their colours through.
 * That is made while still hidden: the programs already running are not told,
 * the first time as little as later. */
static bool hdr_start(struct tw_server *server) {
	if (!renderer_change(server, true)) {
		return false;
	}
	if (server->color_manager == NULL) {
		server->color_manager = color_manager_new(server);
		if (server->color_manager == NULL) {
			wlr_log(WLR_ERROR, "no HDR: out of memory");
			renderer_change(server, false);
			return false;
		}
		wlr_scene_set_color_manager_v1(server->scene, server->color_manager);
	}
	server->hdr = true;
	return true;
}

/* Tells every program with a window on a monitor that changed. */
static void node_prefer(struct wlr_scene_node *node) {
	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_node *child;
		wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
			node_prefer(child);
		}
	} else if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_surface *surface =
			wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
		if (surface != NULL) {
			wlr_scene_surface_update_preferred_image_description(surface);
		}
	}
}

/* Commits HDR or its end with a frame drawn for it, so that the screen never
 * shows a picture made for the other. Ten bits or not at all: the PQ curve in
 * eight shows as bands. Red in the low bits first: of the two orders it is the
 * one GLES2 knows too, so that wl_shm offers a program a buffer to copy the
 * screen into. */
static bool output_switch(struct tw_output *output, bool on) {
	static const uint32_t deep[] = {DRM_FORMAT_XBGR2101010, DRM_FORMAT_XRGB2101010};
	static const uint32_t plain[] = {DRM_FORMAT_XRGB8888, DRM_FORMAT_XBGR8888};
	struct wlr_output *wlr_output = output->wlr_output;
	struct wlr_scene_output *scene_output =
		wlr_scene_get_scene_output(output->server->scene, wlr_output);
	struct wlr_output_image_description description = {0};
	if (on) {
		description = hdr_description(wlr_output);
	}
	windows_colors(output->server, wlr_output->name); /* a recording ends here */
	bool done = false;
	for (size_t i = 0; i < 2 && !done; i++) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		/* May blank the screen for a moment, as a change of mode does. */
		state.allow_reconfiguration = true;
		wlr_output_state_set_render_format(&state, on ? deep[i] : plain[i]);
		done = wlr_output_state_set_image_description(&state, on ? &description : NULL) &&
			(scene_output == NULL || wlr_scene_output_build_state(scene_output, &state, NULL)) &&
			wlr_output_commit_state(wlr_output, &state);
		wlr_output_state_finish(&state);
	}
	if (done && on) {
		wlr_log(WLR_INFO, "output %s: HDR on, up to %.0f cd/m2, white at %.0f",
			wlr_output->name, description.max_cll, wlr_color_pq_reference);
	} else if (done) {
		wlr_log(WLR_INFO, "output %s: HDR off", wlr_output->name);
	} else {
		wlr_log(WLR_ERROR, "output %s: HDR could not be turned %s", wlr_output->name,
			on ? "on" : "off");
	}
	return done;
}

static bool output_wants(const struct tw_output *output) {
	return output->hdr && output_in_use(output);
}

static bool wanted(const struct tw_server *server) {
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (output_wants(output)) {
			return true;
		}
	}
	return false;
}

/*
 * Brings the renderer and every monitor to what is asked for, in the order
 * that never has a monitor in HDR drawn by the renderer that cannot: the
 * Vulkan one comes before the first and goes after the last. A monitor that is
 * off takes nothing; output_set_power() has this run again as it comes on.
 */
static void hdr_update(void *data) {
	struct tw_server *server = data;
	server->hdr_due = NULL;
	struct tw_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (output->hdr && !output_takes_hdr(output->wlr_output)) {
			wlr_log(WLR_INFO, "output %s: takes no HDR", output->wlr_output->name);
			output->hdr = false;
		}
	}
	if (wanted(server) && !server->hdr && !hdr_start(server)) {
		wl_list_for_each(output, &server->outputs, link) {
			output->hdr = false;
		}
	}
	wl_list_for_each(output, &server->outputs, link) {
		bool on = output->wlr_output->image_description != NULL;
		if (output->wlr_output->enabled && on != output->hdr && !output_switch(output, !on)) {
			output->hdr = on;
		}
	}
	if (!wanted(server) && server->hdr) {
		/* With the old renderer kept, HDR stays possible, and nothing is lost. */
		server->hdr = !renderer_change(server, false);
	}
	node_prefer(&server->scene->tree.node);
}

void hdr_schedule(struct tw_server *server) {
	if (server->hdr_due == NULL) {
		server->hdr_due = wl_event_loop_add_idle(server->loop, hdr_update, server);
	}
}

void action_hdr(struct tw_server *server, const union tw_arg *arg) {
	struct tw_output *output = output_focused(server);
	if (output == NULL || server->locked) {
		return;
	}
	bool on = !output->hdr;
	output->hdr = on;
	if (server->hdr_due != NULL) {
		wl_event_source_remove(server->hdr_due);
	}
	hdr_update(server);
	spawn(output->hdr != on ? hdr_refused_command : on ? hdr_on_command : hdr_off_command);
}

void hdr_init(struct tw_server *server) {
	wlr_color_pq_reference = hdr_sdr_white;
	wl_display_set_global_filter(server->display, global_shown, server);
}

void hdr_finish(struct tw_server *server) {
	if (server->hdr_due != NULL) {
		wl_event_source_remove(server->hdr_due);
		server->hdr_due = NULL;
	}
}

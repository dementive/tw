/*
 * Colours, as a program that knows of HDR has to do with them
 * (color-management-v1).
 *
 *   tw-test-hdr info [<name>]  what tw offers and says of that screen, or
 *                        of the first:
 *                        "no color management", or "tf <n>" and "primaries
 *                        <n>" for each it takes, then "screen tf=<n>
 *                        primaries=<n> white=<n> target=<n> cll=<n> fall=<n>"
 *   tw-test-hdr window <pq|sdr> <level>
 *                        a fullscreen window all of one grey: the ten bits of
 *                        <level> for each colour. pq says the numbers are
 *                        BT.2020 and PQ. "mapped" once drawn, and "prefers
 *                        tf=<n> target=<n>" each time tw says what it prefers
 *   tw-test-hdr abuse    everything a program can ask for, rightly and
 *                        wrongly, each over a connection of its own: "<what>:
 *                        fine", or "<what>: refused <interface> <code>", and
 *                        "abuse done" at the end. Exits 1 if tw is gone
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "color-management-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#define PQ WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ
#define BT2020 WP_COLOR_MANAGER_V1_PRIMARIES_BT2020

static struct wl_display *display;
static struct wl_registry *registry;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_output *output;
static const char *output_wanted;
static struct xdg_wm_base *wm_base;
static struct wp_color_manager_v1 *manager;
static bool verbose;

static void manager_intent(void *data, struct wp_color_manager_v1 *m, uint32_t intent) {
}

static void manager_feature(void *data, struct wp_color_manager_v1 *m, uint32_t feature) {
	if (verbose) {
		printf("feature %u\n", feature);
	}
}

static void manager_tf(void *data, struct wp_color_manager_v1 *m, uint32_t tf) {
	if (verbose) {
		printf("tf %u\n", tf);
	}
}

static void manager_primaries(void *data, struct wp_color_manager_v1 *m, uint32_t primaries) {
	if (verbose) {
		printf("primaries %u\n", primaries);
	}
}

static void manager_done(void *data, struct wp_color_manager_v1 *m) {
}

static const struct wp_color_manager_v1_listener manager_listener = {
	.supported_intent = manager_intent,
	.supported_feature = manager_feature,
	.supported_tf_named = manager_tf,
	.supported_primaries_named = manager_primaries,
	.done = manager_done,
};

static void wm_ping(void *data, struct xdg_wm_base *base, uint32_t serial) {
	xdg_wm_base_pong(base, serial);
}

static const struct xdg_wm_base_listener wm_listener = {.ping = wm_ping};

static void output_geometry(void *data, struct wl_output *o, int32_t x, int32_t y,
		int32_t width, int32_t height, int32_t subpixel, const char *make, const char *model,
		int32_t transform) {
}

static void output_mode(void *data, struct wl_output *o, uint32_t flags, int32_t width,
		int32_t height, int32_t refresh) {
}

static void output_done(void *data, struct wl_output *o) {
}

static void output_scale(void *data, struct wl_output *o, int32_t factor) {
}

static void output_name(void *data, struct wl_output *o, const char *name) {
	if (output == NULL || (output_wanted != NULL && strcmp(name, output_wanted) == 0)) {
		output = o;
	}
}

static void output_description(void *data, struct wl_output *o, const char *description) {
}

static const struct wl_output_listener output_listener = {
	.geometry = output_geometry,
	.mode = output_mode,
	.done = output_done,
	.scale = output_scale,
	.name = output_name,
	.description = output_description,
};

static void registry_global(void *data, struct wl_registry *r, uint32_t name,
		const char *interface, uint32_t version) {
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		compositor = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, wl_output_interface.name) == 0) {
		wl_output_add_listener(wl_registry_bind(r, name, &wl_output_interface, 4),
			&output_listener, NULL);
	} else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
		wm_base = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(wm_base, &wm_listener, NULL);
	} else if (strcmp(interface, wp_color_manager_v1_interface.name) == 0) {
		manager = wl_registry_bind(r, name, &wp_color_manager_v1_interface,
			version < 2 ? version : 2);
		wp_color_manager_v1_add_listener(manager, &manager_listener, NULL);
	}
}

static void registry_global_remove(void *data, struct wl_registry *r, uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

static bool connect_tw(void) {
	compositor = NULL;
	shm = NULL;
	output = NULL;
	wm_base = NULL;
	manager = NULL;
	display = wl_display_connect(NULL);
	if (display == NULL) {
		return false;
	}
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	return wl_display_roundtrip(display) >= 0 && wl_display_roundtrip(display) >= 0 &&
		compositor != NULL && shm != NULL && output != NULL && wm_base != NULL;
}

/* --- What an image description says ------------------------------------------- */

struct said {
	uint32_t tf, primaries, white, target, cll, fall;
	bool done;
};

static void info_done(void *data, struct wp_image_description_info_v1 *info) {
	((struct said *)data)->done = true;
}

static void info_icc(void *data, struct wp_image_description_info_v1 *info, int32_t fd,
		uint32_t size) {
	close(fd);
}

static void info_primaries(void *data, struct wp_image_description_info_v1 *info, int32_t a,
		int32_t b, int32_t c, int32_t d, int32_t e, int32_t f, int32_t g, int32_t h) {
}

static void info_primaries_named(void *data, struct wp_image_description_info_v1 *info,
		uint32_t primaries) {
	((struct said *)data)->primaries = primaries;
}

static void info_tf_power(void *data, struct wp_image_description_info_v1 *info, uint32_t power) {
}

static void info_tf_named(void *data, struct wp_image_description_info_v1 *info, uint32_t tf) {
	((struct said *)data)->tf = tf;
}

static void info_luminances(void *data, struct wp_image_description_info_v1 *info,
		uint32_t min, uint32_t max, uint32_t reference) {
	((struct said *)data)->white = reference;
}

static void info_target_luminance(void *data, struct wp_image_description_info_v1 *info,
		uint32_t min, uint32_t max) {
	((struct said *)data)->target = max;
}

static void info_cll(void *data, struct wp_image_description_info_v1 *info, uint32_t cll) {
	((struct said *)data)->cll = cll;
}

static void info_fall(void *data, struct wp_image_description_info_v1 *info, uint32_t fall) {
	((struct said *)data)->fall = fall;
}

static const struct wp_image_description_info_v1_listener info_listener = {
	.done = info_done,
	.icc_file = info_icc,
	.primaries = info_primaries,
	.primaries_named = info_primaries_named,
	.tf_power = info_tf_power,
	.tf_named = info_tf_named,
	.luminances = info_luminances,
	.target_primaries = info_primaries,
	.target_luminance = info_target_luminance,
	.target_max_cll = info_cll,
	.target_max_fall = info_fall,
};

static struct said ask(struct wp_image_description_v1 *description) {
	struct said said = {0};
	struct wp_image_description_info_v1 *info =
		wp_image_description_v1_get_information(description);
	wp_image_description_info_v1_add_listener(info, &info_listener, &said);
	while (!said.done && wl_display_roundtrip(display) >= 0) {
	}
	return said;
}

/* --- A window -------------------------------------------------------------------- */

static struct wl_buffer *grey(int width, int height, uint32_t level) {
	size_t size = (size_t)width * (size_t)height * 4;
	int fd = memfd_create("tw-test-hdr", MFD_CLOEXEC);
	uint32_t *pixels = MAP_FAILED;
	if (fd >= 0 && ftruncate(fd, (off_t)size) == 0) {
		pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	}
	if (pixels == MAP_FAILED) {
		perror("shm buffer");
		exit(1);
	}
	for (size_t i = 0; i < size / 4; i++) {
		pixels[i] = 3u << 30 | level << 20 | level << 10 | level;
	}
	munmap(pixels, size);
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
	/* Grey reads the same whichever of red and blue comes first, and this
	 * order is the one every renderer takes. */
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height, width * 4,
		WL_SHM_FORMAT_XBGR2101010);
	wl_shm_pool_destroy(pool);
	close(fd);
	return buffer;
}

static int window_width = 640, window_height = 480;
static bool window_configured;
static struct wp_color_management_surface_feedback_v1 *feedback;

static void say_preferred(void) {
	struct wp_image_description_v1 *preferred =
		wp_color_management_surface_feedback_v1_get_preferred(feedback);
	struct said said = ask(preferred);
	printf("prefers tf=%u target=%u\n", said.tf, said.target);
	fflush(stdout);
	wp_image_description_v1_destroy(preferred);
}

static bool preferred_changed;

static void feedback_changed(void *data, struct wp_color_management_surface_feedback_v1 *f,
		uint32_t identity) {
	preferred_changed = true;
}

static void feedback_changed2(void *data, struct wp_color_management_surface_feedback_v1 *f,
		uint32_t high, uint32_t low) {
	preferred_changed = true;
}

static const struct wp_color_management_surface_feedback_v1_listener feedback_listener = {
	.preferred_changed = feedback_changed,
	.preferred_changed2 = feedback_changed2,
};

static void toplevel_configure(void *data, struct xdg_toplevel *toplevel, int32_t width,
		int32_t height, struct wl_array *states) {
	if (width > 0 && height > 0) {
		window_width = width;
		window_height = height;
	}
}

static void toplevel_close(void *data, struct xdg_toplevel *toplevel) {
	exit(0);
}

static const struct xdg_toplevel_listener toplevel_listener = {
	.configure = toplevel_configure,
	.close = toplevel_close,
};

static void surface_configure(void *data, struct xdg_surface *surface, uint32_t serial) {
	xdg_surface_ack_configure(surface, serial);
	window_configured = true;
}

static const struct xdg_surface_listener surface_listener = {.configure = surface_configure};

static struct wp_image_description_v1 *hdr10(void) {
	struct wp_image_description_creator_params_v1 *params =
		wp_color_manager_v1_create_parametric_creator(manager);
	wp_image_description_creator_params_v1_set_tf_named(params, PQ);
	wp_image_description_creator_params_v1_set_primaries_named(params, BT2020);
	return wp_image_description_creator_params_v1_create(params);
}

static int window(bool pq, uint32_t level) {
	struct wl_surface *surface = wl_compositor_create_surface(compositor);
	struct xdg_surface *xdg = xdg_wm_base_get_xdg_surface(wm_base, surface);
	xdg_surface_add_listener(xdg, &surface_listener, NULL);
	struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(xdg);
	xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
	xdg_toplevel_set_app_id(toplevel, "hdr");
	xdg_toplevel_set_fullscreen(toplevel, NULL);
	if (pq) {
		if (manager == NULL) {
			fprintf(stderr, "no color management\n");
			return 1;
		}
		struct wp_color_management_surface_v1 *colors =
			wp_color_manager_v1_get_surface(manager, surface);
		wp_color_management_surface_v1_set_image_description(colors, hdr10(),
			WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
	}
	if (manager != NULL) {
		feedback = wp_color_manager_v1_get_surface_feedback(manager, surface);
		wp_color_management_surface_feedback_v1_add_listener(feedback, &feedback_listener, NULL);
	}
	wl_surface_commit(surface);
	bool mapped = false;
	while (wl_display_dispatch(display) >= 0) {
		if (window_configured) {
			window_configured = false;
			wl_surface_attach(surface, grey(window_width, window_height, level), 0, 0);
			wl_surface_damage(surface, 0, 0, INT32_MAX, INT32_MAX);
			wl_surface_commit(surface);
			if (!mapped) {
				mapped = true;
				wl_display_roundtrip(display);
				puts("mapped");
				fflush(stdout);
			}
		}
		if (preferred_changed) {
			preferred_changed = false;
			say_preferred();
		}
	}
	return 1;
}

/* --- Everything that can be asked for ----------------------------------------------- */

static struct wp_image_description_creator_params_v1 *params_new(void) {
	return wp_color_manager_v1_create_parametric_creator(manager);
}
static struct wp_color_management_surface_v1 *colors_new(void) {
	return wp_color_manager_v1_get_surface(manager, wl_compositor_create_surface(compositor));
}

static void icc(void) { wp_color_manager_v1_create_icc_creator(manager); }
static void scrgb(void) { wp_color_manager_v1_create_windows_scrgb(manager); }
static void two_surfaces(void) {
	struct wl_surface *surface = wl_compositor_create_surface(compositor);
	wp_color_manager_v1_get_surface(manager, surface);
	wp_color_manager_v1_get_surface(manager, surface);
}
static void empty_set(void) { wp_image_description_creator_params_v1_create(params_new()); }
static void no_primaries(void) {
	struct wp_image_description_creator_params_v1 *params = params_new();
	wp_image_description_creator_params_v1_set_tf_named(params, PQ);
	wp_image_description_creator_params_v1_create(params);
}
static void unknown_tf(void) {
	wp_image_description_creator_params_v1_set_tf_named(params_new(), 4000000000u);
}
static void srgb_tf(void) {
	wp_image_description_creator_params_v1_set_tf_named(params_new(),
		WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB);
}
static void hlg(void) {
	wp_image_description_creator_params_v1_set_tf_named(params_new(),
		WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_HLG);
}
static void tf_twice(void) {
	struct wp_image_description_creator_params_v1 *params = params_new();
	wp_image_description_creator_params_v1_set_tf_named(params, PQ);
	wp_image_description_creator_params_v1_set_tf_named(params, PQ);
}
static void tf_power(void) {
	wp_image_description_creator_params_v1_set_tf_power(params_new(), 24000);
}
static void unknown_primaries(void) {
	wp_image_description_creator_params_v1_set_primaries_named(params_new(), 0);
}
static void own_primaries(void) {
	wp_image_description_creator_params_v1_set_primaries(params_new(), 1, 2, 3, 4, 5, 6, 7, 8);
}
static void own_luminances(void) {
	wp_image_description_creator_params_v1_set_luminances(params_new(), 0, 1000, 203);
}
static void mastering_backwards(void) {
	wp_image_description_creator_params_v1_set_mastering_luminance(params_new(), UINT32_MAX, 0);
}
static void fall_over_cll(void) {
	struct wp_image_description_creator_params_v1 *params = params_new();
	wp_image_description_creator_params_v1_set_tf_named(params, PQ);
	wp_image_description_creator_params_v1_set_primaries_named(params, BT2020);
	wp_image_description_creator_params_v1_set_max_cll(params, 100);
	wp_image_description_creator_params_v1_set_max_fall(params, 200);
	wp_image_description_creator_params_v1_create(params);
}
static void own_information(void) { wp_image_description_v1_get_information(hdr10()); }
static void intent(void) {
	wp_color_management_surface_v1_set_image_description(colors_new(), hdr10(), 77);
}
static void dead_surface(void) {
	struct wl_surface *surface = wl_compositor_create_surface(compositor);
	struct wp_color_management_surface_v1 *colors =
		wp_color_manager_v1_get_surface(manager, surface);
	wl_surface_destroy(surface);
	wp_color_management_surface_v1_unset_image_description(colors);
}
static void dead_feedback(void) {
	struct wl_surface *surface = wl_compositor_create_surface(compositor);
	struct wp_color_management_surface_feedback_v1 *f =
		wp_color_manager_v1_get_surface_feedback(manager, surface);
	wl_surface_destroy(surface);
	wp_color_management_surface_feedback_v1_get_preferred_parametric(f);
}
/* No request hands out a reference, so one is made up. */
static void made_up_reference(void) {
	wp_color_manager_v1_get_image_description(manager,
		(struct wp_image_description_reference_v1 *)params_new());
}
/* All that is allowed, with numbers no monitor has, and in an odd order. */
static void odd_but_right(void) {
	static const uint32_t curves[] = {
		WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22,
		WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4,
		WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR,
		WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_BT1886, PQ,
	};
	struct wl_surface *surface = wl_compositor_create_surface(compositor);
	struct wp_color_management_surface_v1 *colors =
		wp_color_manager_v1_get_surface(manager, surface);
	for (size_t i = 0; i < 2 * sizeof(curves) / sizeof(curves[0]); i++) {
		struct wp_image_description_creator_params_v1 *params = params_new();
		wp_image_description_creator_params_v1_set_max_cll(params, UINT32_MAX);
		wp_image_description_creator_params_v1_set_mastering_display_primaries(params,
			INT32_MIN, INT32_MAX, 0, 0, 0, 0, -1, -1);
		wp_image_description_creator_params_v1_set_mastering_luminance(params, 0, UINT32_MAX);
		wp_image_description_creator_params_v1_set_primaries_named(params,
			i % 2 == 0 ? BT2020 : WP_COLOR_MANAGER_V1_PRIMARIES_SRGB);
		wp_image_description_creator_params_v1_set_tf_named(params, curves[i / 2]);
		struct wp_image_description_v1 *description =
			wp_image_description_creator_params_v1_create(params);
		wp_color_management_surface_v1_set_image_description(colors, description,
			WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
		wp_image_description_v1_destroy(description);
		wl_surface_attach(surface, grey(16, 16, 512), 0, 0);
		wl_surface_commit(surface);
	}
	struct wp_color_management_output_v1 *screen = wp_color_manager_v1_get_output(manager, output);
	ask(wp_color_management_output_v1_get_image_description(screen));
	struct wp_color_management_surface_feedback_v1 *f =
		wp_color_manager_v1_get_surface_feedback(manager, surface);
	ask(wp_color_management_surface_feedback_v1_get_preferred(f));
	wp_color_management_surface_v1_destroy(colors);
	wp_color_manager_v1_destroy(manager);
	wl_surface_attach(surface, NULL, 0, 0);
	wl_surface_commit(surface);
	wl_surface_destroy(surface);
	wp_color_management_surface_feedback_v1_destroy(f);
	wp_color_management_output_v1_destroy(screen);
}

static int abuse(void) {
	static const struct {
		const char *name;
		void (*run)(void);
	} all[] = {
		{"icc", icc}, {"scrgb", scrgb}, {"two-surfaces", two_surfaces},
		{"empty", empty_set}, {"no-primaries", no_primaries}, {"unknown-tf", unknown_tf},
		{"srgb-tf", srgb_tf}, {"hlg", hlg}, {"tf-twice", tf_twice}, {"tf-power", tf_power},
		{"unknown-primaries", unknown_primaries}, {"own-primaries", own_primaries},
		{"own-luminances", own_luminances}, {"mastering-backwards", mastering_backwards},
		{"fall-over-cll", fall_over_cll}, {"own-information", own_information},
		{"intent", intent}, {"dead-surface", dead_surface}, {"dead-feedback", dead_feedback},
		{"made-up-reference", made_up_reference}, {"odd-but-right", odd_but_right},
	};
	for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
		if (!connect_tw() || manager == NULL) {
			fprintf(stderr, "tw is gone before %s\n", all[i].name);
			return 1;
		}
		all[i].run();
		wl_display_roundtrip(display);
		int error = wl_display_get_error(display);
		if (error == EPROTO) {
			const struct wl_interface *interface = NULL;
			uint32_t id, code = wl_display_get_protocol_error(display, &interface, &id);
			printf("%s: refused %s %u\n", all[i].name,
				interface != NULL ? interface->name : "-", code);
		} else {
			printf("%s: %s\n", all[i].name, error == 0 ? "fine" : strerror(error));
		}
		wl_display_disconnect(display);
	}
	if (!connect_tw()) {
		fprintf(stderr, "tw is gone\n");
		return 1;
	}
	puts("abuse done");
	return 0;
}

int main(int argc, char *argv[]) {
	const char *mode = argc > 1 ? argv[1] : "";
	verbose = strcmp(mode, "info") == 0;
	output_wanted = verbose && argc > 2 ? argv[2] : NULL;
	if (!connect_tw()) {
		fprintf(stderr, "cannot connect to tw\n");
		return 1;
	}
	if (strcmp(mode, "window") == 0 && argc == 4) {
		return window(strcmp(argv[2], "pq") == 0, (uint32_t)atoi(argv[3]) & 1023);
	}
	if (manager == NULL) {
		puts("no color management");
		return 0;
	}
	if (strcmp(mode, "abuse") == 0) {
		return abuse();
	}
	struct said said = ask(wp_color_management_output_v1_get_image_description(
		wp_color_manager_v1_get_output(manager, output)));
	printf("screen tf=%u primaries=%u white=%u target=%u cll=%u fall=%u\n", said.tf,
		said.primaries, said.white, said.target, said.cll, said.fall);
	return 0;
}

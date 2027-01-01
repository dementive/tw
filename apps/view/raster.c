#define _GNU_SOURCE
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mesh.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

void camera_front(struct camera *camera) {
	*camera = (struct camera){.distance = 3.2f, .zoom = 1};
}

/* The world as the camera has it: x right, y up, z toward the viewer, the
 * model's own up axis made up and then turned by the camera's yaw and pitch. */
struct basis {
	float m[9];     /* row major: camera = m * (world - centre) */
};

static void basis_make(const struct meshdata *mesh, const struct camera *camera, struct basis *basis) {
	float base[9];
	if (mesh->up == 2) {
		/* Z up: x stays, y is world z, z is world -y. */
		float b[9] = {1, 0, 0, 0, 0, 1, 0, -1, 0};
		memcpy(base, b, sizeof(b));
	} else {
		float b[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
		memcpy(base, b, sizeof(b));
	}
	float cy = cosf(camera->yaw), sy = sinf(camera->yaw), cp = cosf(camera->pitch), sp = sinf(camera->pitch);
	float yaw[9] = {cy, 0, sy, 0, 1, 0, -sy, 0, cy};
	float pitch[9] = {1, 0, 0, 0, cp, -sp, 0, sp, cp};
	float tmp[9];
	for (int r = 0; r < 3; r++) {
		for (int c = 0; c < 3; c++) {
			tmp[r * 3 + c] = yaw[r * 3] * base[c] + yaw[r * 3 + 1] * base[3 + c] + yaw[r * 3 + 2] * base[6 + c];
		}
	}
	for (int r = 0; r < 3; r++) {
		for (int c = 0; c < 3; c++) {
			basis->m[r * 3 + c] = pitch[r * 3] * tmp[c] + pitch[r * 3 + 1] * tmp[3 + c] + pitch[r * 3 + 2] * tmp[6 + c];
		}
	}
}

static void transform(const struct basis *basis, const float *p, const float *centre, float *out) {
	float x = p[0] - centre[0], y = p[1] - centre[1], z = p[2] - centre[2];
	out[0] = basis->m[0] * x + basis->m[1] * y + basis->m[2] * z;
	out[1] = basis->m[3] * x + basis->m[4] * y + basis->m[5] * z;
	out[2] = basis->m[6] * x + basis->m[7] * y + basis->m[8] * z;
}

static void rotate_only(const struct basis *basis, const float *n, float *out) {
	out[0] = basis->m[0] * n[0] + basis->m[1] * n[1] + basis->m[2] * n[2];
	out[1] = basis->m[3] * n[0] + basis->m[4] * n[1] + basis->m[5] * n[2];
	out[2] = basis->m[6] * n[0] + basis->m[7] * n[1] + basis->m[8] * n[2];
}

struct screen_vertex {
	float x, y;         /* pixels */
	float inverse;      /* 1 / depth: larger is nearer */
	float r, g, b;      /* shaded colour, 0 to 255 */
	bool ok;
};

/* The light: from above left of the viewer. */
static float light_for(const float n[3]) {
	static const float light[3] = {-0.35f, 0.55f, 0.76f};
	float length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	if (length == 0) {
		return 0.6f;
	}
	float d = (n[0] * light[0] + n[1] * light[1] + n[2] * light[2]) / length;
	/* Both faces are lit, the back ones less. */
	float lit = d >= 0 ? d : -d * 0.45f;
	return 0.28f + 0.72f * lit;
}

static void put_line(uint32_t *out, float *depth, int width, int height, float x0, float y0, float z0, float x1, float y1, float z1,
		uint32_t colour, int alpha) {
	float dx = x1 - x0, dy = y1 - y0;
	int steps = (int)MAX(fabsf(dx), fabsf(dy));
	if (steps > 4 * (width + height)) {
		return;
	}
	for (int i = 0; i <= steps; i++) {
		float t = steps == 0 ? 0 : (float)i / (float)steps;
		int x = (int)(x0 + dx * t), y = (int)(y0 + dy * t);
		float z = z0 + (z1 - z0) * t;
		if (x < 0 || y < 0 || x >= width || y >= height) {
			continue;
		}
		/* Drawn if not behind the surface by more than a hair. */
		if (depth != NULL && z < depth[y * width + x] * 0.999f) {
			continue;
		}
		uint32_t *pixel = &out[y * width + x];
		uint32_t result = 0;
		for (int shift = 0; shift < 24; shift += 8) {
			uint32_t under = *pixel >> shift & 0xff, over = colour >> shift & 0xff;
			result |= ((under * (uint32_t)(255 - alpha) + over * (uint32_t)alpha + 127) / 255) << shift;
		}
		*pixel = result;
	}
}

static float *depth_buffer;
static size_t depth_room;
static uint32_t *big_buffer;
static size_t big_room;

void mesh_render_release(void) {
	free(depth_buffer);
	free(big_buffer);
	depth_buffer = NULL;
	big_buffer = NULL;
	depth_room = big_room = 0;
}

static void render_one(const struct meshdata *mesh, const struct camera *camera, const struct view_options *options, uint32_t *out, int width,
		int height, size_t step, bool lines_allowed) {
	size_t pixels = (size_t)width * (size_t)height;
	for (size_t i = 0; i < pixels; i++) {
		out[i] = options->background;
	}
	if (mesh->triangles == 0 && mesh->points == 0) {
		return;
	}
	if (depth_room < pixels) {
		free(depth_buffer);
		depth_buffer = malloc(pixels * sizeof(float));
		depth_room = depth_buffer != NULL ? pixels : 0;
		if (depth_buffer == NULL) {
			return;
		}
	}
	float *depth = depth_buffer;
	memset(depth, 0, pixels * sizeof(float)); /* nothing is at 1/depth 0: infinitely far */
	float centre[3], radius = 0;
	for (int k = 0; k < 3; k++) {
		centre[k] = (mesh->lower[k] + mesh->upper[k]) / 2;
		radius += (mesh->upper[k] - mesh->lower[k]) * (mesh->upper[k] - mesh->lower[k]);
	}
	radius = MAX(sqrtf(radius) / 2, 1e-6f);
	struct basis basis;
	basis_make(mesh, camera, &basis);
	float half = MIN(width, height) / 2.0f;
	float distance = camera->distance * radius;
	/* The focal length that makes the mesh fill the window at zoom 1 (a margin of a tenth). */
	float scale = half * 0.9f * camera->zoom / radius;
	float focal = camera->orthographic ? scale : scale * distance;
	float cx = width / 2.0f + camera->pan_x * width, cy = height / 2.0f - camera->pan_y * height;
	float near = 0.02f * radius;
	uint32_t surface = options->surface;
	if (mesh->triangles > 0) {
		size_t t = 0;
		for (t = 0; t < mesh->triangles; t += step) {
			struct screen_vertex v[3];
			bool ok = true;
			for (int j = 0; j < 3; j++) {
				size_t corner = t * 3 + (size_t)j;
				float p[3];
				transform(&basis, mesh->positions + corner * 3, centre, p);
				float d = camera->orthographic ? 1.0f : distance - p[2];
				if (!camera->orthographic && d <= near) {
					ok = false;
					break;
				}
				v[j].x = cx + p[0] * focal / d;
				v[j].y = cy - p[1] * focal / d;
				v[j].inverse = camera->orthographic ? (p[2] + radius * 2) / (radius * 4) + 1.0f : 1.0f / d;
			}
			if (!ok) {
				continue;
			}
			float area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
			if (area == 0 || (options->cull && area > 0)) {
				continue; /* y is down: counter-clockwise on the screen is negative */
			}
			int x0 = (int)floorf(MIN(v[0].x, MIN(v[1].x, v[2].x))), x1 = (int)ceilf(MAX(v[0].x, MAX(v[1].x, v[2].x)));
			int y0 = (int)floorf(MIN(v[0].y, MIN(v[1].y, v[2].y))), y1 = (int)ceilf(MAX(v[0].y, MAX(v[1].y, v[2].y)));
			x0 = MAX(x0, 0);
			y0 = MAX(y0, 0);
			x1 = MIN(x1, width - 1);
			y1 = MIN(y1, height - 1);
			if (x0 > x1 || y0 > y1) {
				continue;
			}
			for (int j = 0; j < 3; j++) {
				size_t corner = t * 3 + (size_t)j;
				float n[3];
				rotate_only(&basis, mesh->normals + corner * 3, n);
				float light = light_for(n);
				uint32_t colour = mesh->colours != NULL && mesh->colours[corner] != 0 ? mesh->colours[corner] : surface;
				v[j].r = (float)(colour >> 16 & 0xff) * light;
				v[j].g = (float)(colour >> 8 & 0xff) * light;
				v[j].b = (float)(colour & 0xff) * light;
			}
			float inverse_area = 1.0f / area;
			for (int y = y0; y <= y1; y++) {
				float py = (float)y + 0.5f;
				for (int x = x0; x <= x1; x++) {
					float px = (float)x + 0.5f;
					float w0 = ((v[1].x - px) * (v[2].y - py) - (v[2].x - px) * (v[1].y - py)) * inverse_area;
					float w1 = ((v[2].x - px) * (v[0].y - py) - (v[0].x - px) * (v[2].y - py)) * inverse_area;
					float w2 = 1.0f - w0 - w1;
					if (w0 < 0 || w1 < 0 || w2 < 0) {
						continue;
					}
					float z = w0 * v[0].inverse + w1 * v[1].inverse + w2 * v[2].inverse;
					size_t at = (size_t)y * (size_t)width + (size_t)x;
					if (z <= depth[at]) {
						continue;
					}
					depth[at] = z;
					float r = w0 * v[0].r + w1 * v[1].r + w2 * v[2].r, g = w0 * v[0].g + w1 * v[1].g + w2 * v[2].g;
					float b = w0 * v[0].b + w1 * v[1].b + w2 * v[2].b;
					out[at] = (uint32_t)MIN(r, 255.0f) << 16 | (uint32_t)MIN(g, 255.0f) << 8 | (uint32_t)MIN(b, 255.0f);
				}
			}
		}
		if (options->wire && lines_allowed && mesh->triangles / step < 600000) {
			for (t = 0; t < mesh->triangles; t += step) {
				float sx[3], sy[3], sz[3];
				bool ok = true;
				for (int j = 0; j < 3; j++) {
					float p[3];
					transform(&basis, mesh->positions + (t * 3 + (size_t)j) * 3, centre, p);
					float d = camera->orthographic ? 1.0f : distance - p[2];
					if (!camera->orthographic && d <= near) {
						ok = false;
						break;
					}
					sx[j] = cx + p[0] * focal / d;
					sy[j] = cy - p[1] * focal / d;
					sz[j] = camera->orthographic ? (p[2] + radius * 2) / (radius * 4) + 1.0f : 1.0f / d;
				}
				for (int j = 0; ok && j < 3; j++) {
					int k = (j + 1) % 3;
					put_line(out, depth, width, height, sx[j], sy[j], sz[j], sx[k], sy[k], sz[k], 0x101418, 150);
				}
			}
		}
	} else {
		/* A cloud: a point each, coloured by its own colour or its height. */
		for (size_t i = 0; i < mesh->points; i += step) {
			float p[3];
			transform(&basis, mesh->positions + i * 3, centre, p);
			float d = camera->orthographic ? 1.0f : distance - p[2];
			if (!camera->orthographic && d <= near) {
				continue;
			}
			int x = (int)(cx + p[0] * focal / d), y = (int)(cy - p[1] * focal / d);
			float z = camera->orthographic ? (p[2] + radius * 2) / (radius * 4) + 1.0f : 1.0f / d;
			uint32_t colour = mesh->colours != NULL && mesh->colours[i] != 0 ? mesh->colours[i] : surface;
			for (int oy = 0; oy < 2; oy++) {
				for (int ox = 0; ox < 2; ox++) {
					if (x + ox >= 0 && y + oy >= 0 && x + ox < width && y + oy < height) {
						size_t at = (size_t)(y + oy) * (size_t)width + (size_t)(x + ox);
						if (z > depth[at]) {
							depth[at] = z;
							out[at] = colour & 0xffffff;
						}
					}
				}
			}
		}
	}
	if (options->axes) {
		/* The three axes of the model, from the lower left. */
		static const float axis[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
		static const uint32_t axis_colour[3] = {0xe06c75, 0x98c379, 0x61afef};
		float origin_x = 40.0f * (float)width / 640.0f + 20, origin_y = (float)height - 40.0f * (float)width / 640.0f - 10;
		float length = 30.0f * MAX(1.0f, (float)width / 640.0f);
		for (int a = 0; a < 3; a++) {
			float v[3];
			rotate_only(&basis, axis[a], v);
			put_line(out, NULL, width, height, origin_x, origin_y, 0, origin_x + v[0] * length, origin_y - v[1] * length, 0,
				axis_colour[a], 255);
		}
	}
}

void mesh_render(const struct meshdata *mesh, const struct camera *camera, const struct view_options *options,
		uint32_t *out, int width, int height, size_t step) {
	render_one(mesh, camera, options, out, width, height, step < 1 ? 1 : step, true);
}

/* Drawn at twice the size and brought down, for edges that are not stairs. */
void mesh_render_smooth(const struct meshdata *mesh, const struct camera *camera, const struct view_options *options,
		uint32_t *out, int width, int height) {
	size_t big_pixels = (size_t)width * 2 * (size_t)height * 2;
	if (big_room < big_pixels) {
		free(big_buffer);
		big_buffer = malloc(big_pixels * sizeof(uint32_t));
		big_room = big_buffer != NULL ? big_pixels : 0;
	}
	if (big_buffer == NULL) {
		render_one(mesh, camera, options, out, width, height, 1, true);
		return;
	}
	/* The wire's lines and the gizmo are drawn at the big size, which thins them: wider is not asked for. */
	render_one(mesh, camera, options, big_buffer, width * 2, height * 2, 1, true);
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			const uint32_t *a = &big_buffer[(size_t)(y * 2) * (size_t)width * 2 + (size_t)x * 2], *b = a + (size_t)width * 2;
			uint32_t r = ((a[0] >> 16 & 0xff) + (a[1] >> 16 & 0xff) + (b[0] >> 16 & 0xff) + (b[1] >> 16 & 0xff) + 2) / 4;
			uint32_t g = ((a[0] >> 8 & 0xff) + (a[1] >> 8 & 0xff) + (b[0] >> 8 & 0xff) + (b[1] >> 8 & 0xff) + 2) / 4;
			uint32_t bl = ((a[0] & 0xff) + (a[1] & 0xff) + (b[0] & 0xff) + (b[1] & 0xff) + 2) / 4;
			out[(size_t)y * (size_t)width + (size_t)x] = r << 16 | g << 8 | bl;
		}
	}
}

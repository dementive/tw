#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../common/draw.h"
#include "../common/image.h"
#include "../common/ui.h"
#include "config.h"
#include "dxf.h"
#include "highlight.h"
#include "mesh.h"
#include "thumb.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

static bool save(const uint32_t *pixels, int size, const char *output) {
	struct image *image = image_new(size, size);
	if (image == NULL) {
		return false;
	}
	for (int i = 0; i < size * size; i++) {
		image->pixels[i] = 0xffu << 24 | (pixels[i] & 0xffffff);
	}
	bool ok = image_save(output, image, NULL, NULL, 0);
	image_free(image);
	return ok;
}

static bool model_thumbnail(const char *path, int size, const char *output) {
	struct meshdata mesh;
	char error[200];
	if (!mesh_load(path, &mesh, error, sizeof(error))) {
		fprintf(stderr, "tw-view: %s: %s\n", path, error);
		return false;
	}
	uint32_t *pixels = malloc((size_t)size * (size_t)size * 4);
	if (pixels == NULL) {
		mesh_free(&mesh);
		return false;
	}
	struct camera camera;
	camera_front(&camera, &mesh);
	camera.yaw = -0.7f;
	camera.pitch = 0.55f;
	struct view_options options = {.axes = false, .background = colour_background, .surface = model_surface};
	size_t total = mesh.triangles > 0 ? mesh.triangles : mesh.points;
	if (total <= (size_t)model_smooth_triangles) {
		mesh_render_smooth(&mesh, &camera, &options, pixels, size, size);
	} else {
		mesh_render(&mesh, &camera, &options, pixels, size, size, MAX(1, total / model_moving_triangles));
	}
	bool ok = save(pixels, size, output);
	free(pixels);
	mesh_render_release();
	mesh_free(&mesh);
	return ok;
}

/* A drawing, fitted to the picture. */
static bool drawing_thumbnail(const char *path, int size, const char *output) {
	struct drawing drawing;
	char error[200];
	if (!dxf_load(path, &drawing, error, sizeof(error))) {
		fprintf(stderr, "tw-view: %s: %s\n", path, error);
		return false;
	}
	struct picture picture;
	if (!picture_open(&picture, size, size)) {
		dxf_free(&drawing);
		return false;
	}
	picture_fill(&picture, 0, 0, size, size, colour_background);
	float w = drawing.upper[0] - drawing.lower[0], h = drawing.upper[1] - drawing.lower[1];
	float scale = MIN(w > 0 ? (float)size * 0.9f / w : 1e9f, h > 0 ? (float)size * 0.9f / h : 1e9f);
	scale = scale >= 1e9f ? 1 : scale;
	float cx = (drawing.lower[0] + drawing.upper[0]) / 2, cy = (drawing.lower[1] + drawing.upper[1]) / 2;
	for (size_t i = 0; i < drawing.count; i++) {
		const struct segment *s = &drawing.segments[i];
		/* Whole pixels, a line each: a thumbnail is small. */
		int x0 = (int)((s->x0 - cx) * scale + size / 2.0f), y0 = (int)(size / 2.0f - (s->y0 - cy) * scale);
		int x1 = (int)((s->x1 - cx) * scale + size / 2.0f), y1 = (int)(size / 2.0f - (s->y1 - cy) * scale);
		int steps = MAX(abs(x1 - x0), abs(y1 - y0));
		for (int k = 0; k <= steps && steps < 100000; k++) {
			int x = steps == 0 ? x0 : x0 + (x1 - x0) * k / steps, y = steps == 0 ? y0 : y0 + (y1 - y0) * k / steps;
			if (x >= 0 && y >= 0 && x < size && y < size) {
				picture.pixels[y * size + x] = s->colour;
			}
		}
	}
	bool ok = save(picture.pixels, size, output);
	munmap(picture.pixels, picture.size);
	close(picture.fd);
	dxf_free(&drawing);
	return ok;
}

static bool text_thumbnail(const char *path, int size, const char *output) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	char *text = malloc(32768);
	ssize_t got = fd >= 0 && text != NULL ? read(fd, text, 32767) : -1;
	if (fd >= 0) {
		close(fd);
	}
	if (got <= 0 || memchr(text, 0, (size_t)got) != NULL) {
		free(text);
		fprintf(stderr, "tw-view: %s: not text\n", path);
		return false;
	}
	text[got] = '\0';
	struct picture picture;
	if (!picture_open(&picture, size, size)) {
		free(text);
		return false;
	}
	font_open(font);
	ui_begin(&picture, 120);
	picture_fill(&picture, 0, 0, size, size, colour_background);
	int px = size / 14 < 7 ? 7 : size / 14;
	ui_font(px);
	int cell64 = ui_cell64(), line_h = ui_line_height();
	int margin = size / 24, columns = (size * 64 - 2 * margin * 64) / cell64;
	const struct lang *lang = lang_find(path, text, (size_t)got);
	uint8_t state = 0;
	int row = 0;
	for (char *line = text, *next; *line != '\0' && margin + (row + 1) * line_h <= size; line = next, row++) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next++ = '\0';
		} else {
			next = line + strlen(line);
		}
		size_t length = strlen(line);
		if (length > 0 && line[length - 1] == '\r') {
			line[--length] = '\0';
		}
		uint8_t classes[1024];
		size_t shown = MIN(length, sizeof(classes));
		state = lang_line(lang, state, line, shown, classes);
		/* Runs of one colour, tabs as a stop of four columns' worth of nothing. */
		int col = 0;
		for (size_t i = 0; i < shown && col < columns;) {
			if (line[i] == '\t') {
				col += 4 - col % 4;
				i++;
				continue;
			}
			size_t j = i;
			int run_cols = 0;
			while (j < shown && line[j] != '\t' && classes[j] == classes[i] && col + run_cols < columns) {
				if (((unsigned char)line[j] & 0xc0) != 0x80) {
					run_cols++;
				}
				j++;
			}
			ui_run_px(margin + (col * cell64 + 32) / 64, margin + row * line_h, line + i, j - i, token_colour[classes[i]]);
			col += run_cols;
			i = j;
		}
	}
	bool ok = save(picture.pixels, size, output);
	munmap(picture.pixels, picture.size);
	close(picture.fd);
	font_close();
	free(text);
	return ok;
}

bool thumbnail_make(const char *path, int size, const char *output) {
	if (size < 16 || size > 4096) {
		size = 256;
	}
	struct stat info;
	if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
		fprintf(stderr, "tw-view: %s: not a file\n", path);
		return false;
	}
	if (mesh_supported(path)) {
		return model_thumbnail(path, size, output);
	}
	if (dxf_supported(path)) {
		return drawing_thumbnail(path, size, output);
	}
	return text_thumbnail(path, size, output);
}

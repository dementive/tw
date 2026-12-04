/*
 * 2D drawings from DXF files (the text form): lines, polylines with arcs,
 * circles, arcs, ellipses, splines, 3D faces' edges and the blocks that
 * INSERT and DIMENSION put in, as line segments with a colour each. No
 * Wayland and no drawing: tests/view_test.c runs it alone. Text, hatches and
 * the like are counted and not drawn.
 */
#ifndef TW_VIEW_DXF_H
#define TW_VIEW_DXF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct segment {
	float x0, y0, x1, y1;
	uint32_t colour;        /* 0xRRGGBB */
};

enum {
	dxf_segments_max = 8 * 1000 * 1000,
};

struct drawing {
	struct segment *segments;
	size_t count;
	float lower[2], upper[2];
	size_t layers, blocks;
	size_t skipped;          /* entities it does not draw (text, hatches...) */
	int units;               /* $INSUNITS: 0 unknown, 1 inch, 4 mm, 5 cm, 6 m... */
	bool truncated;
};

bool dxf_load(const char *path, struct drawing *out, char *error, size_t error_length);
void dxf_free(struct drawing *drawing);
bool dxf_supported(const char *path);
/* The 0xRRGGBB of an AutoCAD colour index (1 to 255), for a dark background. */
uint32_t dxf_colour(int index);
const char *dxf_units(int code);

#endif

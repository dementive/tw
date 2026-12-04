/*
 * Triangle meshes from files (STL, OBJ, PLY, glTF and GLB) and the maths
 * of showing one: a camera, and a software rasterizer with a depth buffer.
 * A mesh is triangles of three corners each, with a normal and a colour at
 * every corner, so that what comes out of any format is the same and the
 * rasterizer has one thing to draw. Parsing is done in a child of the viewer
 * (the files are not to be trusted); no Wayland and no drawing here, so
 * tests/view_test.c runs it alone.
 */
#ifndef TW_VIEW_MESH_H
#define TW_VIEW_MESH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
	mesh_triangles_max = 12 * 1000 * 1000,  /* a mesh with more is cut off at this */
};

struct meshdata {
	size_t triangles;       /* corners are 3 * triangles */
	size_t points;          /* a cloud: points, in `positions`, and no triangles */
	float *positions;       /* 3 floats a corner */
	float *normals;         /* 3 floats a corner */
	uint32_t *colours;      /* 0xAARRGGBB a corner; NULL if the file has none */
	float lower[3], upper[3]; /* the box it fits in */
	int up;                 /* the axis the format has up: 1 is Y, 2 is Z */
	double volume, area;    /* of the triangles; volume means something if they close */
	bool truncated;
	char format[24];
};

/* Reads a mesh. False with the reason in `error`. */
bool mesh_load(const char *path, struct meshdata *out, char *error, size_t error_length);
void mesh_free(struct meshdata *mesh);
/* Whether the name is one of a mesh file (by its extension). */
bool mesh_supported(const char *path);
/* The normals of triangles that have none: each corner's is the average of the
 * faces that meet there and are within `degrees` of its own, so that a
 * rounded surface is smooth and a sharp edge is sharp. Also finds the box,
 * the volume and the area. */
void mesh_finish(struct meshdata *mesh, bool have_normals, float degrees);

/* --- Showing ----------------------------------------------------------------------------------- */

struct camera {
	float yaw, pitch;       /* radians: turned about the up axis, and tilted */
	float distance;         /* in units of the mesh's radius; ignored when orthographic */
	float zoom;             /* 1 fits the mesh in the window */
	float pan_x, pan_y;     /* of the picture, in fractions of the window */
	bool orthographic;
};

struct view_options {
	bool wire;              /* edges over the surfaces */
	bool cull;              /* back faces not drawn */
	bool axes;              /* a gizmo in the corner */
	uint32_t background;
	uint32_t surface;       /* the colour of a mesh that has none of its own */
};

/* Draws the mesh into `out`, `width` by `height` pixels (0xXXRRGGBB), which it
 * fills with the background first. `step` draws every step-th triangle, for a
 * mesh too big to move smoothly; 1 draws all. */
void mesh_render(const struct meshdata *mesh, const struct camera *camera, const struct view_options *options,
	uint32_t *out, int width, int height, size_t step);
/* The same at twice the size and brought down, for edges that are not stairs. */
void mesh_render_smooth(const struct meshdata *mesh, const struct camera *camera, const struct view_options *options,
	uint32_t *out, int width, int height);
/* Lets go of the buffers the rasterizer keeps between pictures. */
void mesh_render_release(void);
/* A camera that shows the whole mesh from the front, up being up. */
void camera_front(struct camera *camera, const struct meshdata *mesh);

#endif

#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../common/path.h"
#include "mesh.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

enum {
	file_max = 1 << 30,
};

static void fail(char *error, size_t length, const char *format, ...) __attribute__((format(printf, 3, 4)));
static void fail(char *error, size_t length, const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(error, length, format, args);
	va_end(args);
}

void mesh_free(struct meshdata *mesh) {
	free(mesh->positions);
	free(mesh->normals);
	free(mesh->colours);
	*mesh = (struct meshdata){0};
}

/* --- Triangles as they are read -------------------------------------------------------------------- */

struct soup {
	float *positions, *normals;
	uint32_t *colours;
	size_t count, room;      /* triangles */
	bool have_normals, have_colours, truncated;
};

static bool soup_add(struct soup *soup, const float p[9], const float *n, const uint32_t *c) {
	if (soup->count >= mesh_triangles_max) {
		soup->truncated = true;
		return false;
	}
	if (soup->count == soup->room) {
		size_t room = soup->room == 0 ? 4096 : soup->room * 2;
		float *positions = realloc(soup->positions, room * 9 * sizeof(float));
		float *normals = realloc(soup->normals, room * 9 * sizeof(float));
		uint32_t *colours = realloc(soup->colours, room * 3 * sizeof(uint32_t));
		if (positions != NULL) {
			soup->positions = positions;
		}
		if (normals != NULL) {
			soup->normals = normals;
		}
		if (colours != NULL) {
			soup->colours = colours;
		}
		if (positions == NULL || normals == NULL || colours == NULL) {
			return false;
		}
		soup->room = room;
	}
	size_t i = soup->count++;
	memcpy(soup->positions + i * 9, p, 9 * sizeof(float));
	if (n != NULL) {
		memcpy(soup->normals + i * 9, n, 9 * sizeof(float));
		soup->have_normals = true;
	} else {
		memset(soup->normals + i * 9, 0, 9 * sizeof(float));
	}
	if (c != NULL) {
		memcpy(soup->colours + i * 3, c, 3 * sizeof(uint32_t));
		soup->have_colours = true;
	} else {
		for (int k = 0; k < 3; k++) {
			soup->colours[i * 3 + (size_t)k] = 0;
		}
	}
	return true;
}

static void soup_free(struct soup *soup) {
	free(soup->positions);
	free(soup->normals);
	free(soup->colours);
	*soup = (struct soup){0};
}

/* --- Reading files ------------------------------------------------------------------------------------ */

/* A file whole, with a NUL after it so that text can be read as strings. */
static char *file_text(const char *path, size_t *size, char *error, size_t error_length) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat info;
	if (fd < 0 || fstat(fd, &info) != 0) {
		fail(error, error_length, "Cannot read it: %s", strerror(errno));
		if (fd >= 0) {
			close(fd);
		}
		return NULL;
	}
	if (info.st_size <= 0 || info.st_size > file_max) {
		fail(error, error_length, info.st_size <= 0 ? "The file is empty" : "The file is too big");
		close(fd);
		return NULL;
	}
	char *data = malloc((size_t)info.st_size + 1);
	size_t used = 0;
	while (data != NULL && used < (size_t)info.st_size) {
		ssize_t got = read(fd, data + used, (size_t)info.st_size - used);
		if (got <= 0) {
			break;
		}
		used += (size_t)got;
	}
	close(fd);
	if (data == NULL || used != (size_t)info.st_size) {
		free(data);
		fail(error, error_length, "Cannot read it");
		return NULL;
	}
	data[used] = '\0';
	*size = used;
	return data;
}

static uint32_t pack(float r, float g, float b) {
	/* Not a number counts as none of that colour. */
	r = !(r > 0) ? 0 : r > 1 ? 1 : r;
	g = !(g > 0) ? 0 : g > 1 ? 1 : g;
	b = !(b > 0) ? 0 : b > 1 ? 1 : b;
	return 0xffu << 24 | (uint32_t)(r * 255 + 0.5f) << 16 | (uint32_t)(g * 255 + 0.5f) << 8 | (uint32_t)(b * 255 + 0.5f);
}

/* A number a file gives as a count or a place: converting one that does not
 * fit is undefined, so those that are none become more than any there is. */
static size_t whole(double value) {
	return value >= 0 && value < 0x1p52 ? (size_t)value : SIZE_MAX;
}

/* --- STL ---------------------------------------------------------------------------------------------- */

static float le_float(const unsigned char *at) {
	uint32_t bits = (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
	float value;
	memcpy(&value, &bits, 4);
	return isfinite(value) ? value : 0;
}

static bool stl_load(const char *path, struct soup *soup, char *error, size_t error_length) {
	size_t size;
	char *text = file_text(path, &size, error, error_length);
	if (text == NULL) {
		return false;
	}
	const unsigned char *bytes = (const unsigned char *)text;
	uint32_t count = size >= 84 ? (uint32_t)bytes[80] | (uint32_t)bytes[81] << 8 | (uint32_t)bytes[82] << 16 | (uint32_t)bytes[83] << 24 : 0;
	/* Binary if the count in the header says exactly how much file there is
	 * (some writers leave a little over), else text. */
	bool binary = size >= 84 && (size_t)count * 50 + 84 <= size && (size_t)count * 50 + 84 + 1024 >= size;
	if (!binary && !(size > 5 && strncasecmp(text, "solid", 5) == 0)) {
		fail(error, error_length, "Not an STL it can read");
		free(text);
		return false;
	}
	if (binary) {
		for (uint32_t i = 0; i < count; i++) {
			const unsigned char *tri = bytes + 84 + (size_t)i * 50;
			float p[9], n[9];
			for (int k = 0; k < 9; k++) {
				p[k] = le_float(tri + 12 + k * 4);
			}
			float normal[3] = {le_float(tri), le_float(tri + 4), le_float(tri + 8)};
			for (int k = 0; k < 3; k++) {
				memcpy(n + k * 3, normal, sizeof(normal));
			}
			/* The file's normals are only believed when they say something. */
			if (!soup_add(soup, p, normal[0] != 0 || normal[1] != 0 || normal[2] != 0 ? n : NULL, NULL)) {
				break;
			}
		}
		soup->have_normals = false; /* the smoothing finds them, with an edge angle, from the corners */
	} else {
		float p[9];
		int have = 0;
		for (char *at = text; *at != '\0';) {
			while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n') {
				at++;
			}
			if (strncasecmp(at, "vertex", 6) == 0) {
				char *end;
				at += 6;
				for (int k = 0; k < 3; k++) {
					float value = strtof(at, &end);
					p[have * 3 + k] = isfinite(value) ? value : 0;
					at = end;
				}
				if (++have == 3) {
					have = 0;
					if (!soup_add(soup, p, NULL, NULL)) {
						break;
					}
				}
			}
			char *line_end = strchr(at, '\n');
			at = line_end != NULL ? line_end : at + strlen(at);
		}
	}
	free(text);
	if (soup->count == 0) {
		fail(error, error_length, "The STL has no triangles");
		return false;
	}
	return true;
}

/* --- OBJ ---------------------------------------------------------------------------------------------- */

struct material {
	char name[64];
	uint32_t colour;
};

static void mtl_load(const char *folder, const char *name, struct material **materials, size_t *count) {
	char *path = path_join(folder, name);
	size_t size;
	char error[64];
	char *text = path != NULL ? file_text(path, &size, error, sizeof(error)) : NULL;
	free(path);
	if (text == NULL) {
		return;
	}
	struct material *current = NULL;
	for (char *line = text, *next; *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next++ = '\0';
		} else {
			next = line + strlen(line);
		}
		while (*line == ' ' || *line == '\t') {
			line++;
		}
		if (strncmp(line, "newmtl ", 7) == 0 && *count < 4096) {
			struct material *grown = realloc(*materials, (*count + 1) * sizeof(**materials));
			if (grown == NULL) {
				break;
			}
			*materials = grown;
			current = &grown[(*count)++];
			*current = (struct material){.colour = 0};
			snprintf(current->name, sizeof(current->name), "%.63s", line + 7);
			current->name[strcspn(current->name, "\r")] = '\0';
		} else if (current != NULL && strncmp(line, "Kd ", 3) == 0) {
			float r = 0.7f, g = 0.7f, b = 0.7f;
			sscanf(line + 3, "%f %f %f", &r, &g, &b);
			current->colour = pack(r, g, b);
		}
	}
	free(text);
}

static bool obj_load(const char *path, struct soup *soup, char *error, size_t error_length) {
	size_t size;
	char *text = file_text(path, &size, error, error_length);
	if (text == NULL) {
		return false;
	}
	char *folder = path_parent(path);
	float *v = NULL, *vn = NULL;
	uint32_t *vc = NULL;
	struct corner {
		long v, n; /* which vertex, and which normal or -1 */
	} *corner = NULL; /* of the face being read */
	size_t corner_room = 0;
	size_t v_count = 0, v_room = 0, n_count = 0, n_room = 0;
	struct material *materials = NULL;
	size_t material_count = 0;
	uint32_t colour = 0;
	bool ok = true;
	for (char *line = text, *next; ok && *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL) {
			*next++ = '\0';
		} else {
			next = line + strlen(line);
		}
		while (*line == ' ' || *line == '\t') {
			line++;
		}
		if (line[0] == 'v' && line[1] == ' ') {
			float x = 0, y = 0, z = 0, r = -1, g = 0, b = 0;
			int got = sscanf(line + 2, "%f %f %f %f %f %f", &x, &y, &z, &r, &g, &b);
			if (v_count == v_room) {
				v_room = v_room == 0 ? 4096 : v_room * 2;
				float *grown = realloc(v, v_room * 3 * sizeof(float));
				uint32_t *colours = realloc(vc, v_room * sizeof(uint32_t));
				if (grown != NULL) {
					v = grown;
				}
				if (colours != NULL) {
					vc = colours;
				}
				if (grown == NULL || colours == NULL) {
					ok = false;
					break;
				}
			}
			v[v_count * 3] = isfinite(x) ? x : 0;
			v[v_count * 3 + 1] = isfinite(y) ? y : 0;
			v[v_count * 3 + 2] = isfinite(z) ? z : 0;
			vc[v_count] = got >= 6 ? pack(r, g, b) : 0;
			v_count++;
		} else if (line[0] == 'v' && line[1] == 'n' && line[2] == ' ') {
			float x = 0, y = 0, z = 0;
			sscanf(line + 3, "%f %f %f", &x, &y, &z);
			if (n_count == n_room) {
				n_room = n_room == 0 ? 4096 : n_room * 2;
				float *grown = realloc(vn, n_room * 3 * sizeof(float));
				if (grown == NULL) {
					ok = false;
					break;
				}
				vn = grown;
			}
			vn[n_count * 3] = isfinite(x) ? x : 0;
			vn[n_count * 3 + 1] = isfinite(y) ? y : 0;
			vn[n_count * 3 + 2] = isfinite(z) ? z : 0;
			n_count++;
		} else if (strncmp(line, "mtllib ", 7) == 0 && folder != NULL) {
			char name[256];
			snprintf(name, sizeof(name), "%.255s", line + 7);
			name[strcspn(name, "\r")] = '\0';
			mtl_load(folder, name, &materials, &material_count);
		} else if (strncmp(line, "usemtl ", 7) == 0) {
			colour = 0;
			char name[64];
			snprintf(name, sizeof(name), "%.63s", line + 7);
			name[strcspn(name, "\r")] = '\0';
			for (size_t i = 0; i < material_count; i++) {
				if (strcmp(materials[i].name, name) == 0) {
					colour = materials[i].colour;
				}
			}
		} else if (line[0] == 'f' && line[1] == ' ') {
			/* A face: corners "v", "v/t", "v//n" or "v/t/n", a fan of triangles. */
			size_t corners = 0;
			for (char *at = line + 1; *at != '\0';) {
				while (*at == ' ' || *at == '\t' || *at == '\r') {
					at++;
				}
				if (*at == '\0') {
					break;
				}
				char *end;
				long index = strtol(at, &end, 10);
				if (end == at) {
					break;
				}
				long normal = 0;
				at = end;
				if (*at == '/') {
					at++;
					strtol(at, &end, 10); /* the texture coordinate, not used */
					at = end;
					if (*at == '/') {
						normal = strtol(at + 1, &end, 10);
						at = end;
					}
				}
				/* Negative indices count back from the last so far. */
				index = index < 0 ? (long)v_count + index : index - 1;
				normal = normal < 0 ? (long)n_count + normal : normal - 1;
				if (index < 0 || index >= (long)v_count) {
					corners = 0;
					break;
				}
				if (corners == corner_room) {
					corner_room = corner_room == 0 ? 64 : corner_room * 2;
					struct corner *grown = realloc(corner, corner_room * sizeof(*grown));
					if (grown == NULL) {
						ok = false;
						break;
					}
					corner = grown;
				}
				corner[corners++] = (struct corner){index, normal >= 0 && normal < (long)n_count ? normal : -1};
			}
			for (size_t k = 1; k + 1 < corners && ok; k++) {
				size_t ids[3] = {0, k, k + 1};
				float p[9], n[9];
				uint32_t c[3];
				bool normals = true;
				for (int j = 0; j < 3; j++) {
					memcpy(p + j * 3, v + corner[ids[j]].v * 3, 3 * sizeof(float));
					if (corner[ids[j]].n >= 0) {
						memcpy(n + j * 3, vn + corner[ids[j]].n * 3, 3 * sizeof(float));
					} else {
						normals = false;
					}
					c[j] = vc[corner[ids[j]].v] != 0 ? vc[corner[ids[j]].v] : colour;
				}
				ok = soup_add(soup, p, normals ? n : NULL, c[0] != 0 || c[1] != 0 || c[2] != 0 ? c : NULL) || soup->truncated;
				if (soup->truncated) {
					break;
				}
			}
			if (soup->truncated) {
				break;
			}
		}
	}
	free(v);
	free(vn);
	free(vc);
	free(corner);
	free(materials);
	free(folder);
	free(text);
	if (soup->count == 0) {
		fail(error, error_length, "The OBJ has no faces");
		return false;
	}
	return true;
}

/* --- PLY ---------------------------------------------------------------------------------------------- */

enum ply_type {
	PLY_INT8, PLY_UINT8, PLY_INT16, PLY_UINT16, PLY_INT32, PLY_UINT32, PLY_FLOAT, PLY_DOUBLE, PLY_BAD,
};

static enum ply_type ply_type_of(const char *name) {
	static const struct {
		const char *name;
		enum ply_type type;
	} names[] = {{"char", PLY_INT8}, {"int8", PLY_INT8}, {"uchar", PLY_UINT8}, {"uint8", PLY_UINT8},
		{"short", PLY_INT16}, {"int16", PLY_INT16}, {"ushort", PLY_UINT16}, {"uint16", PLY_UINT16},
		{"int", PLY_INT32}, {"int32", PLY_INT32}, {"uint", PLY_UINT32}, {"uint32", PLY_UINT32},
		{"float", PLY_FLOAT}, {"float32", PLY_FLOAT}, {"double", PLY_DOUBLE}, {"float64", PLY_DOUBLE}};
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (strcmp(names[i].name, name) == 0) {
			return names[i].type;
		}
	}
	return PLY_BAD;
}

static size_t ply_size(enum ply_type type) {
	static const size_t sizes[] = {1, 1, 2, 2, 4, 4, 4, 8, 0};
	return sizes[type];
}

struct ply_property {
	char name[32];
	enum ply_type type, count_type;  /* count_type is set for a list */
	bool list;
};

enum {
	ply_elements_max = 16,
	ply_properties_max = 128, /* a Gaussian splat has 62 */
};

struct ply_element {
	char name[32];
	size_t count;
	struct ply_property properties[ply_properties_max];
	int property_count;
};

/* A value of a type, from binary data or text, as a double. */
struct ply_reader {
	const unsigned char *at, *end;
	bool binary, big, failed;
	char *text;       /* where ASCII is */
};

static double ply_value(struct ply_reader *r, enum ply_type type) {
	if (!r->binary) {
		while (*r->text == ' ' || *r->text == '\t' || *r->text == '\r' || *r->text == '\n') {
			r->text++;
		}
		char *end;
		double value = strtod(r->text, &end);
		if (end == r->text) {
			r->failed = true;
		}
		r->text = end;
		return isfinite(value) ? value : 0;
	}
	size_t size = ply_size(type);
	if (size == 0 || (size_t)(r->end - r->at) < size) {
		r->failed = true;
		return 0;
	}
	unsigned char b[8];
	for (size_t i = 0; i < size; i++) {
		b[i] = r->big ? r->at[size - 1 - i] : r->at[i];
	}
	r->at += size;
	switch (type) {
	case PLY_INT8: return (int8_t)b[0];
	case PLY_UINT8: return b[0];
	case PLY_INT16: { int16_t x; memcpy(&x, b, 2); return x; }
	case PLY_UINT16: { uint16_t x; memcpy(&x, b, 2); return x; }
	case PLY_INT32: { int32_t x; memcpy(&x, b, 4); return x; }
	case PLY_UINT32: { uint32_t x; memcpy(&x, b, 4); return x; }
	case PLY_FLOAT: { float x; memcpy(&x, b, 4); return isfinite(x) ? x : 0; }
	case PLY_DOUBLE: { double x; memcpy(&x, b, 8); return isfinite(x) ? x : 0; }
	default: r->failed = true; return 0;
	}
}

static bool ply_load(const char *path, struct soup *soup, struct meshdata *mesh, char *error, size_t error_length) {
	size_t size;
	char *data = file_text(path, &size, error, error_length);
	if (data == NULL) {
		return false;
	}
	bool ok = false;
	float *vertices = NULL;
	uint32_t *vertex_colours = NULL;
	size_t vertex_count = 0;
	struct ply_element *elements = calloc(ply_elements_max, sizeof(*elements));
	long *face = NULL;
	size_t face_room = 0;
	int element_count = 0;
	bool binary = false, big = false;
	char *header_end = strstr(data, "end_header");
	if (elements == NULL || size < 10 || strncmp(data, "ply", 3) != 0 || header_end == NULL) {
		fail(error, error_length, "Not a PLY it can read");
		goto out;
	}
	char *body = strchr(header_end, '\n');
	body = body != NULL ? body + 1 : data + size;
	for (char *line = data, *next; line < header_end; line = next) {
		next = strchr(line, '\n');
		next = next != NULL ? next + 1 : header_end;
		char word[32] = "", a[32] = "", b[32] = "", c[32] = "", d[32] = "";
		int got = sscanf(line, "%31s %31s %31s %31s %31s", word, a, b, c, d);
		if (got >= 2 && strcmp(word, "format") == 0) {
			binary = strncmp(a, "binary", 6) == 0;
			big = strcmp(a, "binary_big_endian") == 0;
		} else if (got >= 3 && strcmp(word, "element") == 0) {
			if (element_count == ply_elements_max) {
				fail(error, error_length, "The PLY has more kinds of things in it than can be read");
				goto out;
			}
			struct ply_element *element = &elements[element_count++];
			*element = (struct ply_element){0};
			snprintf(element->name, sizeof(element->name), "%s", a);
			element->count = (size_t)strtoull(b, NULL, 10);
		} else if (got >= 3 && strcmp(word, "property") == 0 && element_count > 0) {
			struct ply_element *element = &elements[element_count - 1];
			if (element->property_count == ply_properties_max) {
				/* Left out, all that follows would be read from the wrong place. */
				fail(error, error_length, "The PLY says more of each thing than can be read");
				goto out;
			} else {
				struct ply_property *property = &element->properties[element->property_count++];
				*property = (struct ply_property){0};
				if (strcmp(a, "list") == 0 && got == 5) {
					property->list = true;
					property->count_type = ply_type_of(b);
					property->type = ply_type_of(c);
					snprintf(property->name, sizeof(property->name), "%s", d);
				} else {
					property->type = ply_type_of(a);
					snprintf(property->name, sizeof(property->name), "%s", b);
				}
			}
		}
	}
	struct ply_reader reader = {.at = (const unsigned char *)body, .end = (const unsigned char *)data + size,
		.binary = binary, .big = big, .text = body};
	for (int e = 0; e < element_count && !reader.failed; e++) {
		struct ply_element *element = &elements[e];
		if (element->property_count == 0) {
			continue; /* nothing to read, however many it says there are */
		}
		bool is_vertex = strcmp(element->name, "vertex") == 0, is_face = strcmp(element->name, "face") == 0;
		if (is_vertex) {
			if (element->count > (size_t)mesh_triangles_max * 3) {
				fail(error, error_length, "The PLY has too many vertices");
				goto out;
			}
			free(vertices); /* of an element that was said before */
			free(vertex_colours);
			vertices = malloc(MAX(element->count, 1) * 3 * sizeof(float));
			vertex_colours = calloc(MAX(element->count, 1), sizeof(uint32_t));
			if (vertices == NULL || vertex_colours == NULL) {
				fail(error, error_length, "Out of memory");
				goto out;
			}
			vertex_count = 0; /* as many as are read */
		}
		for (size_t i = 0; i < element->count && !reader.failed; i++) {
			float xyz[3] = {0, 0, 0}, rgb[3] = {-1, -1, -1};
			size_t face_corners = 0;
			for (int p = 0; p < element->property_count; p++) {
				const struct ply_property *property = &element->properties[p];
				if (property->list) {
					size_t count = whole(ply_value(&reader, property->count_type));
					count = count == SIZE_MAX ? 0 : count; /* less than none */
					for (size_t k = 0; k < count && !reader.failed; k++) {
						size_t value = whole(ply_value(&reader, property->type));
						if (is_face && !reader.failed && (strcmp(property->name, "vertex_indices") == 0 ||
								strcmp(property->name, "vertex_index") == 0)) {
							if (face_corners == face_room) {
								face_room = face_room == 0 ? 64 : face_room * 2;
								long *grown = realloc(face, face_room * sizeof(*grown));
								if (grown == NULL) {
									fail(error, error_length, "Out of memory");
									goto out;
								}
								face = grown;
							}
							face[face_corners++] = value < LONG_MAX ? (long)value : -1;
						}
					}
				} else {
					double value = ply_value(&reader, property->type);
					if (is_vertex) {
						if (strcmp(property->name, "x") == 0) {
							xyz[0] = (float)value;
						} else if (strcmp(property->name, "y") == 0) {
							xyz[1] = (float)value;
						} else if (strcmp(property->name, "z") == 0) {
							xyz[2] = (float)value;
						} else if (strcmp(property->name, "red") == 0) {
							rgb[0] = (float)value / (property->type == PLY_FLOAT || property->type == PLY_DOUBLE ? 1 : 255);
						} else if (strcmp(property->name, "green") == 0) {
							rgb[1] = (float)value / (property->type == PLY_FLOAT || property->type == PLY_DOUBLE ? 1 : 255);
						} else if (strcmp(property->name, "blue") == 0) {
							rgb[2] = (float)value / (property->type == PLY_FLOAT || property->type == PLY_DOUBLE ? 1 : 255);
						}
					}
				}
			}
			if (is_vertex && vertices != NULL && !reader.failed) {
				memcpy(vertices + i * 3, xyz, sizeof(xyz));
				vertex_colours[i] = rgb[0] >= 0 ? pack(rgb[0], rgb[1], rgb[2]) : 0;
				vertex_count = i + 1;
			} else if (is_face && vertices != NULL) {
				for (size_t k = 1; k + 1 < face_corners; k++) {
					size_t ids[3] = {0, k, k + 1};
					float p[9];
					uint32_t c[3];
					bool valid = true;
					for (int j = 0; j < 3; j++) {
						long index = face[ids[j]];
						if (index < 0 || (size_t)index >= vertex_count) {
							valid = false;
							break;
						}
						memcpy(p + j * 3, vertices + index * 3, 3 * sizeof(float));
						c[j] = vertex_colours[index];
					}
					if (valid && !soup_add(soup, p, NULL, c[0] != 0 ? c : NULL)) {
						break;
					}
				}
			}
		}
	}
	soup->truncated = soup->truncated || reader.failed; /* the file ends before what it says it holds */
	if (soup->count == 0 && vertex_count > 0 && vertices != NULL) {
		/* No faces: a cloud of points. */
		mesh->points = vertex_count;
		mesh->positions = vertices;
		mesh->normals = NULL;
		mesh->colours = vertex_colours;
		vertices = NULL;
		vertex_colours = NULL;
		ok = true;
	} else if (soup->count == 0) {
		fail(error, error_length, "The PLY has no faces and no points");
	} else {
		ok = true;
	}
out:
	free(elements);
	free(face);
	free(vertices);
	free(vertex_colours);
	free(data);
	return ok;
}

/* --- glTF ---------------------------------------------------------------------------------------------- */

/* A JSON value, in an arena that goes when the file is done with. */
enum json_kind { J_NULL, J_BOOL, J_NUMBER, J_STRING, J_ARRAY, J_OBJECT };

struct json {
	enum json_kind kind;
	double number;
	char *string;           /* a string's text, or an object member's key in `key` */
	char *key;
	struct json *children;  /* array elements or object members, in a row */
	size_t count;
};

struct json_parser {
	const char *at, *end;
	int depth;
	bool failed;
};

static void json_free(struct json *node) {
	for (size_t i = 0; i < node->count; i++) {
		json_free(&node->children[i]);
	}
	free(node->children);
	free(node->string);
	free(node->key);
}

static void json_space(struct json_parser *p) {
	while (p->at < p->end && (*p->at == ' ' || *p->at == '\t' || *p->at == '\n' || *p->at == '\r')) {
		p->at++;
	}
}

static char *json_string(struct json_parser *p) {
	if (p->at >= p->end || *p->at != '"') {
		p->failed = true;
		return NULL;
	}
	p->at++;
	size_t room = 32, used = 0;
	char *out = malloc(room);
	while (out != NULL && p->at < p->end && *p->at != '"') {
		char c = *p->at++;
		if (c == '\\' && p->at < p->end) {
			c = *p->at++;
			c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
			if (c == 'u') {
				/* A \uXXXX is kept as the ASCII it is, or a question mark. */
				unsigned code = 0;
				for (int k = 0; k < 4 && p->at < p->end; k++) {
					code = code * 16 + (unsigned)(isdigit((unsigned char)*p->at) ? *p->at - '0' : (tolower((unsigned char)*p->at) - 'a' + 10) & 15);
					p->at++;
				}
				c = code < 128 ? (char)code : '?';
			}
		}
		if (used + 2 > room) {
			room *= 2;
			char *grown = realloc(out, room);
			if (grown == NULL) {
				free(out);
				out = NULL;
				break;
			}
			out = grown;
		}
		out[used++] = c;
	}
	if (out == NULL || p->at >= p->end) {
		free(out);
		p->failed = true;
		return NULL;
	}
	p->at++;
	out[used] = '\0';
	return out;
}

static void json_value(struct json_parser *p, struct json *out) {
	*out = (struct json){0};
	json_space(p);
	if (p->at >= p->end || p->depth > 64) {
		p->failed = true;
		return;
	}
	char c = *p->at;
	if (c == '{' || c == '[') {
		out->kind = c == '{' ? J_OBJECT : J_ARRAY;
		char close = c == '{' ? '}' : ']';
		p->at++;
		p->depth++;
		size_t room = 0;
		json_space(p);
		if (p->at < p->end && *p->at == close) {
			p->at++;
			p->depth--;
			return;
		}
		while (!p->failed) {
			if (out->count == room) {
				room = room == 0 ? 8 : room * 2;
				struct json *grown = realloc(out->children, room * sizeof(*grown));
				if (grown == NULL) {
					p->failed = true;
					break;
				}
				out->children = grown;
			}
			struct json *child = &out->children[out->count];
			*child = (struct json){0};
			out->count++;
			json_space(p);
			if (c == '{') {
				child->key = json_string(p);
				json_space(p);
				if (p->at >= p->end || *p->at != ':') {
					p->failed = true;
					break;
				}
				p->at++;
			}
			struct json value;
			json_value(p, &value);
			char *key = child->key;
			*child = value;
			child->key = key;
			json_space(p);
			if (p->at < p->end && *p->at == ',') {
				p->at++;
			} else if (p->at < p->end && *p->at == close) {
				p->at++;
				break;
			} else {
				p->failed = true;
			}
		}
		p->depth--;
	} else if (c == '"') {
		out->kind = J_STRING;
		out->string = json_string(p);
	} else if (strncmp(p->at, "true", MIN(4, (size_t)(p->end - p->at))) == 0 && p->end - p->at >= 4) {
		out->kind = J_BOOL;
		out->number = 1;
		p->at += 4;
	} else if (p->end - p->at >= 5 && strncmp(p->at, "false", 5) == 0) {
		out->kind = J_BOOL;
		p->at += 5;
	} else if (p->end - p->at >= 4 && strncmp(p->at, "null", 4) == 0) {
		p->at += 4;
	} else {
		char buffer[40];
		size_t n = 0;
		while (p->at < p->end && n < sizeof(buffer) - 1 && (isdigit((unsigned char)*p->at) || strchr("+-.eE", *p->at) != NULL)) {
			buffer[n++] = *p->at++;
		}
		buffer[n] = '\0';
		if (n == 0) {
			p->failed = true;
			return;
		}
		out->kind = J_NUMBER;
		out->number = strtod(buffer, NULL);
	}
}

static const struct json *json_get(const struct json *object, const char *key) {
	if (object == NULL || object->kind != J_OBJECT) {
		return NULL;
	}
	for (size_t i = 0; i < object->count; i++) {
		if (object->children[i].key != NULL && strcmp(object->children[i].key, key) == 0) {
			return &object->children[i];
		}
	}
	return NULL;
}

static const struct json *json_at(const struct json *array, double index) {
	if (array == NULL || array->kind != J_ARRAY || !(index >= 0 && index < (double)array->count)) {
		return NULL;
	}
	return &array->children[(size_t)index];
}

static double json_number(const struct json *node, double fallback) {
	return node != NULL && node->kind == J_NUMBER ? node->number : fallback;
}

static int base64_value(char c) {
	if (c >= 'A' && c <= 'Z') {
		return c - 'A';
	}
	if (c >= 'a' && c <= 'z') {
		return c - 'a' + 26;
	}
	if (c >= '0' && c <= '9') {
		return c - '0' + 52;
	}
	return c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
}

struct gltf_buffer {
	unsigned char *data;
	size_t size;
	bool owned;
};

/* A buffer by its uri: a data URI or a file beside the model. */
static bool gltf_buffer_load(const char *uri, const char *folder, struct gltf_buffer *out) {
	if (strncmp(uri, "data:", 5) == 0) {
		const char *comma = strchr(uri, ',');
		if (comma == NULL) {
			return false;
		}
		size_t length = strlen(comma + 1);
		out->data = malloc(length * 3 / 4 + 4);
		if (out->data == NULL) {
			return false;
		}
		size_t used = 0;
		unsigned bits = 0;
		int have = 0;
		for (const char *c = comma + 1; *c != '\0'; c++) {
			int value = base64_value(*c);
			if (value < 0) {
				continue;
			}
			bits = bits << 6 | (unsigned)value;
			if (++have == 4) {
				out->data[used++] = (unsigned char)(bits >> 16);
				out->data[used++] = (unsigned char)(bits >> 8);
				out->data[used++] = (unsigned char)bits;
				have = 0;
				bits = 0;
			}
		}
		if (have == 3) {
			out->data[used++] = (unsigned char)(bits >> 10);
			out->data[used++] = (unsigned char)(bits >> 2);
		} else if (have == 2) {
			out->data[used++] = (unsigned char)(bits >> 4);
		}
		out->size = used;
		out->owned = true;
		return true;
	}
	/* Its name as it is on the disk, which is what is looked at: "%2e%2e" is ".." too. */
	char *name = strdup(uri);
	if (name == NULL) {
		return false;
	}
	size_t used = 0;
	for (const char *c = uri; *c != '\0'; c++) {
		if (c[0] == '%' && isxdigit((unsigned char)c[1]) && isxdigit((unsigned char)c[2])) {
			char hex[3] = {c[1], c[2], '\0'};
			name[used++] = (char)strtol(hex, NULL, 16);
			c += 2;
		} else {
			name[used++] = *c;
		}
	}
	name[used] = '\0';
	char *path = path_join(folder, name);
	char error[64];
	size_t size;
	char *text = path != NULL && strstr(name, "..") == NULL && name[0] != '/' ? file_text(path, &size, error, sizeof(error)) : NULL;
	free(name);
	free(path);
	if (text == NULL) {
		return false;
	}
	out->data = (unsigned char *)text;
	out->size = size;
	out->owned = true;
	return true;
}

struct gltf {
	const struct json *root;
	struct gltf_buffer *buffers;
	size_t buffer_count;
	struct soup *soup;
	/* The nodes are a tree: each is shown once, however often a file that is
	 * wrong lists it, which could be more often than could ever be done. */
	bool *shown;
};

/* Reads accessor `index` as floats (or an integer type as it is), `components` wide: into `out`, count values. */
static bool gltf_accessor(const struct gltf *g, double index, int want_components, float **out, size_t *count, bool integers) {
	const struct json *accessor = json_at(json_get(g->root, "accessors"), index);
	const struct json *view = json_at(json_get(g->root, "bufferViews"), json_number(json_get(accessor, "bufferView"), -1));
	if (accessor == NULL || view == NULL) {
		return false;
	}
	size_t type = whole(json_number(json_get(accessor, "componentType"), 0));
	const struct json *type_name = json_get(accessor, "type");
	int components = type_name != NULL && type_name->string != NULL ? (strcmp(type_name->string, "SCALAR") == 0 ? 1 :
		strcmp(type_name->string, "VEC2") == 0 ? 2 : strcmp(type_name->string, "VEC3") == 0 ? 3 :
		strcmp(type_name->string, "VEC4") == 0 ? 4 : 0) : 0;
	size_t n = whole(json_number(json_get(accessor, "count"), 0));
	size_t component_size = type == 5120 || type == 5121 ? 1 : type == 5122 || type == 5123 ? 2 : type == 5125 || type == 5126 ? 4 : 0;
	double buffer_index = json_number(json_get(view, "buffer"), -1);
	if (components == 0 || component_size == 0 || !(buffer_index >= 0 && buffer_index < (double)g->buffer_count) || n > (size_t)mesh_triangles_max * 3 ||
			(want_components != 0 && components < want_components)) {
		return false;
	}
	const struct gltf_buffer *buffer = &g->buffers[(size_t)buffer_index];
	size_t of_view = whole(json_number(json_get(view, "byteOffset"), 0));
	size_t of_accessor = whole(json_number(json_get(accessor, "byteOffset"), 0));
	size_t stride = whole(json_number(json_get(view, "byteStride"), 0));
	if (of_view > buffer->size || of_accessor > buffer->size - of_view || stride > 65536) {
		return false;
	}
	size_t offset = of_view + of_accessor;
	if (stride == 0) {
		stride = component_size * (size_t)components;
	}
	if (n > 0 && (n - 1) * stride + component_size * (size_t)components > buffer->size - offset) {
		return false;
	}
	bool normalized = json_get(accessor, "normalized") != NULL && json_get(accessor, "normalized")->number != 0;
	float *values = malloc(MAX(n, 1) * (size_t)components * sizeof(float));
	if (values == NULL) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		for (int k = 0; k < components; k++) {
			const unsigned char *at = buffer->data + offset + i * stride + (size_t)k * component_size;
			double value = 0;
			switch (type) {
			case 5120: value = (int8_t)at[0]; value = normalized ? MAX(value / 127.0, -1.0) : value; break;
			case 5121: value = at[0]; value = normalized ? value / 255.0 : value; break;
			case 5122: { int16_t x; memcpy(&x, at, 2); value = normalized ? MAX(x / 32767.0, -1.0) : x; break; }
			case 5123: { uint16_t x; memcpy(&x, at, 2); value = normalized ? x / 65535.0 : x; break; }
			case 5125: { uint32_t x; memcpy(&x, at, 4); value = x; break; }
			default: { float x; memcpy(&x, at, 4); value = isfinite(x) ? x : 0; break; }
			}
			values[i * (size_t)components + (size_t)k] = (float)value;
		}
	}
	(void)integers;
	*out = values;
	*count = n;
	/* The width comes back in the first spare slot's place: callers know what they asked. */
	return true;
}

static void matrix_identity(float m[16]) {
	memset(m, 0, 16 * sizeof(float));
	m[0] = m[5] = m[10] = m[15] = 1;
}

/* a * b, column-major as glTF has them. */
static void matrix_multiply(const float a[16], const float b[16], float out[16]) {
	float result[16];
	for (int column = 0; column < 4; column++) {
		for (int row = 0; row < 4; row++) {
			float sum = 0;
			for (int k = 0; k < 4; k++) {
				sum += a[k * 4 + row] * b[column * 4 + k];
			}
			result[column * 4 + row] = sum;
		}
	}
	memcpy(out, result, sizeof(result));
}

static void node_matrix(const struct json *node, float m[16]) {
	const struct json *matrix = json_get(node, "matrix");
	if (matrix != NULL && matrix->kind == J_ARRAY && matrix->count == 16) {
		for (int i = 0; i < 16; i++) {
			m[i] = (float)json_number(&matrix->children[i], i % 5 == 0);
		}
		return;
	}
	matrix_identity(m);
	const struct json *t = json_get(node, "translation"), *r = json_get(node, "rotation"), *s = json_get(node, "scale");
	float tx = 0, ty = 0, tz = 0, sx = 1, sy = 1, sz = 1, qx = 0, qy = 0, qz = 0, qw = 1;
	if (t != NULL && t->count == 3) {
		tx = (float)json_number(&t->children[0], 0);
		ty = (float)json_number(&t->children[1], 0);
		tz = (float)json_number(&t->children[2], 0);
	}
	if (s != NULL && s->count == 3) {
		sx = (float)json_number(&s->children[0], 1);
		sy = (float)json_number(&s->children[1], 1);
		sz = (float)json_number(&s->children[2], 1);
	}
	if (r != NULL && r->count == 4) {
		qx = (float)json_number(&r->children[0], 0);
		qy = (float)json_number(&r->children[1], 0);
		qz = (float)json_number(&r->children[2], 0);
		qw = (float)json_number(&r->children[3], 1);
	}
	m[0] = (1 - 2 * (qy * qy + qz * qz)) * sx;
	m[1] = 2 * (qx * qy + qz * qw) * sx;
	m[2] = 2 * (qx * qz - qy * qw) * sx;
	m[4] = 2 * (qx * qy - qz * qw) * sy;
	m[5] = (1 - 2 * (qx * qx + qz * qz)) * sy;
	m[6] = 2 * (qy * qz + qx * qw) * sy;
	m[8] = 2 * (qx * qz + qy * qw) * sz;
	m[9] = 2 * (qy * qz - qx * qw) * sz;
	m[10] = (1 - 2 * (qx * qx + qy * qy)) * sz;
	m[12] = tx;
	m[13] = ty;
	m[14] = tz;
}

static void gltf_primitive(const struct gltf *g, const struct json *primitive, const float m[16]) {
	if (json_number(json_get(primitive, "mode"), 4) != 4) {
		return; /* lines and points are not shown */
	}
	const struct json *attributes = json_get(primitive, "attributes");
	float *positions = NULL, *normals = NULL, *colours = NULL, *indices = NULL;
	size_t position_count = 0, normal_count = 0, colour_count = 0, index_count = 0;
	if (!gltf_accessor(g, json_number(json_get(attributes, "POSITION"), -1), 3, &positions, &position_count, false)) {
		return;
	}
	if (json_get(attributes, "NORMAL") != NULL) {
		gltf_accessor(g, json_number(json_get(attributes, "NORMAL"), -1), 3, &normals, &normal_count, false);
	}
	const struct json *colour_accessor = json_get(attributes, "COLOR_0");
	if (colour_accessor != NULL) {
		gltf_accessor(g, json_number(colour_accessor, -1), 3, &colours, &colour_count, false);
	}
	bool indexed = json_get(primitive, "indices") != NULL;
	if (indexed && !gltf_accessor(g, json_number(json_get(primitive, "indices"), -1), 1, &indices, &index_count, true)) {
		free(positions);
		free(normals);
		free(colours);
		return;
	}
	/* The material's base colour. */
	uint32_t base = 0;
	const struct json *material = json_at(json_get(g->root, "materials"), json_number(json_get(primitive, "material"), -1));
	const struct json *factor = json_get(json_get(material, "pbrMetallicRoughness"), "baseColorFactor");
	if (factor != NULL && factor->kind == J_ARRAY && factor->count >= 3) {
		base = pack((float)json_number(&factor->children[0], 1), (float)json_number(&factor->children[1], 1),
			(float)json_number(&factor->children[2], 1));
	}
	/* The accessors' width: normals and colours were asked for at least 3 wide; colours may be 4. */
	const struct json *colour_info = json_at(json_get(g->root, "accessors"), json_number(colour_accessor, -1));
	int colour_width = colour_info != NULL && json_get(colour_info, "type") != NULL && json_get(colour_info, "type")->string != NULL &&
		strcmp(json_get(colour_info, "type")->string, "VEC4") == 0 ? 4 : 3;
	size_t triangles = (indexed ? index_count : position_count) / 3;
	for (size_t t = 0; t < triangles; t++) {
		float p[9], n[9];
		uint32_t c[3];
		bool have_n = normals != NULL, valid = true;
		for (int j = 0; j < 3; j++) {
			size_t v = indexed ? whole(indices[t * 3 + (size_t)j]) : t * 3 + (size_t)j;
			if (v >= position_count || (normals != NULL && v >= normal_count)) {
				valid = false;
				break;
			}
			const float *at = positions + v * 3;
			p[j * 3] = m[0] * at[0] + m[4] * at[1] + m[8] * at[2] + m[12];
			p[j * 3 + 1] = m[1] * at[0] + m[5] * at[1] + m[9] * at[2] + m[13];
			p[j * 3 + 2] = m[2] * at[0] + m[6] * at[1] + m[10] * at[2] + m[14];
			if (have_n) {
				const float *nn = normals + v * 3;
				n[j * 3] = m[0] * nn[0] + m[4] * nn[1] + m[8] * nn[2];
				n[j * 3 + 1] = m[1] * nn[0] + m[5] * nn[1] + m[9] * nn[2];
				n[j * 3 + 2] = m[2] * nn[0] + m[6] * nn[1] + m[10] * nn[2];
			}
			c[j] = colours != NULL && v < colour_count ? pack(colours[v * (size_t)colour_width], colours[v * (size_t)colour_width + 1],
				colours[v * (size_t)colour_width + 2]) : base;
		}
		if (valid && !soup_add(g->soup, p, have_n ? n : NULL, c[0] != 0 || c[1] != 0 || c[2] != 0 ? c : NULL)) {
			break;
		}
	}
	free(positions);
	free(normals);
	free(colours);
	free(indices);
}

static void gltf_node(const struct gltf *g, double index, const float parent[16], int depth) {
	const struct json *nodes = json_get(g->root, "nodes");
	const struct json *node = json_at(nodes, index);
	if (node == NULL || depth > 32 || g->shown == NULL || g->shown[node - nodes->children]) {
		return;
	}
	g->shown[node - nodes->children] = true;
	float local[16], world[16];
	node_matrix(node, local);
	matrix_multiply(parent, local, world);
	const struct json *mesh = json_at(json_get(g->root, "meshes"), json_number(json_get(node, "mesh"), -1));
	const struct json *primitives = json_get(mesh, "primitives");
	for (size_t i = 0; primitives != NULL && primitives->kind == J_ARRAY && i < primitives->count; i++) {
		gltf_primitive(g, &primitives->children[i], world);
	}
	const struct json *children = json_get(node, "children");
	for (size_t i = 0; children != NULL && children->kind == J_ARRAY && i < children->count; i++) {
		gltf_node(g, json_number(&children->children[i], -1), world, depth + 1);
	}
}

static bool gltf_load(const char *path, struct soup *soup, char *error, size_t error_length) {
	size_t size;
	char *data = file_text(path, &size, error, error_length);
	if (data == NULL) {
		return false;
	}
	const unsigned char *bytes = (const unsigned char *)data;
	const char *json_start = data;
	size_t json_size = size;
	const unsigned char *bin = NULL;
	size_t bin_size = 0;
	if (size >= 20 && memcmp(data, "glTF", 4) == 0) {
		/* GLB: a JSON chunk, then maybe a binary chunk. */
		size_t at = 12;
		json_start = NULL;
		while (at + 8 <= size) {
			uint32_t length = (uint32_t)bytes[at] | (uint32_t)bytes[at + 1] << 8 | (uint32_t)bytes[at + 2] << 16 | (uint32_t)bytes[at + 3] << 24;
			uint32_t type = (uint32_t)bytes[at + 4] | (uint32_t)bytes[at + 5] << 8 | (uint32_t)bytes[at + 6] << 16 | (uint32_t)bytes[at + 7] << 24;
			if (length > size - at - 8) {
				break;
			}
			if (type == 0x4e4f534a && json_start == NULL) {
				json_start = data + at + 8;
				json_size = length;
			} else if (type == 0x004e4942 && bin == NULL) {
				bin = bytes + at + 8;
				bin_size = length;
			}
			at += 8 + ((size_t)length + 3) / 4 * 4;
		}
		if (json_start == NULL) {
			fail(error, error_length, "The GLB has no model in it");
			free(data);
			return false;
		}
	}
	struct json root;
	struct json_parser parser = {.at = json_start, .end = json_start + json_size};
	json_value(&parser, &root);
	bool ok = false;
	struct gltf g = {.root = &root, .soup = soup};
	if (parser.failed || root.kind != J_OBJECT) {
		fail(error, error_length, "Not a glTF it can read");
		goto out;
	}
	const struct json *buffers = json_get(&root, "buffers");
	g.buffer_count = buffers != NULL && buffers->kind == J_ARRAY ? buffers->count : 0;
	g.buffers = calloc(g.buffer_count + 1, sizeof(*g.buffers));
	char *folder = path_parent(path);
	for (size_t i = 0; g.buffers != NULL && i < g.buffer_count; i++) {
		const struct json *uri = json_get(&buffers->children[i], "uri");
		if (uri != NULL && uri->string != NULL) {
			gltf_buffer_load(uri->string, folder != NULL ? folder : ".", &g.buffers[i]);
		} else if (i == 0 && bin != NULL) {
			g.buffers[i] = (struct gltf_buffer){(unsigned char *)bin, bin_size, false};
		}
	}
	free(folder);
	/* The default scene's nodes, or the first scene's, or every node without a parent. */
	const struct json *nodes = json_get(&root, "nodes");
	size_t node_count = nodes != NULL && nodes->kind == J_ARRAY ? nodes->count : 0;
	g.shown = calloc(node_count + 1, sizeof(*g.shown));
	float identity[16];
	matrix_identity(identity);
	const struct json *scenes = json_get(&root, "scenes");
	const struct json *scene = json_at(scenes, json_number(json_get(&root, "scene"), 0));
	const struct json *roots = json_get(scene, "nodes");
	if (roots != NULL && roots->kind == J_ARRAY) {
		for (size_t i = 0; i < roots->count; i++) {
			gltf_node(&g, json_number(&roots->children[i], -1), identity, 0);
		}
	} else {
		bool *child = calloc(node_count + 1, sizeof(*child));
		for (size_t i = 0; child != NULL && i < node_count; i++) {
			const struct json *children = json_get(&nodes->children[i], "children");
			for (size_t k = 0; children != NULL && children->kind == J_ARRAY && k < children->count; k++) {
				const struct json *named = json_at(nodes, json_number(&children->children[k], -1));
				if (named != NULL) {
					child[named - nodes->children] = true;
				}
			}
		}
		for (size_t i = 0; child != NULL && i < node_count; i++) {
			if (!child[i]) {
				gltf_node(&g, (double)i, identity, 0);
			}
		}
		free(child);
	}
	free(g.shown);
	if (soup->count == 0) {
		fail(error, error_length, "The glTF has no triangles it can show");
	} else {
		ok = true;
	}
	for (size_t i = 0; g.buffers != NULL && i < g.buffer_count; i++) {
		if (g.buffers[i].owned) {
			free(g.buffers[i].data);
		}
	}
	free(g.buffers);
out:
	json_free(&root);
	free(data);
	return ok;
}

/* --- Finishing: the box, the volume, smooth normals ---------------------------------------------------------- */

static void cross3(const float *a, const float *b, float *out) {
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

void mesh_finish(struct meshdata *mesh, bool have_normals, float degrees) {
	size_t corners = mesh->triangles * 3;
	size_t n = mesh->triangles > 0 ? corners : mesh->points;
	for (int k = 0; k < 3; k++) {
		mesh->lower[k] = INFINITY;
		mesh->upper[k] = -INFINITY;
	}
	for (size_t i = 0; i < n; i++) {
		for (int k = 0; k < 3; k++) {
			mesh->lower[k] = MIN(mesh->lower[k], mesh->positions[i * 3 + (size_t)k]);
			mesh->upper[k] = MAX(mesh->upper[k], mesh->positions[i * 3 + (size_t)k]);
		}
	}
	if (n == 0) {
		memset(mesh->lower, 0, sizeof(mesh->lower));
		memset(mesh->upper, 0, sizeof(mesh->upper));
		return;
	}
	if (mesh->triangles == 0) {
		return;
	}
	float *face_normal = malloc(mesh->triangles * 3 * sizeof(float));
	double volume = 0, area = 0;
	for (size_t t = 0; t < mesh->triangles && face_normal != NULL; t++) {
		const float *p = mesh->positions + t * 9;
		float e1[3] = {p[3] - p[0], p[4] - p[1], p[5] - p[2]}, e2[3] = {p[6] - p[0], p[7] - p[1], p[8] - p[2]}, c[3];
		cross3(e1, e2, c);
		float length = sqrtf(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
		area += length / 2;
		/* The signed volume of the tetrahedron to the origin. */
		float c2[3];
		cross3(p + 3, p + 6, c2);
		volume += (p[0] * c2[0] + p[1] * c2[1] + p[2] * c2[2]) / 6.0;
		for (int k = 0; k < 3; k++) {
			face_normal[t * 3 + (size_t)k] = c[k]; /* its length is twice the area: a weight */
		}
	}
	mesh->volume = fabs(volume);
	mesh->area = area;
	if (face_normal == NULL) {
		return;
	}
	if (have_normals) {
		/* Corners the file gave no normal for take their face's. */
		for (size_t c = 0; c < corners; c++) {
			float *given = mesh->normals + c * 3;
			if (given[0] * given[0] + given[1] * given[1] + given[2] * given[2] < 1e-12f) {
				const float *f = face_normal + (c / 3) * 3;
				float length = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
				given[0] = length > 0 ? f[0] / length : 0;
				given[1] = length > 0 ? f[1] / length : 0;
				given[2] = length > 0 ? f[2] / length : 1;
			}
		}
		free(face_normal);
		return;
	}
	/* Weld the corners that are the same place, then give each corner the
	 * average of the faces round its place that lean the same way. */
	size_t table_size = 1;
	while (table_size < corners * 2) {
		table_size <<= 1;
	}
	int64_t *table = malloc(table_size * sizeof(int64_t));
	uint32_t *vertex_of = malloc(corners * sizeof(uint32_t));
	if (table == NULL || vertex_of == NULL) {
		free(table);
		free(vertex_of);
		free(face_normal);
		return;
	}
	memset(table, 0xff, table_size * sizeof(int64_t));
	size_t vertices = 0;
	/* Places closer than a millionth of the mesh's size are one place: files
	 * that went through a printer's text have noise in the last digits. */
	double span = 0;
	for (int k = 0; k < 3; k++) {
		span += (double)(mesh->upper[k] - mesh->lower[k]) * (double)(mesh->upper[k] - mesh->lower[k]);
	}
	double cell = MAX(sqrt(span) * 1e-6, 1e-30);
	for (size_t c = 0; c < corners; c++) {
		int64_t key[3];
		for (int k = 0; k < 3; k++) {
			key[k] = (int64_t)llround(((double)mesh->positions[c * 3 + (size_t)k] - (double)mesh->lower[k]) / cell);
		}
		uint64_t hash = (uint64_t)key[0] * 0x9e3779b97f4a7c15ull ^ (uint64_t)key[1] * 0xc2b2ae3d27d4eb4full ^ (uint64_t)key[2] * 0x165667b19e3779f9ull;
		hash ^= hash >> 29;
		size_t slot = (size_t)hash & (table_size - 1);
		for (;;) {
			int64_t found = table[slot];
			if (found < 0) {
				table[slot] = (int64_t)c;
				vertex_of[c] = (uint32_t)vertices++;
				break;
			}
			bool same = true;
			for (int k = 0; k < 3; k++) {
				same = same && key[k] == (int64_t)llround(((double)mesh->positions[(size_t)found * 3 + (size_t)k] - (double)mesh->lower[k]) / cell);
			}
			if (same) {
				vertex_of[c] = vertex_of[(size_t)found];
				break;
			}
			slot = (slot + 1) & (table_size - 1);
		}
	}
	free(table);
	/* The corners of each vertex, as a list per vertex. */
	size_t *start = calloc(vertices + 1, sizeof(size_t));
	uint32_t *around = malloc(corners * sizeof(uint32_t));
	if (start == NULL || around == NULL) {
		free(start);
		free(around);
		free(vertex_of);
		free(face_normal);
		return;
	}
	for (size_t c = 0; c < corners; c++) {
		start[vertex_of[c] + 1]++;
	}
	for (size_t v = 0; v < vertices; v++) {
		start[v + 1] += start[v];
	}
	size_t *fill = malloc(vertices * sizeof(size_t));
	if (fill != NULL) {
		memcpy(fill, start, vertices * sizeof(size_t));
		for (size_t c = 0; c < corners; c++) {
			around[fill[vertex_of[c]]++] = (uint32_t)(c / 3);
		}
		free(fill);
	}
	float limit = cosf(degrees * 3.14159265f / 180.0f);
	for (size_t c = 0; c < corners; c++) {
		size_t t = c / 3;
		const float *own = face_normal + t * 3;
		float own_length = sqrtf(own[0] * own[0] + own[1] * own[1] + own[2] * own[2]);
		float sum[3] = {0, 0, 0};
		uint32_t v = vertex_of[c];
		size_t degree = start[v + 1] - start[v];
		if (fill != NULL && own_length > 0 && degree <= 64) {
			for (size_t k = start[v]; k < start[v + 1]; k++) {
				const float *other = face_normal + (size_t)around[k] * 3;
				float other_length = sqrtf(other[0] * other[0] + other[1] * other[1] + other[2] * other[2]);
				if (other_length > 0 && (own[0] * other[0] + own[1] * other[1] + own[2] * other[2]) / (own_length * other_length) >= limit) {
					sum[0] += other[0];
					sum[1] += other[1];
					sum[2] += other[2];
				}
			}
		} else {
			memcpy(sum, own, sizeof(sum));
		}
		float length = sqrtf(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
		float *out = mesh->normals + c * 3;
		if (length > 0) {
			out[0] = sum[0] / length;
			out[1] = sum[1] / length;
			out[2] = sum[2] / length;
		} else {
			out[0] = 0;
			out[1] = 0;
			out[2] = 1;
		}
	}
	free(start);
	free(around);
	free(vertex_of);
	free(face_normal);
}

/* --- Which --------------------------------------------------------------------------------------------------- */

static const char *extension_of(const char *path) {
	const char *dot = strrchr(path, '.');
	return dot != NULL && strchr(dot, '/') == NULL ? dot + 1 : "";
}

bool mesh_supported(const char *path) {
	const char *ext = extension_of(path);
	return strcasecmp(ext, "stl") == 0 || strcasecmp(ext, "obj") == 0 || strcasecmp(ext, "ply") == 0 ||
		strcasecmp(ext, "gltf") == 0 || strcasecmp(ext, "glb") == 0;
}

bool mesh_load(const char *path, struct meshdata *out, char *error, size_t error_length) {
	memset(out, 0, sizeof(*out));
	error[0] = '\0';
	const char *ext = extension_of(path);
	struct soup soup = {0};
	bool ok = false;
	if (strcasecmp(ext, "stl") == 0) {
		ok = stl_load(path, &soup, error, error_length);
		out->up = 2;
		snprintf(out->format, sizeof(out->format), "STL");
	} else if (strcasecmp(ext, "obj") == 0) {
		ok = obj_load(path, &soup, error, error_length);
		out->up = 1;
		snprintf(out->format, sizeof(out->format), "OBJ");
	} else if (strcasecmp(ext, "ply") == 0) {
		ok = ply_load(path, &soup, out, error, error_length);
		out->up = 2;
		snprintf(out->format, sizeof(out->format), "PLY");
	} else if (strcasecmp(ext, "gltf") == 0 || strcasecmp(ext, "glb") == 0) {
		ok = gltf_load(path, &soup, error, error_length);
		out->up = 1;
		snprintf(out->format, sizeof(out->format), "glTF");
	} else {
		fail(error, error_length, "Not a mesh file it knows");
	}
	if (!ok) {
		soup_free(&soup);
		mesh_free(out);
		return false;
	}
	out->truncated = soup.truncated;
	if (soup.count > 0) {
		out->triangles = soup.count;
		out->positions = soup.positions;
		out->normals = soup.normals;
		out->colours = soup.have_colours ? soup.colours : NULL;
		if (!soup.have_colours) {
			free(soup.colours);
		}
		soup.positions = NULL;
		soup.normals = NULL;
		soup.colours = NULL;
	}
	mesh_finish(out, soup.have_normals, 40.0f);
	soup_free(&soup);
	return true;
}

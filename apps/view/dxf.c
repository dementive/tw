#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "dxf.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

enum {
	file_max = 1 << 30,
	pairs_max = 3 * 4096 + 64, /* the group codes of one entity that are kept: a polyline's vertices have up to three */
	block_depth_max = 64,
	arc_steps_full = 96,
};

static void fail(char *error, size_t length, const char *format, ...) __attribute__((format(printf, 3, 4)));
static void fail(char *error, size_t length, const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(error, length, format, args);
	va_end(args);
}

bool dxf_supported(const char *path) {
	const char *dot = strrchr(path, '.');
	return dot != NULL && strcasecmp(dot + 1, "dxf") == 0;
}

const char *dxf_units(int code) {
	static const char *const names[] = {"unitless", "inches", "feet", "miles", "millimetres", "centimetres", "metres",
		"kilometres", "microinches", "mils", "yards", "angstroms", "nanometres", "microns", "decimetres"};
	return code >= 0 && code < (int)(sizeof(names) / sizeof(names[0])) ? names[code] : "unknown";
}

/* --- Colours --------------------------------------------------------------------------------------- */

static uint32_t hsv(float hue, float saturation, float value) {
	float c = value * saturation, x = c * (1 - fabsf(fmodf(hue / 60.0f, 2) - 1)), m = value - c, r = 0, g = 0, b = 0;
	int sector = (int)(hue / 60.0f) % 6;
	switch (sector) {
	case 0: r = c; g = x; break;
	case 1: r = x; g = c; break;
	case 2: g = c; b = x; break;
	case 3: g = x; b = c; break;
	case 4: r = x; b = c; break;
	default: r = c; b = x; break;
	}
	return (uint32_t)((r + m) * 255 + 0.5f) << 16 | (uint32_t)((g + m) * 255 + 0.5f) << 8 | (uint32_t)((b + m) * 255 + 0.5f);
}

uint32_t dxf_colour(int index) {
	static const uint32_t basic[10] = {0xe6e6e6, 0xff3b3b, 0xffe83b, 0x3bff5a, 0x3bf0ff, 0x4a6cff, 0xff3bf0, 0xe6e6e6, 0x808080, 0xc0c0c0};
	if (index < -255 || index > 255) {
		index = 7;
	}
	if (index < 0) {
		index = -index;
	}
	if (index < 10) {
		return basic[index];
	}
	if (index >= 250) {
		static const uint32_t greys[6] = {0x333333, 0x505050, 0x696969, 0x828282, 0xbebebe, 0xffffff};
		return greys[MIN(index - 250, 5)];
	}
	int hue = (index - 10) / 10, step = (index - 10) % 10;
	static const float value[5] = {1.0f, 0.65f, 0.5f, 0.3f, 0.15f};
	return hsv((float)hue * 15.0f, step % 2 == 0 ? 1.0f : 0.5f, MAX(value[step / 2], 0.6f));
}

/* --- Reading the pairs -------------------------------------------------------------------------------- */

struct reader {
	char *text, *at;
	bool failed;
};

/* The next group: its code and value. False at the end. */
static bool next_group(struct reader *r, int *code, char **value) {
	char *line = r->at;
	if (line == NULL || *line == '\0') {
		return false;
	}
	char *end = strchr(line, '\n');
	if (end == NULL) {
		return false;
	}
	*end = '\0';
	*code = atoi(line);
	line = end + 1;
	end = strchr(line, '\n');
	if (end == NULL) {
		r->at = line + strlen(line);
		*value = line;
	} else {
		*end = '\0';
		r->at = end + 1;
		*value = line;
	}
	/* Trailing carriage return and spaces. */
	for (char *c = *value + strlen(*value); c > *value && (c[-1] == '\r' || c[-1] == ' '); c--) {
		c[-1] = '\0';
	}
	while (**value == ' ') {
		(*value)++;
	}
	return true;
}

/* One entity: its type, and its pairs. */
struct pair {
	int code;
	char *value;
};

struct entity {
	char *type;
	struct pair pairs[pairs_max];
	int count;
	/* A polyline's vertices come as entities of their own, gathered here. */
};

static const char *first(const struct entity *e, int code) {
	for (int i = 0; i < e->count; i++) {
		if (e->pairs[i].code == code) {
			return e->pairs[i].value;
		}
	}
	return NULL;
}

static double number(const struct entity *e, int code, double fallback) {
	const char *value = first(e, code);
	return value != NULL ? strtod(value, NULL) : fallback;
}

/* --- Segments ---------------------------------------------------------------------------------------- */

/* A block put in a place: moved, scaled and turned, and seen from behind if `mirrored`. */
struct insertion {
	char name[64];
	double x, y, sx, sy, rotation;
	bool mirrored;
};

struct block {
	char name[64];
	double base_x, base_y;            /* the point of it that goes where it is inserted */
	struct segment *segments;
	size_t count, room;
	/* The blocks in it, which may be defined after it: they become segments of its own when it is first used. */
	struct insertion *inserts;
	size_t insert_count, insert_room;
	bool filling;                     /* that is going on: a block in itself is left out */
};

struct parser {
	struct drawing *out;
	struct block *blocks;
	size_t block_count;
	struct block *current;            /* the block being defined, or NULL for the drawing */
	bool mirrored;                    /* what is added is seen from behind: its x is the other way */
	struct { char name[64]; int colour; } *layers;
	size_t layer_count, layer_room;
	size_t polyline_room;
	size_t total;                     /* segments in all the blocks and the drawing: a block may insert blocks */
};

static bool add_segment(struct parser *p, struct segment s) {
	if (p->mirrored) {
		s.x0 = -s.x0;
		s.x1 = -s.x1;
	}
	if (!isfinite(s.x0) || !isfinite(s.y0) || !isfinite(s.x1) || !isfinite(s.y1)) {
		return true;
	}
	size_t *count = p->current != NULL ? &p->current->count : &p->out->count;
	size_t *room = p->current != NULL ? &p->current->room : &p->polyline_room;
	struct segment **list = p->current != NULL ? &p->current->segments : &p->out->segments;
	if (p->total >= dxf_segments_max) {
		p->out->truncated = true;
		return false;
	}
	if (*count == *room) {
		size_t more = *room == 0 ? 1024 : *room * 2;
		struct segment *grown = realloc(*list, more * sizeof(**list));
		if (grown == NULL) {
			return false;
		}
		*list = grown;
		*room = more;
	}
	(*list)[(*count)++] = s;
	p->total++;
	return true;
}

static int layer_colour(const struct parser *p, const char *name) {
	for (size_t i = 0; name != NULL && i < p->layer_count; i++) {
		if (strcmp(p->layers[i].name, name) == 0) {
			return p->layers[i].colour;
		}
	}
	return 7;
}

/* The colour an entity has: its own index, or its layer's. */
static uint32_t colour_of(const struct parser *p, const struct entity *e) {
	const char *own = first(e, 62);
	int index = own != NULL ? atoi(own) : 256;
	if (index <= 0 || index >= 256) {
		index = layer_colour(p, first(e, 8));
	}
	return dxf_colour(index);
}

/* An arc about (cx, cy) from angle a0 to a1 (radians, counter-clockwise), as segments. */
static void arc_segments(struct parser *p, double cx, double cy, double rx, double ry, double rotation, double a0, double a1,
		uint32_t colour) {
	/* The sweep, counter-clockwise: at most a full turn, however far the angles are from zero. */
	double sweep = a1 - a0;
	if (!isfinite(a0) || !isfinite(sweep)) {
		return;
	}
	if (sweep >= 2 * M_PI) {
		sweep = 2 * M_PI;
	} else {
		sweep = fmod(sweep, 2 * M_PI);
		if (sweep < 0) {
			sweep += 2 * M_PI;
		}
	}
	a1 = a0 + sweep;
	int steps = MAX(4, (int)ceil(sweep / (2 * M_PI) * arc_steps_full));
	double cr = cos(rotation), sr = sin(rotation);
	double px = 0, py = 0;
	for (int i = 0; i <= steps; i++) {
		double a = a0 + (a1 - a0) * i / steps;
		double ex = rx * cos(a), ey = ry * sin(a);
		double x = cx + ex * cr - ey * sr, y = cy + ex * sr + ey * cr;
		if (i > 0 && !add_segment(p, (struct segment){(float)px, (float)py, (float)x, (float)y, colour})) {
			return;
		}
		px = x;
		py = y;
	}
}

/* A polyline's segment between two vertices, with a bulge (the tangent of a quarter of the arc's angle). */
static void bulge_segments(struct parser *p, double x0, double y0, double x1, double y1, double bulge, uint32_t colour) {
	if (fabs(bulge) < 1e-9) {
		add_segment(p, (struct segment){(float)x0, (float)y0, (float)x1, (float)y1, colour});
		return;
	}
	double dx = x1 - x0, dy = y1 - y0, chord = hypot(dx, dy);
	if (chord == 0) {
		return;
	}
	double theta = 4 * atan(bulge);
	double radius = chord / (2 * sin(fabs(theta) / 2));
	/* The centre is on the perpendicular bisector, at a distance that depends on the side the bulge is on. */
	double mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
	double offset = sqrt(MAX(radius * radius - chord * chord / 4, 0)) * (bulge > 0 ? 1 : -1) * (fabs(theta) > M_PI ? -1 : 1);
	double cx = mx - dy / chord * offset, cy = my + dx / chord * offset;
	double a0 = atan2(y0 - cy, x0 - cx), a1 = atan2(y1 - cy, x1 - cx);
	if (bulge > 0) {
		while (a1 < a0) {
			a1 += 2 * M_PI;
		}
	} else {
		while (a1 > a0) {
			a1 -= 2 * M_PI;
		}
	}
	int steps = MAX(2, (int)ceil(fabs(a1 - a0) / (2 * M_PI) * arc_steps_full));
	double px = x0, py = y0;
	for (int i = 1; i <= steps; i++) {
		double a = a0 + (a1 - a0) * i / steps;
		double x = i == steps ? x1 : cx + radius * cos(a), y = i == steps ? y1 : cy + radius * sin(a);
		if (!add_segment(p, (struct segment){(float)px, (float)py, (float)x, (float)y, colour})) {
			return;
		}
		px = x;
		py = y;
	}
}

/* Places a block's segments. */
static void insert_block(struct parser *p, const struct insertion *in, int depth) {
	if (depth > block_depth_max) {
		return;
	}
	for (size_t b = 0; b < p->block_count; b++) {
		struct block *block = &p->blocks[b];
		if (strcmp(block->name, in->name) != 0) {
			continue;
		}
		if (block->filling) {
			return;
		}
		if (block->insert_count > 0) {
			struct block *outer = p->current;
			p->current = block;
			block->filling = true;
			for (size_t i = 0; i < block->insert_count; i++) {
				insert_block(p, &block->inserts[i], depth + 1);
			}
			block->filling = false;
			block->insert_count = 0;
			p->current = outer;
		}
		double x = in->x, y = in->y, sx = in->sx, sy = in->sy;
		double cr = cos(in->rotation), sr = sin(in->rotation);
		p->mirrored = in->mirrored;
		for (size_t i = 0; i < p->blocks[b].count; i++) {
			struct segment s = p->blocks[b].segments[i];
			double ax = (s.x0 - block->base_x) * sx, ay = (s.y0 - block->base_y) * sy;
			double bx = (s.x1 - block->base_x) * sx, by = (s.y1 - block->base_y) * sy;
			struct segment moved = {(float)(x + ax * cr - ay * sr), (float)(y + ax * sr + ay * cr), (float)(x + bx * cr - by * sr),
				(float)(y + bx * sr + by * cr), s.colour};
			if (!add_segment(p, moved)) {
				break;
			}
		}
		p->mirrored = false;
		return;
	}
}

/* --- Entities ------------------------------------------------------------------------------------------ */

/* A polyline being gathered from POLYLINE, VERTEX... and SEQEND. */
struct polyline {
	bool mirrored;
	double x[4096], y[4096], bulge[4096];
	int count;
	bool closed;
	uint32_t colour;
};

static void flush_polyline(struct parser *p, struct polyline *line) {
	p->mirrored = line->mirrored;
	for (int i = 0; i + 1 < line->count; i++) {
		bulge_segments(p, line->x[i], line->y[i], line->x[i + 1], line->y[i + 1], line->bulge[i], line->colour);
	}
	if (line->closed && line->count > 1) {
		bulge_segments(p, line->x[line->count - 1], line->y[line->count - 1], line->x[0], line->y[0], line->bulge[line->count - 1], line->colour);
	}
	p->mirrored = false;
	line->count = 0;
}

/* Puts a block in the drawing, or notes it in the block being defined. */
static void insertion_handle(struct parser *p, const char *name, struct insertion in) {
	snprintf(in.name, sizeof(in.name), "%.63s", name);
	struct block *block = p->current;
	if (block == NULL) {
		insert_block(p, &in, 0);
		return;
	}
	if (block->insert_count == block->insert_room) {
		size_t more = block->insert_room == 0 ? 8 : block->insert_room * 2;
		struct insertion *grown = realloc(block->inserts, more * sizeof(*grown));
		if (grown == NULL) {
			p->out->truncated = true;
			return;
		}
		block->inserts = grown;
		block->insert_room = more;
	}
	block->inserts[block->insert_count++] = in;
}

static void entity_handle(struct parser *p, const struct entity *e, struct polyline *line, bool *in_polyline) {
	const char *type = e->type;
	/* What has a front was drawn from there; one that faces away is seen through the page, as when what it was
	 * drawn in was mirrored. (Lines, points, ellipses and curves say where they are as it is.) */
	bool mirrored = number(e, 230, 1) < 0;
	uint32_t colour = colour_of(p, e);
	if (strcmp(type, "VERTEX") == 0 && *in_polyline) {
		if (line->count < 4096) {
			line->x[line->count] = number(e, 10, 0);
			line->y[line->count] = number(e, 20, 0);
			line->bulge[line->count] = number(e, 42, 0);
			line->count++;
		} else {
			p->out->truncated = true;
		}
		return;
	}
	if (strcmp(type, "SEQEND") == 0) {
		if (*in_polyline) {
			flush_polyline(p, line);
		}
		*in_polyline = false;
		return;
	}
	if (*in_polyline) {
		flush_polyline(p, line);
		*in_polyline = false;
	}
	if (strcmp(type, "LINE") == 0) {
		add_segment(p, (struct segment){(float)number(e, 10, 0), (float)number(e, 20, 0), (float)number(e, 11, 0), (float)number(e, 21, 0), colour});
	} else if (strcmp(type, "LWPOLYLINE") == 0) {
		struct polyline *lw = line;
		lw->count = 0;
		lw->colour = colour;
		lw->mirrored = mirrored;
		lw->closed = ((int)number(e, 70, 0) & 1) != 0;
		for (int i = 0; i < e->count; i++) {
			if (e->pairs[i].code == 10 && lw->count < 4096) {
				lw->x[lw->count] = strtod(e->pairs[i].value, NULL);
				lw->y[lw->count] = 0;
				lw->bulge[lw->count] = 0;
				/* Its y, and its bulge, follow in the next groups. */
				for (int k = i + 1; k < e->count && e->pairs[k].code != 10; k++) {
					if (e->pairs[k].code == 20) {
						lw->y[lw->count] = strtod(e->pairs[k].value, NULL);
					} else if (e->pairs[k].code == 42) {
						lw->bulge[lw->count] = strtod(e->pairs[k].value, NULL);
					}
				}
				lw->count++;
			} else if (e->pairs[i].code == 10) {
				p->out->truncated = true;
			}
		}
		flush_polyline(p, lw);
	} else if (strcmp(type, "POLYLINE") == 0) {
		line->count = 0;
		line->colour = colour;
		line->mirrored = mirrored;
		line->closed = ((int)number(e, 70, 0) & 1) != 0;
		*in_polyline = true;
	} else if (strcmp(type, "CIRCLE") == 0) {
		double r = number(e, 40, 0);
		p->mirrored = mirrored;
		arc_segments(p, number(e, 10, 0), number(e, 20, 0), r, r, 0, 0, 2 * M_PI, colour);
		p->mirrored = false;
	} else if (strcmp(type, "ARC") == 0) {
		double r = number(e, 40, 0);
		p->mirrored = mirrored;
		arc_segments(p, number(e, 10, 0), number(e, 20, 0), r, r, 0, number(e, 50, 0) * M_PI / 180, number(e, 51, 360) * M_PI / 180, colour);
		p->mirrored = false;
	} else if (strcmp(type, "ELLIPSE") == 0) {
		double mx = number(e, 11, 1), my = number(e, 21, 0), major = hypot(mx, my), ratio = number(e, 40, 1);
		double a0 = number(e, 41, 0), a1 = number(e, 42, 2 * M_PI);
		arc_segments(p, number(e, 10, 0), number(e, 20, 0), major, major * ratio, atan2(my, mx), a0, a1 <= a0 ? a1 + 2 * M_PI : a1, colour);
	} else if (strcmp(type, "SPLINE") == 0) {
		/* Through the fit points if there are, else along the control points: a curve is not worked out. */
		int want = first(e, 11) != NULL ? 11 : 10;
		double px = 0, py = 0;
		bool have = false;
		for (int i = 0; i < e->count; i++) {
			if (e->pairs[i].code == want) {
				double x = strtod(e->pairs[i].value, NULL), y = 0;
				for (int k = i + 1; k < e->count && e->pairs[k].code != want; k++) {
					if (e->pairs[k].code == want + 10) {
						y = strtod(e->pairs[k].value, NULL);
						break;
					}
				}
				if (have && !add_segment(p, (struct segment){(float)px, (float)py, (float)x, (float)y, colour})) {
					break;
				}
				px = x;
				py = y;
				have = true;
			}
		}
	} else if (strcmp(type, "3DFACE") == 0) {
		double x[4], y[4];
		for (int k = 0; k < 4; k++) {
			x[k] = number(e, 10 + k, 0);
			y[k] = number(e, 20 + k, 0);
		}
		for (int k = 0; k < 4; k++) {
			add_segment(p, (struct segment){(float)x[k], (float)y[k], (float)x[(k + 1) % 4], (float)y[(k + 1) % 4], colour});
		}
	} else if (strcmp(type, "POINT") == 0) {
		double x = number(e, 10, 0), y = number(e, 20, 0);
		add_segment(p, (struct segment){(float)x, (float)y, (float)x, (float)y, colour});
	} else if (strcmp(type, "INSERT") == 0 && first(e, 2) != NULL) {
		insertion_handle(p, first(e, 2), (struct insertion){.x = number(e, 10, 0), .y = number(e, 20, 0),
			.sx = number(e, 41, 1), .sy = number(e, 42, 1), .rotation = number(e, 50, 0) * M_PI / 180, .mirrored = mirrored});
	} else if (strcmp(type, "DIMENSION") == 0 && first(e, 2) != NULL) {
		/* A dimension's lines and arrows are a block of their own, already in place. */
		insertion_handle(p, first(e, 2), (struct insertion){.sx = 1, .sy = 1});
	} else if (strcmp(type, "TEXT") == 0 || strcmp(type, "MTEXT") == 0 || strcmp(type, "HATCH") == 0 || strcmp(type, "SOLID") == 0 ||
			strcmp(type, "LEADER") == 0 || strcmp(type, "ATTRIB") == 0 || strcmp(type, "IMAGE") == 0) {
		p->out->skipped++;
	}
}

/* --- The file ---------------------------------------------------------------------------------------- */

void dxf_free(struct drawing *drawing) {
	free(drawing->segments);
	*drawing = (struct drawing){0};
}

bool dxf_load(const char *path, struct drawing *out, char *error, size_t error_length) {
	memset(out, 0, sizeof(*out));
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat info;
	if (fd < 0 || fstat(fd, &info) != 0) {
		fail(error, error_length, "Cannot read it: %s", strerror(errno));
		if (fd >= 0) {
			close(fd);
		}
		return false;
	}
	if (info.st_size <= 0 || info.st_size > file_max) {
		fail(error, error_length, info.st_size <= 0 ? "The file is empty" : "The file is too big");
		close(fd);
		return false;
	}
	char *text = malloc((size_t)info.st_size + 2);
	size_t used = 0;
	while (text != NULL && used < (size_t)info.st_size) {
		ssize_t got = read(fd, text + used, (size_t)info.st_size - used);
		if (got <= 0) {
			break;
		}
		used += (size_t)got;
	}
	close(fd);
	if (text == NULL || used != (size_t)info.st_size) {
		free(text);
		fail(error, error_length, "Cannot read it");
		return false;
	}
	text[used] = '\n';
	text[used + 1] = '\0';
	if (used >= 22 && memcmp(text, "AutoCAD Binary DXF", 18) == 0) {
		free(text);
		fail(error, error_length, "This is a binary DXF; only the text form is read");
		return false;
	}
	struct reader r = {.text = text, .at = text};
	struct parser p = {.out = out};
	struct polyline *line = malloc(sizeof(*line));
	struct entity *e = malloc(sizeof(*e));
	bool in_polyline = false, ok = line != NULL && e != NULL;
	char section[32] = "";
	int code;
	char *value;
	bool have_group = ok && next_group(&r, &code, &value);
	while (ok && have_group) {
		if (code == 9 && strcmp(value, "$INSUNITS") == 0) {
			have_group = next_group(&r, &code, &value);
			if (have_group && code == 70) {
				out->units = atoi(value);
			}
			continue;
		}
		if (code != 0) {
			have_group = next_group(&r, &code, &value);
			continue;
		}
		/* A group 0: section markers, table entries, blocks and entities. */
		if (strcmp(value, "SECTION") == 0) {
			have_group = next_group(&r, &code, &value);
			if (have_group && code == 2) {
				snprintf(section, sizeof(section), "%.31s", value);
				have_group = next_group(&r, &code, &value);
			}
			continue;
		}
		if (strcmp(value, "ENDSEC") == 0) {
			if (in_polyline) {
				flush_polyline(&p, line);
				in_polyline = false;
			}
			section[0] = '\0';
			p.current = NULL;
			have_group = next_group(&r, &code, &value);
			continue;
		}
		if (strcmp(value, "EOF") == 0) {
			break;
		}
		/* Read the entity: every group up to the next 0. */
		e->type = value;
		e->count = 0;
		have_group = next_group(&r, &code, &value);
		while (have_group && code != 0) {
			if (e->count < pairs_max) {
				e->pairs[e->count++] = (struct pair){code, value};
			} else {
				out->truncated = true;
			}
			have_group = next_group(&r, &code, &value);
		}
		if (strcmp(section, "HEADER") == 0) {
			continue; /* variables are not entities; $INSUNITS is read below, from the pairs */
		}
		if (strcmp(section, "TABLES") == 0) {
			if (strcmp(e->type, "LAYER") == 0 && first(e, 2) != NULL) {
				if (p.layer_count == p.layer_room) {
					p.layer_room = p.layer_room == 0 ? 32 : p.layer_room * 2;
					void *grown = realloc(p.layers, p.layer_room * sizeof(*p.layers));
					if (grown == NULL) {
						ok = false;
						break;
					}
					p.layers = grown;
				}
				snprintf(p.layers[p.layer_count].name, sizeof(p.layers[0].name), "%.63s", first(e, 2));
				double colour = number(e, 62, 7);
				p.layers[p.layer_count].colour = fabs(colour) < 256 ? (int)colour : 7;
				p.layer_count++;
			}
			continue;
		}
		if (strcmp(section, "BLOCKS") == 0) {
			if (strcmp(e->type, "BLOCK") == 0 && first(e, 2) != NULL) {
				struct block *grown = realloc(p.blocks, (p.block_count + 1) * sizeof(*grown));
				if (grown == NULL) {
					ok = false;
					break;
				}
				p.blocks = grown;
				p.current = &p.blocks[p.block_count++];
				*p.current = (struct block){0};
				snprintf(p.current->name, sizeof(p.current->name), "%.63s", first(e, 2));
				p.current->base_x = number(e, 10, 0);
				p.current->base_y = number(e, 20, 0);
				continue;
			}
			if (strcmp(e->type, "ENDBLK") == 0) {
				if (in_polyline) {
					flush_polyline(&p, line);
					in_polyline = false;
				}
				p.current = NULL;
				continue;
			}
		}
		if (strcmp(section, "ENTITIES") == 0 || strcmp(section, "BLOCKS") == 0) {
			entity_handle(&p, e, line, &in_polyline);
		}
	}
	if (ok && in_polyline) {
		flush_polyline(&p, line);
	}
	out->layers = p.layer_count;
	out->blocks = p.block_count;
	for (size_t b = 0; b < p.block_count; b++) {
		free(p.blocks[b].segments);
		free(p.blocks[b].inserts);
	}
	free(p.blocks);
	free(p.layers);
	free(line);
	free(e);
	free(text);
	if (!ok || out->count == 0) {
		dxf_free(out);
		fail(error, error_length, out->count == 0 && ok ? "The drawing has nothing in it that is shown (only the text form of DXF is read)" : "Out of memory");
		return false;
	}
	/* Its box. */
	out->lower[0] = out->lower[1] = INFINITY;
	out->upper[0] = out->upper[1] = -INFINITY;
	for (size_t i = 0; i < out->count; i++) {
		const struct segment *s = &out->segments[i];
		out->lower[0] = MIN(out->lower[0], MIN(s->x0, s->x1));
		out->lower[1] = MIN(out->lower[1], MIN(s->y0, s->y1));
		out->upper[0] = MAX(out->upper[0], MAX(s->x0, s->x1));
		out->upper[1] = MAX(out->upper[1], MAX(s->y0, s->y1));
	}
	return true;
}

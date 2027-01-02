/* Ordinary text stays on draw.c's glyph cache. Open the shaper and the
 * colour face only when a cell needs them, one face of each kind. */
#include <fontconfig/fontconfig.h>
#include <hb-ft.h>
#include <stdlib.h>
#include <string.h>
#include "cluster.h"
#include "config.h"

struct face {
	FT_Face ft;
	hb_font_t *font;
	int size;
};
static struct face faces[2];
static FT_Library library;
static hb_buffer_t *buffer;

/* Keep the exact pixels under the glyph too. The previous cell can
 * overhang this one, and a cursor or selection can change the background. */
struct tile {
	uint32_t chars[VTERM_MAX_CHARS_PER_CELL], colour;
	int width, height, baseline, size;
	uint32_t pixels[];
};
static struct tile *tiles[32];

static bool restore(const struct tile *t, struct picture *p, int x) {
	int w = t->width;
	for (int y = 0; y < p->height; y++) {
		if (memcmp(p->pixels + y * p->width + x, t->pixels + y * w, w * sizeof(uint32_t))) {
			return false;
		}
	}
	for (int y = 0; y < p->height; y++) {
		memcpy(p->pixels + y * p->width + x, t->pixels + (p->height + y) * w, w * sizeof(uint32_t));
	}
	return true;
}

static void capture(uint32_t *dst, const struct picture *p, int x, int w) {
	for (int y = 0; y < p->height; y++) {
		memcpy(dst + y * w, p->pixels + y * p->width + x, w * sizeof(uint32_t));
	}
}

static void drop(struct face *face) {
	if (face->font) {
		hb_font_destroy(face->font);
	}
	if (face->ft) {
		FT_Done_Face(face->ft);
	}
	*face = (struct face){0};
}

void cluster_close(void) {
	for (size_t i = 0; i < sizeof(tiles) / sizeof(*tiles); i++) {
		free(tiles[i]);
		tiles[i] = NULL;
	}
	drop(faces);
	drop(faces + 1);
	if (buffer) {
		hb_buffer_destroy(buffer);
		buffer = NULL;
	}
	if (library) {
		FT_Done_FreeType(library);
		library = NULL;
	}
}

static bool prepare(struct face *face, bool emoji, uint32_t code, int size) {
	if (!library && FT_Init_FreeType(&library)) {
		return false;
	}
	if (!buffer) {
		buffer = hb_buffer_create();
	}
	if (face->ft && !FT_Get_Char_Index(face->ft, code)) {
		drop(face);
	}
	if (!face->ft) {
		FcPattern *pattern = FcNameParse((const FcChar8 *)(emoji ? "emoji" : TERM_FONT));
		FcCharSet *chars = FcCharSetCreate();
		if (!pattern || !chars) {
			if (pattern) FcPatternDestroy(pattern);
			if (chars) FcCharSetDestroy(chars);
			return false;
		}
		FcCharSetAddChar(chars, code);
		FcPatternAddCharSet(pattern, FC_CHARSET, chars);
		FcCharSetDestroy(chars);
		FcConfigSubstitute(NULL, pattern, FcMatchPattern);
		FcDefaultSubstitute(pattern);
		FcResult result;
		FcPattern *match = FcFontMatch(NULL, pattern, &result);
		FcPatternDestroy(pattern);
		if (!match) {
			return false;
		}
		FcChar8 *path;
		int index = 0;
		FcPatternGetInteger(match, FC_INDEX, 0, &index);
		if (FcPatternGetString(match, FC_FILE, 0, &path) == FcResultMatch) {
			FT_New_Face(library, (const char *)path, index, &face->ft);
		}
		FcPatternDestroy(match);
		if (!face->ft || !FT_Get_Char_Index(face->ft, code)) {
			drop(face);
			return false;
		}
	}
	if (size != face->size) {
		if (FT_Set_Pixel_Sizes(face->ft, 0, size) &&
				(!face->ft->num_fixed_sizes || FT_Select_Size(face->ft, 0))) {
			return false;
		}
		if (face->font) {
			hb_font_destroy(face->font);
		}
		face->font = hb_ft_font_create_referenced(face->ft);
		face->size = size;
	}
	return true;
}

static void paint(struct picture *p, int left, int width, FT_GlyphSlot glyph,
		int pen, int baseline, uint32_t colour) {
	FT_Bitmap *map = &glyph->bitmap;
	bool rgba = map->pixel_mode == FT_PIXEL_MODE_BGRA;
	if ((!rgba && map->pixel_mode != FT_PIXEL_MODE_GRAY) || !map->width || !map->rows) {
		return;
	}
	int w = map->width, h = map->rows;
	int x = pen + glyph->bitmap_left, y = baseline - glyph->bitmap_top;
	if (rgba) {
		if (w * p->height > h * width) {
			h = h * width / w;
			w = width;
		} else {
			w = w * p->height / h;
			h = p->height;
		}
		x = left + (width - w) / 2;
		y = (p->height - h) / 2;
	}
	for (int j = 0; j < h; j++) {
		if (y + j < 0 || y + j >= p->height) {
			continue;
		}
		const unsigned char *row = map->buffer + (size_t)(j * map->rows / h) * map->pitch;
		for (int i = 0; i < w; i++) {
			if (x + i < left || x + i >= left + width || x + i >= p->width) {
				continue;
			}
			uint32_t *dst = p->pixels + (y + j) * p->width + x + i;
			const unsigned char *src = row + i * map->width / w * (rgba ? 4 : 1);
			unsigned a = rgba ? src[3] : src[0], rgb = 0;
			for (int k = 0; k < 3; k++) {
				unsigned under = (*dst >> (8 * k)) & 255;
				unsigned over = rgba ? src[k] * 255 : ((colour >> (8 * k)) & 255) * a;
				rgb |= ((over + under * (255 - a) + 127) / 255) << (8 * k);
			}
			*dst = rgb;
		}
	}
}

bool cluster_draw(struct picture *row, int x, int width, int baseline, int size,
		const VTermScreenCell *cell, uint32_t colour) {
	uint32_t first = cell->chars[0];
	bool emoji = (first >= 0x1f000 && first <= 0x1faff) || cell->chars[1] == 0xfe0f ||
		(first >= 0x2600 && first <= 0x27ff && cell->width == 2);
	if (!emoji && !cell->chars[1]) {
		return false;
	}
	int count = 1;
	uint32_t hash = first;
	while (count < VTERM_MAX_CHARS_PER_CELL && cell->chars[count]) {
		hash = hash * 31 + cell->chars[count++];
	}
	struct tile **slot = &tiles[(hash ^ (hash >> 8)) % (sizeof(tiles) / sizeof(*tiles))];
	struct tile *t = *slot;
	if (t && t->width == width && t->height == row->height && t->baseline == baseline &&
			t->size == size && t->colour == colour && x >= 0 && x <= row->width - width &&
			!memcmp(t->chars, cell->chars, sizeof(t->chars)) && restore(t, row, x)) {
		return true;
	}
	struct face *face = &faces[emoji];
	if (!prepare(face, emoji, first, size)) {
		return false;
	}
	hb_buffer_reset(buffer);
	hb_buffer_add_utf32(buffer, cell->chars, count, 0, count);
	hb_buffer_guess_segment_properties(buffer);
	hb_shape(face->font, buffer, NULL, 0);
	unsigned n;
	hb_glyph_info_t *glyphs = hb_buffer_get_glyph_infos(buffer, &n);
	hb_glyph_position_t *positions = hb_buffer_get_glyph_positions(buffer, NULL);
	t = NULL;
	size_t area = (size_t)width * row->height;
	if (n && area <= 1024 && x >= 0 && x <= row->width - width) {
		t = realloc(*slot, sizeof(*t) + 2 * area * sizeof(uint32_t));
		if (t) {
			*slot = t;
			*t = (struct tile){.colour = colour, .width = width, .height = row->height,
				.baseline = baseline, .size = size};
			memcpy(t->chars, cell->chars, sizeof(t->chars));
			capture(t->pixels, row, x, width);
		}
	}
	int pen = 0;
	for (unsigned i = 0; i < n; i++) {
		if (!FT_Load_Glyph(face->ft, glyphs[i].codepoint, FT_LOAD_COLOR | FT_LOAD_RENDER)) {
			paint(row, x, width, face->ft->glyph, x + (pen + positions[i].x_offset) / 64,
				baseline - positions[i].y_offset / 64, colour);
		}
		pen += positions[i].x_advance;
	}
	if (t) {
		capture(t->pixels + area, row, x, width);
	}
	return n != 0;
}

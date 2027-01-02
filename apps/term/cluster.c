/* Ordinary text stays on draw.c's glyph cache. Open the shaper and the
 * colour face only when a cell needs them, one face of each kind. */
#include <fontconfig/fontconfig.h>
#include <hb-ft.h>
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
	drop(faces);
	drop(faces + 1);
	if (buffer) {
		hb_buffer_destroy(buffer);
	}
	if (library) {
		FT_Done_FreeType(library);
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
	struct face *face = &faces[emoji];
	if (!prepare(face, emoji, first, size)) {
		return false;
	}
	int count = 1;
	while (count < VTERM_MAX_CHARS_PER_CELL && cell->chars[count]) {
		count++;
	}
	hb_buffer_reset(buffer);
	hb_buffer_add_utf32(buffer, cell->chars, count, 0, count);
	hb_buffer_guess_segment_properties(buffer);
	hb_shape(face->font, buffer, NULL, 0);
	unsigned n;
	hb_glyph_info_t *glyphs = hb_buffer_get_glyph_infos(buffer, &n);
	hb_glyph_position_t *positions = hb_buffer_get_glyph_positions(buffer, NULL);
	int pen = 0;
	for (unsigned i = 0; i < n; i++) {
		if (!FT_Load_Glyph(face->ft, glyphs[i].codepoint, FT_LOAD_COLOR | FT_LOAD_RENDER)) {
			paint(row, x, width, face->ft->glyph, x + (pen + positions[i].x_offset) / 64,
				baseline - positions[i].y_offset / 64, colour);
		}
		pen += positions[i].x_advance;
	}
	return n != 0;
}

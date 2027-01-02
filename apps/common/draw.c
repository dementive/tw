#define _GNU_SOURCE /* memfd_create(), program_invocation_short_name */
#include <errno.h> /* program_invocation_short_name */
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "capture.h"
#include "length.h"
#include "draw.h"
#include "say.h"

/* --- The picture ------------------------------------------------------------- */

bool picture_open(struct picture *picture, int width, int height) {
	*picture = (struct picture){.width = width, .height = height, .fd = -1};
	picture->size = (size_t)width * (size_t)height * 4;
	picture->fd = memfd_create(program_invocation_short_name, MFD_CLOEXEC | MFD_ALLOW_SEALING);
	void *pixels = MAP_FAILED;
	if (picture->fd >= 0 && ftruncate(picture->fd, (off_t)picture->size) == 0) {
		pixels = mmap(NULL, picture->size, PROT_READ | PROT_WRITE, MAP_SHARED, picture->fd, 0);
	}
	if (pixels == MAP_FAILED) {
		if (picture->fd >= 0) {
			close(picture->fd);
		}
		*picture = (struct picture){.fd = -1};
		return false;
	}
	picture->pixels = pixels;
	return true;
}

void picture_drop(struct picture *picture) {
	munmap(picture->pixels, picture->size);
	close(picture->fd);
	*picture = (struct picture){.fd = -1};
}

struct wl_buffer *picture_finish(struct picture *picture, struct wl_shm *shm, uint32_t format) {
	struct wl_buffer *buffer = shm_buffer(shm, picture->fd, (int32_t)picture->size,
		picture->width, picture->height, picture->width * 4, format);
	picture_drop(picture);
	return buffer;
}

void picture_fill(struct picture *picture, int x, int y, int width, int height,
		uint32_t colour) {
	if (width <= 0 || height <= 0) {
		return;
	}
	int left = x < 0 ? 0 : x, top = y < 0 ? 0 : y;
	int right = (int64_t)x + width > picture->width ? picture->width : x + width;
	int bottom = (int64_t)y + height > picture->height ? picture->height : y + height;
	if (left >= right) {
		return;
	}
	for (int row = top; row < bottom; row++) {
		uint32_t *pixels = picture->pixels + (size_t)row * (size_t)picture->width;
		for (int column = left; column < right; column++) {
			pixels[column] = colour;
		}
	}
}

/* --- The font ---------------------------------------------------------------- */

/*
 * The font comes from fontconfig, as in any other program. Each face is
 * opened as a character first needs it, so a program that draws only Latin
 * text opens one file. A program may hold several fonts (a text face, its bold
 * and italic, a monospace one): the first is font_open()'s, the rest come from
 * font_add(), and font_use() says which the calls below are for.
 */
enum {
	fonts_max = 8,
};

struct fontset {
	FcFontSet *fonts;        /* the font, then those to fall back on; NULL without one */
	FT_Face *faces;          /* by place in `fonts`, opened as a character needs them */
	bool *unusable;          /* fonts that would not open, or that cannot be scaled */
	int px;                  /* the size the faces are set to, in pixels */
	int ascent, line_height; /* of the first font, in pixels */
	/* Advances already measured, by character: measuring a line loads each
	 * character once and not once per try. Emptied when the size changes. */
	struct {
		uint32_t code;
		int advance;
	} advances[256];
};

/* The face's slot is overwritten on every load. Keep small masks only,
 * shared across all font sizes, with at most 128 * 512 bytes of coverage. */
struct mask {
	struct fontset *set;
	uint32_t code;
	int size, advance, left, top;
	FT_Bitmap bitmap;
	unsigned char pixels[];
};
static struct mask *masks[128];

/* A terminal commonly needs only its primary face. While detached from
 * the font list, it still owns the face and its size and glyph caches. */
static FT_Face primary;
static const char *deferred;
static bool freetype_ready;
static FT_Library library;
static struct fontset sets[fonts_max];
static int set_count;
static struct fontset *current = &sets[0];

static void faces_free(struct fontset *set) {
	for (int i = 0; set->fonts != NULL && set->faces != NULL && i < set->fonts->nfont; i++) {
		if (set->faces[i] != NULL) {
			FT_Done_Face(set->faces[i]);
		}
	}
	free(set->faces);
	free(set->unusable);
	if (set->fonts != NULL) {
		FcFontSetDestroy(set->fonts);
	}
	set->fonts = NULL;
	set->faces = NULL;
	set->unusable = NULL;
}

static void fontset_free(struct fontset *set) {
	faces_free(set);
	memset(set, 0, sizeof(*set));
}

void font_defer_fallback(const char *name) {
	struct fontset *set = &sets[0];
	if (set_count != 1 || !set->fonts || !set->faces[0]) {
		return;
	}
	primary = set->faces[0];
	set->faces[0] = NULL;
	deferred = name;
	faces_free(set);
	FcFini();
	malloc_trim(0);
}

void font_close(void) {
	if (primary) {
		FT_Done_Face(primary);
		primary = NULL;
		deferred = NULL;
	}
	for (size_t i = 0; i < LENGTH(masks); i++) {
		free(masks[i]);
		masks[i] = NULL;
	}
	bool any = set_count > 0;
	for (int i = 0; i < fonts_max; i++) {
		fontset_free(&sets[i]);
	}
	set_count = 0;
	current = &sets[0];
	if (freetype_ready) {
		FT_Done_FreeType(library);
		freetype_ready = false;
	}
	if (any) {
		FcFini();
	}
}

/* Finds the fonts for a name into `set`. False if there are none. */
static bool fontset_open(struct fontset *set, const char *name) {
	FcPattern *pattern = FcNameParse((const FcChar8 *)name);
	FcResult result;
	if (pattern != NULL && FcConfigSubstitute(NULL, pattern, FcMatchPattern)) {
		FcDefaultSubstitute(pattern);
		set->fonts = FcFontSort(NULL, pattern, FcTrue, NULL, &result);
	}
	if (pattern != NULL) {
		FcPatternDestroy(pattern);
	}
	if (set->fonts != NULL && set->fonts->nfont > 0 && (freetype_ready || FT_Init_FreeType(&library) == 0)) {
		freetype_ready = true;
		set->faces = calloc((size_t)set->fonts->nfont, sizeof(*set->faces));
		set->unusable = calloc((size_t)set->fonts->nfont, sizeof(*set->unusable));
		if (set->faces != NULL && set->unusable != NULL) {
			return true;
		}
	}
	fontset_free(set);
	return false;
}

void font_open(const char *name) {
	static bool tried;
	if (tried) {
		return;
	}
	tried = true;
	if (fontset_open(&sets[0], name)) {
		set_count = 1;
		return;
	}
	fprintf(stderr, "%s: no font for '%s'\n", program_invocation_short_name, name);
	FcFini();
}

int font_add(const char *name) {
	if (set_count == 0 || set_count >= fonts_max || !fontset_open(&sets[set_count], name)) {
		return 0;
	}
	return set_count++;
}

void font_use(int id) {
	current = id > 0 && id < set_count ? &sets[id] : &sets[0];
}

/* The face of current->fonts->fonts[i] at the size in use, or NULL. Colour fonts
 * (emoji) and bitmap fonts are passed over: their pictures come in sizes of
 * their own and would need scaling. */
static FT_Face face_get(int i) {
	struct fontset *set = current;
	if (set->unusable[i]) {
		return NULL;
	}
	if (set->faces[i] == NULL) {
		FcPattern *pattern = set->fonts->fonts[i];
		FcChar8 *file;
		int index = 0;
		FcBool colour = FcFalse, scalable = FcTrue;
		FcPatternGetInteger(pattern, FC_INDEX, 0, &index);
		FcPatternGetBool(pattern, FC_COLOR, 0, &colour);
		FcPatternGetBool(pattern, FC_SCALABLE, 0, &scalable);
		if (colour || !scalable ||
				FcPatternGetString(pattern, FC_FILE, 0, &file) != FcResultMatch ||
				FT_New_Face(library, (const char *)file, index, &set->faces[i]) != 0) {
			set->faces[i] = NULL;
			set->unusable[i] = true;
			return NULL;
		}
		if (verbose) {
			fprintf(stderr, "font %s\n", file);
		}
		FT_Set_Pixel_Sizes(set->faces[i], 0, (FT_UInt)set->px);
	}
	return set->faces[i];
}

void font_size_set(int size) {
	struct fontset *set = current;
	if (size == set->px) {
		return;
	}
	set->px = size;
	memset(set->advances, 0, sizeof(set->advances));
	for (int i = 0; set->fonts != NULL && i < set->fonts->nfont; i++) {
		if (set->faces[i] != NULL) {
			FT_Set_Pixel_Sizes(set->faces[i], 0, (FT_UInt)size);
		}
	}
	/* Without a font only the frames are drawn, and their height still goes
	 * by lines of text. */
	set->ascent = size;
	set->line_height = size * 4 / 3;
	FT_Face first = set->fonts != NULL ? face_get(0) : NULL;
	if (set == sets && primary) {
		first = primary;
		FT_Set_Pixel_Sizes(first, 0, (FT_UInt)size);
	}
	if (first != NULL) {
		set->ascent = (int)((first->size->metrics.ascender + 63) >> 6);
		set->line_height = (int)((first->size->metrics.height + 32) >> 6);
	}
}

int font_cell_width(void) {
	FT_Face face = primary ? primary : current->fonts ? face_get(0) : NULL;
	/* The advance of a fixed-pitch outline is already in its metrics.
	 * Opening the autohinter can wait until there is a glyph to draw. */
	if (face && FT_IS_FIXED_WIDTH(face) && face->size->metrics.max_advance > 0) {
		return (int)(face->size->metrics.max_advance + 32) / 64;
	}
	return (text_advance('M') + 32) / 64;
}

int font_ascent(void) {
	return current->ascent;
}

int font_line_height(void) {
	return current->line_height;
}

/*
 * Loads the picture of a character into its face's glyph slot, rendered if
 * `render`, and returns the slot; NULL without any font. A character no font
 * has comes out as the first font's box for a missing one.
 */
static FT_GlyphSlot glyph_load(uint32_t code, bool render) {
	struct fontset *set = current;
	FT_Face face = set == sets ? primary : NULL;
	FT_UInt index = face ? FT_Get_Char_Index(face, code) : 0;
	if (face && !index && deferred) {
		struct fontset fallback = {0};
		if (fontset_open(&fallback, deferred)) {
			set->fonts = fallback.fonts;
			set->faces = fallback.faces;
			set->unusable = fallback.unusable;
		}
		deferred = NULL;
	}
	for (int i = 0; !index && set->fonts && i < set->fonts->nfont; i++) {
		FcCharSet *charset;
		if (FcPatternGetCharSet(set->fonts->fonts[i], FC_CHARSET, 0, &charset) == FcResultMatch &&
				FcCharSetHasChar(charset, code) && (face = face_get(i)) != NULL) {
			index = FT_Get_Char_Index(face, code);
		}
	}
	if (!index) {
		face = set == sets && primary ? primary : set->fonts ? face_get(0) : NULL;
	}
	/* Outlines only: a scalable font may also carry pictures of its
	 * characters at a few sizes, in one bit per pixel, which glyph_draw()
	 * would leave out. */
	FT_Int32 flags = FT_LOAD_TARGET_LIGHT | FT_LOAD_NO_BITMAP | (render ? FT_LOAD_RENDER : 0);
	if (face == NULL || FT_Load_Glyph(face, index, flags) != 0) {
		return NULL;
	}
	return face->glyph;
}

int text_advance(uint32_t code) {
	struct fontset *set = current;
	size_t slot = code % LENGTH(set->advances);
	if (set->advances[slot].code != code + 1) {
		FT_GlyphSlot glyph = glyph_load(code, false);
		set->advances[slot].code = code + 1;
		set->advances[slot].advance = glyph != NULL ? (int)glyph->advance.x : 0;
	}
	return set->advances[slot].advance;
}

/* --- Text -------------------------------------------------------------------- */

uint32_t text_character(const char **text) {
	const unsigned char *bytes = (const unsigned char *)*text;
	uint32_t code = bytes[0];
	if (code < 0x80) {
		(*text)++;
		return code < 0x20 ? ' ' : code;
	}
	int more = code >= 0xf0 ? 3 : code >= 0xe0 ? 2 : code >= 0xc0 ? 1 : 0, used = 1;
	if (more > 0) {
		code &= 0x3fu >> more;
	} else {
		code = 0xfffd;
	}
	for (; more > 0 && (bytes[used] & 0xc0) == 0x80; more--, used++) {
		code = code << 6 | (bytes[used] & 0x3f);
	}
	*text += used;
	return more > 0 ? 0xfffd : code < 0x20 ? ' ' : code;
}

size_t text_fit(const char *text, int width, bool words) {
	const char *at = text, *space = NULL;
	int pen = 0;
	while (*at != '\0' && *at != '\n') {
		const char *start = at;
		uint32_t code = text_character(&at);
		if (code == ' ') {
			space = start;
		}
		pen += text_advance(code);
		if (pen > width && start > text) {
			return (size_t)((words && space != NULL && space > text ? space : start) - text);
		}
	}
	return (size_t)(at - text);
}

/* Draws one character with its pen at x, and returns its advance. */
int glyph_draw(struct picture *picture, uint32_t code, int x, int baseline,
		uint32_t colour) {
	size_t slot = code % LENGTH(masks);
	struct mask *mask = masks[slot];
	const FT_Bitmap *bitmap;
	int advance, left, top;
	if (mask && mask->code == code && mask->set == current && mask->size == current->px) {
		bitmap = &mask->bitmap;
		advance = mask->advance;
		left = mask->left;
		top = mask->top;
	} else {
		FT_GlyphSlot glyph = glyph_load(code, true);
		if (glyph == NULL) {
			return 0;
		}
		advance = (int)glyph->advance.x;
		size_t index = code % LENGTH(current->advances);
		current->advances[index].code = code + 1;
		current->advances[index].advance = advance;
		bitmap = &glyph->bitmap;
		if (bitmap->pixel_mode != FT_PIXEL_MODE_GRAY) {
			return advance;
		}
		left = glyph->bitmap_left;
		top = glyph->bitmap_top;
		size_t bytes = (size_t)bitmap->rows * (size_t)bitmap->pitch;
		if (bitmap->pitch >= 0 && bytes <= 512) {
			mask = realloc(mask, sizeof(*mask) + bytes);
			if (mask) {
				masks[slot] = mask;
				*mask = (struct mask){current, code, current->px, advance, left, top, *bitmap};
				if (bytes) {
					memcpy(mask->pixels, bitmap->buffer, bytes);
				}
				mask->bitmap.buffer = mask->pixels;
			}
		}
	}
	left += x;
	top = baseline - top;
	int right = (int)bitmap->width, bottom = (int)bitmap->rows;
	if (right > picture->width - left) {
		right = picture->width - left;
	}
	if (bottom > picture->height - top) {
		bottom = picture->height - top;
	}
	int first = left < 0 ? -left : 0;
	if (first >= right) {
		return advance;
	}
	for (int row = top < 0 ? -top : 0; row < bottom; row++) {
		uint32_t *pixel = picture->pixels + (top + row) * picture->width + (left + first);
		const unsigned char *covers = bitmap->buffer + row * bitmap->pitch;
		for (int column = first; column < right; column++, pixel++) {
			uint32_t cover = covers[column], mixed = 0;
			if (cover == 0) {
				continue;
			}
			if (cover == 255) {
				*pixel = colour & 0xffffff;
				continue;
			}
			for (int shift = 0; shift < 24; shift += 8) {
				uint32_t under = *pixel >> shift & 0xff, over = colour >> shift & 0xff;
				mixed |= (under * (255 - cover) + over * cover + 127) / 255 << shift;
			}
			*pixel = mixed;
		}
	}
	return advance;
}

int text_draw(struct picture *picture, int x, int baseline, const char *text, size_t length,
		bool cut, uint32_t colour) {
	int pen = x * 64;
	for (const char *at = text; at < text + length;) {
		pen += glyph_draw(picture, text_character(&at), (pen + 32) >> 6, baseline, colour);
	}
	if (cut) {
		pen += glyph_draw(picture, 0x2026, (pen + 32) >> 6, baseline, colour);
	}
	return (pen + 32) >> 6;
}

int text_line(struct picture *picture, int x, int right, int baseline,
		const char *text, uint32_t colour) {
	if (x >= right) {
		return x;
	}
	int width = (right - x) * 64;
	const char *at = text, *safe = text;
	int pen = 0, ellipsis = -1;
	while (*at && *at != '\n') {
		const char *start = at;
		pen += text_advance(text_character(&at));
		if (pen > width && start != text) {
			at = start;
			break;
		}
		if (ellipsis < 0) {
			ellipsis = text_advance(0x2026);
		}
		if (pen <= width - ellipsis || start == text) {
			safe = at;
		}
	}
	bool cut = *at != '\0';
	size_t length = (size_t)((cut ? safe : at) - text);
	return text_draw(picture, x, baseline, text, length, cut, colour);
}

#include <png.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef HAVE_JPEG
#include <jpeglib.h>
#endif

#include "encode.h"

/* Everything between setjmp() and a longjmp() out of libpng: what it changes
 * is in the stream and `line`, the caller's. `line` has room for a row as it is
 * given and, over it, as it is written. */
static bool encode(png_structp png, png_infop info, FILE *stream, uint32_t *line,
		void (*row)(uint32_t *out, int y, void *data), void *data,
		int width, int height, int level) {
	if (setjmp(png_jmpbuf(png)) != 0) {
		return false;
	}
	png_init_io(png, stream);
	png_set_compression_level(png, level);
	/* The one filter that does for both text and pictures, instead of trying
	 * all five on every row. */
	png_set_filter(png, PNG_FILTER_TYPE_BASE, PNG_FILTER_UP);
	png_set_IHDR(png, info, (png_uint_32)width, (png_uint_32)height, 8, PNG_COLOR_TYPE_RGB,
		PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	png_write_info(png, info);
#if defined(PNG_WRITE_FILLER_SUPPORTED) && defined(PNG_WRITE_BGR_SUPPORTED) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	png_set_bgr(png);
	png_set_filler(png, 0, PNG_FILLER_AFTER);
	for (int y = 0; y < height; y++) {
		row(line, y, data);
		png_write_row(png, (png_bytep)line);
	}
#else
	for (int y = 0; y < height; y++) {
		row(line, y, data);
		unsigned char *out = (unsigned char *)line;
		for (int x = 0; x < width; x++) {
			uint32_t pixel = line[x];
			out[x * 3] = (unsigned char)(pixel >> 16);
			out[x * 3 + 1] = (unsigned char)(pixel >> 8);
			out[x * 3 + 2] = (unsigned char)pixel;
		}
		png_write_row(png, out);
	}
#endif
	png_write_end(png, NULL);
	return true;
}

static bool png_write(FILE *stream, void (*row)(uint32_t *out, int y, void *data), void *data,
		int width, int height, int level) {
	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	png_infop info = png != NULL ? png_create_info_struct(png) : NULL;
	uint32_t *line = malloc((size_t)width * sizeof(*line));
	bool ok = info != NULL && line != NULL &&
		encode(png, info, stream, line, row, data, width, height, level);
	png_destroy_write_struct(&png, &info);
	free(line);
	return ok;
}

unsigned char *png_encode(void (*row)(uint32_t *out, int y, void *data), void *data,
		int width, int height, int level, size_t *size) {
	char *out = NULL;
	FILE *stream = open_memstream(&out, size);
	if (!stream) {
		return NULL;
	}
	bool ok = png_write(stream, row, data, width, height, level);
	if (fclose(stream) != 0 || !ok) {
		free(out);
		return NULL;
	}
	return (unsigned char *)out;
}

/* --- JPEG ------------------------------------------------------------------------ */

#ifdef HAVE_JPEG
struct jpeg_failure {
	struct jpeg_error_mgr base; /* first: libjpeg hands back a pointer to it */
	jmp_buf out;
};

static void jpeg_failed(j_common_ptr info) {
	struct jpeg_failure *failure = (struct jpeg_failure *)info->err;
	longjmp(failure->out, 1);
}

static void jpeg_silent(j_common_ptr info) {
}

/* As encode(): what changes after setjmp() is the caller's. */
static bool jpeg_write(struct jpeg_compress_struct *info, struct jpeg_failure *failure,
		uint32_t *line, void (*row)(uint32_t *out, int y, void *data), void *data,
		int width, int height, int quality, unsigned char **bytes, unsigned long *size) {
	if (setjmp(failure->out) != 0) {
		return false;
	}
	jpeg_create_compress(info);
	jpeg_mem_dest(info, bytes, size);
	info->image_width = (JDIMENSION)width;
	info->image_height = (JDIMENSION)height;
	info->input_components = 4;
	info->in_color_space = JCS_EXT_BGRX; /* 0xXXRRGGBB as it lies in memory */
	jpeg_set_defaults(info);
	jpeg_set_quality(info, quality, TRUE);
	/* Colour at full size: text in colour smears without it. */
	info->comp_info[0].h_samp_factor = info->comp_info[0].v_samp_factor = 1;
	jpeg_start_compress(info, TRUE);
	for (int y = 0; y < height; y++) {
		row(line, y, data);
		JSAMPROW out = (JSAMPROW)line;
		jpeg_write_scanlines(info, &out, 1);
	}
	jpeg_finish_compress(info);
	return true;
}

unsigned char *jpeg_encode(void (*row)(uint32_t *out, int y, void *data), void *data,
		int width, int height, int quality, size_t *size) {
	if (width > JPEG_MAX_DIMENSION || height > JPEG_MAX_DIMENSION) {
		return NULL;
	}
	struct jpeg_compress_struct info = {0};
	struct jpeg_failure failure;
	info.err = jpeg_std_error(&failure.base);
	failure.base.error_exit = jpeg_failed;
	failure.base.output_message = jpeg_silent;
	uint32_t *line = malloc((size_t)width * sizeof(*line));
	unsigned char *bytes = NULL;
	unsigned long length = 0;
	bool ok = line != NULL && jpeg_write(&info, &failure, line, row, data, width, height,
		quality, &bytes, &length);
	jpeg_destroy_compress(&info);
	free(line);
	if (!ok) {
		free(bytes);
		return NULL;
	}
	*size = length;
	return bytes;
}

bool jpeg_can(void) {
	return true;
}
#else
unsigned char *jpeg_encode(void (*row)(uint32_t *out, int y, void *data), void *data,
		int width, int height, int quality, size_t *size) {
	return NULL;
}

bool jpeg_can(void) {
	return false;
}
#endif

/* --- PDF ------------------------------------------------------------------------- */

/* Moves the compressed pixels of a PNG, which lie in pieces (its IDAT chunks),
 * together at its start; how many bytes they are. */
static size_t png_pixels(unsigned char *png, size_t size) {
	size_t used = 0;
	for (size_t at = 8; size - at >= 12;) {
		size_t length = (size_t)png[at] << 24 | (size_t)png[at + 1] << 16 |
			(size_t)png[at + 2] << 8 | png[at + 3];
		if (length > size - at - 12) {
			break;
		}
		if (memcmp(png + at + 4, "IDAT", 4) == 0) {
			memmove(png + used, png + at + 8, length);
			used += length;
		}
		at += length + 12;
	}
	return used;
}

unsigned char *pdf_encode(void (*row)(uint32_t *out, int y, void *data), void *data,
		int width, int height, int level, size_t *size) {
	double scale = 0.75, longest = width > height ? width : height;
	if (longest * scale > 14400) {
		scale = 14400 / longest; /* the largest page a reader has to take */
	}
	double page_width = width * scale, page_height = height * scale;
	char *out = NULL;
	size_t length = 0;
	FILE *pdf = open_memstream(&out, &length);
	if (pdf == NULL) {
		return NULL;
	}
	char content[128];
	int content_length = snprintf(content, sizeof(content), "q %.3f 0 0 %.3f 0 0 cm /I Do Q",
		page_width, page_height);
	long at[6] = {0};
	fprintf(pdf, "%%PDF-1.5\n%%\xe2\xe3\xcf\xd3\n");
	at[1] = ftell(pdf);
	fprintf(pdf, "1 0 obj\n<</Type/Catalog/Pages 2 0 R>>\nendobj\n");
	at[2] = ftell(pdf);
	fprintf(pdf, "2 0 obj\n<</Type/Pages/Kids[3 0 R]/Count 1>>\nendobj\n");
	at[3] = ftell(pdf);
	fprintf(pdf, "3 0 obj\n<</Type/Page/Parent 2 0 R/MediaBox[0 0 %.3f %.3f]"
		"/Resources<</XObject<</I 4 0 R>>>>/Contents 5 0 R>>\nendobj\n", page_width, page_height);
	at[4] = ftell(pdf);
	fprintf(pdf, "4 0 obj\n<</Type/XObject/Subtype/Image/Width %d/Height %d/ColorSpace/DeviceRGB"
		"/BitsPerComponent 8/Filter/FlateDecode/DecodeParms<</Predictor 15/Colors 3"
		"/BitsPerComponent 8/Columns %d>>/Length ", width, height, width);
	/* Write into the final allocation, compact the IDAT chunks there and
	 * fill the reserved length field before appending the other objects. */
	long field = ftell(pdf);
	fprintf(pdf, "%20d>>\nstream\n", 0);
	long start = ftell(pdf);
	if (field < 0 || start < 0 || !png_write(pdf, row, data, width, height, level) ||
			fflush(pdf) != 0 || length < (size_t)start) {
		fclose(pdf);
		free(out);
		return NULL;
	}
	size_t pixels = png_pixels((unsigned char *)out + start, length - (size_t)start);
	if (!pixels || fseek(pdf, field, SEEK_SET) || fprintf(pdf, "%20zu", pixels) != 20 ||
			fseek(pdf, start + (long)pixels, SEEK_SET)) {
		fclose(pdf);
		free(out);
		return NULL;
	}
	fprintf(pdf, "\nendstream\nendobj\n");
	at[5] = ftell(pdf);
	fprintf(pdf, "5 0 obj\n<</Length %d>>\nstream\n%s\nendstream\nendobj\n", content_length,
		content);
	long table = ftell(pdf);
	fprintf(pdf, "xref\n0 6\n0000000000 65535 f \n");
	for (int i = 1; i < 6; i++) {
		fprintf(pdf, "%010ld 00000 n \n", at[i]);
	}
	fprintf(pdf, "trailer\n<</Size 6/Root 1 0 R>>\nstartxref\n%ld\n%%%%EOF\n", table);
	bool ok = ferror(pdf) == 0;
	ok = fclose(pdf) == 0 && ok;
	if (!ok) {
		free(out);
		return NULL;
	}
	*size = length;
	return (unsigned char *)out;
}

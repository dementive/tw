#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/image.h"
#include "decode.h"

#ifdef HAVE_JPEG
#include <jpeglib.h>
#endif
#ifdef HAVE_WEBP
#include <webp/decode.h>
#include <webp/demux.h>
#endif
#ifdef HAVE_GIF
#include <gif_lib.h>
#endif
#ifdef HAVE_HEIF
#include <libheif/heif.h>
#endif
#ifdef HAVE_JXL
#include <jxl/decode.h>
#endif
#ifdef HAVE_RAW
#include <libraw/libraw.h>
#endif

enum {
	pixels_max = 400 * 1000 * 1000,       /* a picture bigger than this is refused */
	bytes_max = 1 << 30,                  /* frames and all */
	file_max = 512 << 20,
};

static void fail(char *error, size_t length, const char *format, ...) __attribute__((format(printf, 3, 4)));
static void fail(char *error, size_t length, const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(error, length, format, args);
	va_end(args);
}

void decoded_free(struct decoded *decoded) {
	free(decoded->pixels);
	decoded->pixels = NULL;
}

/* Room for the frames of a picture, which the caller fills. */
static bool allocate(struct decoded *d, int width, int height, int frames, char *error, size_t error_length) {
	if (width <= 0 || height <= 0 || frames <= 0 || (long long)width * height > pixels_max ||
			(long long)width * height * frames * 4 > bytes_max) {
		fail(error, error_length, "The picture is too big (%d x %d, %d frame%s)", width, height, frames,
			frames == 1 ? "" : "s");
		return false;
	}
	d->pixels = malloc((size_t)width * (size_t)height * (size_t)frames * 4);
	if (d->pixels == NULL) {
		fail(error, error_length, "Out of memory for a picture of %d x %d", width, height);
		return false;
	}
	d->width = width;
	d->height = height;
	d->frames = frames;
	return true;
}

static void alpha_scan(struct decoded *d) {
	size_t count = (size_t)d->width * (size_t)d->height * (size_t)d->frames;
	d->alpha = false;
	for (size_t i = 0; i < count; i++) {
		if ((d->pixels[i] >> 24) != 0xff) {
			d->alpha = true;
			return;
		}
	}
}

static unsigned char *read_file(const char *path, size_t *size, char *error, size_t error_length) {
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
	unsigned char *data = malloc((size_t)info.st_size);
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
	*size = used;
	return data;
}

/* --- Turning it upright ---------------------------------------------------------------------- */

void decode_orient(struct decoded *d, int orientation) {
	if (orientation <= 1 || orientation > 8 || d->pixels == NULL) {
		return;
	}
	int w = d->width, h = d->height;
	bool swap = orientation >= 5;
	int nw = swap ? h : w, nh = swap ? w : h;
	size_t frame = (size_t)w * (size_t)h;
	uint32_t *out = malloc(frame * (size_t)d->frames * 4);
	if (out == NULL) {
		return;
	}
	for (int f = 0; f < d->frames; f++) {
		const uint32_t *in = d->pixels + (size_t)f * frame;
		uint32_t *to = out + (size_t)f * frame;
		for (int y = 0; y < nh; y++) {
			for (int x = 0; x < nw; x++) {
				/* Where the upright pixel (x, y) is in the picture as stored. */
				int sx, sy;
				switch (orientation) {
				case 2: sx = w - 1 - x; sy = y; break;
				case 3: sx = w - 1 - x; sy = h - 1 - y; break;
				case 4: sx = x; sy = h - 1 - y; break;
				case 5: sx = y; sy = x; break;
				case 6: sx = y; sy = h - 1 - x; break;
				case 7: sx = w - 1 - y; sy = h - 1 - x; break;
				default: sx = w - 1 - y; sy = x; break; /* 8 */
				}
				to[(size_t)y * (size_t)nw + (size_t)x] = in[(size_t)sy * (size_t)w + (size_t)sx];
			}
		}
	}
	free(d->pixels);
	d->pixels = out;
	d->width = nw;
	d->height = nh;
}

/* --- PNG and what a command makes of it -------------------------------------------------------- */

static bool from_image(struct decoded *d, struct image *image, const char *format, char *error, size_t error_length) {
	if (image == NULL) {
		fail(error, error_length, "Not a picture it can read");
		return false;
	}
	/* The pixels are taken over; frames and delays are one. */
	d->pixels = image->pixels;
	d->width = image->width;
	d->height = image->height;
	d->frames = 1;
	snprintf(d->format, sizeof(d->format), "%s", format);
	free(image);
	return true;
}

/* Runs a program and takes what it writes. */
static unsigned char *command_output(char *const argv[], size_t *size) {
	int pipes[2];
	if (pipe2(pipes, O_CLOEXEC) != 0) {
		return NULL;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(pipes[0]);
		close(pipes[1]);
		return NULL;
	}
	if (pid == 0) {
		int null = open("/dev/null", O_RDWR);
		dup2(null, 0);
		dup2(null, 2);
		dup2(pipes[1], 1);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(pipes[1]);
	size_t used = 0, room = 1 << 20;
	unsigned char *data = malloc(room);
	for (;;) {
		if (data == NULL) {
			break;
		}
		if (used == room) {
			room *= 2;
			unsigned char *grown = room <= file_max ? realloc(data, room) : NULL;
			if (grown == NULL) {
				free(data);
				data = NULL;
				break;
			}
			data = grown;
		}
		ssize_t got = read(pipes[0], data + used, room - used);
		if (got <= 0) {
			break;
		}
		used += (size_t)got;
	}
	close(pipes[0]);
	int status = 0;
	waitpid(pid, &status, 0);
	if (data != NULL && (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || used == 0)) {
		free(data);
		data = NULL;
	}
	*size = used;
	return data;
}

static bool decode_png(const char *path, struct decoded *d, char *error, size_t error_length) {
	return from_image(d, image_load(path), "PNG", error, error_length);
}

static bool decode_svg(const char *path, struct decoded *d, char *error, size_t error_length) {
	size_t size;
	/* Drawn wide, so that zooming in still has pixels to show. */
	unsigned char *png = command_output((char *[]){"rsvg-convert", "-w", "2048", "-a", (char *)path, NULL}, &size);
	if (png == NULL) {
		fail(error, error_length, "Drawing an SVG needs rsvg-convert (librsvg), which did not produce a picture");
		return false;
	}
	bool ok = from_image(d, image_load_memory(png, size), "SVG", error, error_length);
	free(png);
	return ok;
}

/* Anything ffmpeg reads: the first picture of it, as PNG. */
static bool decode_ffmpeg(const char *path, struct decoded *d, const char *format, char *error, size_t error_length) {
	size_t size;
	unsigned char *png = command_output((char *[]){"ffmpeg", "-v", "error", "-i", (char *)path, "-frames:v", "1",
		"-f", "image2pipe", "-c:v", "png", "-", NULL}, &size);
	if (png == NULL) {
		fail(error, error_length, "Nothing here reads this picture (ffmpeg did not either)");
		return false;
	}
	bool ok = from_image(d, image_load_memory(png, size), format, error, error_length);
	free(png);
	return ok;
}

/* --- JPEG ---------------------------------------------------------------------------------------- */

#ifdef HAVE_JPEG
struct jpeg_trap {
	struct jpeg_error_mgr manager;
	jmp_buf jump;
	char message[JMSG_LENGTH_MAX];
};

static void jpeg_trap_exit(j_common_ptr cinfo) {
	struct jpeg_trap *trap = (struct jpeg_trap *)cinfo->err;
	(*cinfo->err->format_message)(cinfo, trap->message);
	longjmp(trap->jump, 1);
}

static void jpeg_trap_quiet(j_common_ptr cinfo, int level) {
	(void)cinfo;
	(void)level;
}

static bool decode_jpeg_memory(const unsigned char *data, size_t size, struct decoded *d, bool want_exif,
		char *error, size_t error_length) {
	struct jpeg_decompress_struct cinfo;
	struct jpeg_trap trap;
	cinfo.err = jpeg_std_error(&trap.manager);
	trap.manager.error_exit = jpeg_trap_exit;
	trap.manager.emit_message = jpeg_trap_quiet;
	trap.message[0] = '\0';
	if (setjmp(trap.jump) != 0) {
		jpeg_destroy_decompress(&cinfo);
		fail(error, error_length, "Not a JPEG it can read: %s", trap.message);
		decoded_free(d);
		return false;
	}
	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, data, (unsigned long)size);
	jpeg_save_markers(&cinfo, JPEG_APP0 + 1, 0xffff);
	jpeg_read_header(&cinfo, TRUE);
	if (want_exif) {
		for (jpeg_saved_marker_ptr marker = cinfo.marker_list; marker != NULL; marker = marker->next) {
			if (marker->marker == JPEG_APP0 + 1 && marker->data_length > 6 && exif_parse_block(marker->data, marker->data_length, &d->exif)) {
				break;
			}
		}
	}
	bool cmyk = cinfo.jpeg_color_space == JCS_CMYK || cinfo.jpeg_color_space == JCS_YCCK;
	cinfo.out_color_space = cmyk ? JCS_CMYK : JCS_EXT_BGRA;
	if (!allocate(d, (int)cinfo.image_width, (int)cinfo.image_height, 1, error, error_length)) {
		jpeg_destroy_decompress(&cinfo);
		return false;
	}
	jpeg_start_decompress(&cinfo);
	snprintf(d->depth, sizeof(d->depth), "%d bits", cinfo.data_precision);
	unsigned char *row = cmyk ? malloc((size_t)cinfo.output_width * 4) : NULL;
	while (cinfo.output_scanline < cinfo.output_height) {
		uint32_t *line = d->pixels + (size_t)cinfo.output_scanline * (size_t)d->width;
		if (!cmyk) {
			JSAMPROW rows[1] = {(JSAMPROW)line};
			jpeg_read_scanlines(&cinfo, rows, 1);
		} else if (row != NULL) {
			JSAMPROW rows[1] = {row};
			jpeg_read_scanlines(&cinfo, rows, 1);
			for (int x = 0; x < d->width; x++) {
				/* Adobe writes CMYK upside down: 255 is no ink. */
				unsigned c = row[x * 4], m = row[x * 4 + 1], y = row[x * 4 + 2], k = row[x * 4 + 3];
				line[x] = 0xffu << 24 | (c * k / 255) << 16 | (m * k / 255) << 8 | (y * k / 255);
			}
		}
	}
	free(row);
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);
	snprintf(d->format, sizeof(d->format), "JPEG");
	return true;
}

static bool decode_jpeg(const unsigned char *data, size_t size, struct decoded *d, char *error, size_t error_length) {
	if (!decode_jpeg_memory(data, size, d, true, error, error_length)) {
		return false;
	}
	decode_orient(d, d->exif.orientation);
	return true;
}
#endif

/* --- WebP ------------------------------------------------------------------------------------------ */

#ifdef HAVE_WEBP
static bool decode_webp(const unsigned char *data, size_t size, struct decoded *d, char *error, size_t error_length) {
	WebPBitstreamFeatures features;
	if (WebPGetFeatures(data, size, &features) != VP8_STATUS_OK) {
		fail(error, error_length, "Not a WebP it can read");
		return false;
	}
	snprintf(d->format, sizeof(d->format), features.has_animation ? "WebP (animated)" : "WebP");
	if (!features.has_animation) {
		int w, h;
		uint8_t *pixels = WebPDecodeBGRA(data, size, &w, &h);
		if (pixels == NULL) {
			fail(error, error_length, "The WebP is damaged");
			return false;
		}
		bool ok = allocate(d, w, h, 1, error, error_length);
		if (ok) {
			memcpy(d->pixels, pixels, (size_t)w * (size_t)h * 4);
		}
		WebPFree(pixels);
		return ok;
	}
	WebPAnimDecoderOptions options;
	WebPAnimDecoderOptionsInit(&options);
	options.color_mode = MODE_BGRA;
	WebPData wd = {data, size};
	WebPAnimDecoder *decoder = WebPAnimDecoderNew(&wd, &options);
	WebPAnimInfo info;
	if (decoder == NULL || !WebPAnimDecoderGetInfo(decoder, &info)) {
		WebPAnimDecoderDelete(decoder);
		fail(error, error_length, "The animated WebP is damaged");
		return false;
	}
	int frames = (int)info.frame_count < decode_frames_max ? (int)info.frame_count : decode_frames_max;
	if (!allocate(d, (int)info.canvas_width, (int)info.canvas_height, frames > 0 ? frames : 1, error, error_length)) {
		WebPAnimDecoderDelete(decoder);
		return false;
	}
	int previous = 0, count = 0;
	uint8_t *rgba;
	int timestamp;
	while (count < d->frames && WebPAnimDecoderGetNext(decoder, &rgba, &timestamp)) {
		memcpy(d->pixels + (size_t)count * (size_t)d->width * (size_t)d->height, rgba, (size_t)d->width * (size_t)d->height * 4);
		d->delays_ms[count] = timestamp - previous > 20 ? timestamp - previous : 100;
		previous = timestamp;
		count++;
	}
	d->frames = count > 0 ? count : 1;
	WebPAnimDecoderDelete(decoder);
	return true;
}
#endif

/* --- GIF -------------------------------------------------------------------------------------------- */

#ifdef HAVE_GIF
/* The row of the picture that row `n` of an interlaced one is. */
static int gif_row(int n, int height) {
	int rows1 = (height + 7) / 8, rows2 = (height + 3) / 8, rows3 = (height + 1) / 4;
	if (n < rows1) {
		return n * 8;
	}
	n -= rows1;
	if (n < rows2) {
		return 4 + n * 8;
	}
	n -= rows2;
	if (n < rows3) {
		return 2 + n * 4;
	}
	return 1 + (n - rows3) * 2;
}

static bool decode_gif(const char *path, struct decoded *d, char *error, size_t error_length) {
	int code = 0;
	GifFileType *gif = DGifOpenFileName(path, &code);
	if (gif == NULL || DGifSlurp(gif) != GIF_OK) {
		if (gif != NULL) {
			DGifCloseFile(gif, &code);
		}
		fail(error, error_length, "Not a GIF it can read");
		return false;
	}
	int w = gif->SWidth, h = gif->SHeight;
	int frames = gif->ImageCount < decode_frames_max ? gif->ImageCount : decode_frames_max;
	/* Frames that would not fit are left off the end. */
	while (frames > 1 && (long long)w * h * frames * 4 > bytes_max) {
		frames--;
	}
	if (frames < 1 || !allocate(d, w, h, frames, error, error_length)) {
		DGifCloseFile(gif, &code);
		if (frames < 1) {
			fail(error, error_length, "The GIF has no pictures");
		}
		return false;
	}
	size_t area = (size_t)w * (size_t)h;
	uint32_t *canvas = calloc(area, 4), *saved = malloc(area * 4);
	if (canvas == NULL || saved == NULL) {
		free(canvas);
		free(saved);
		DGifCloseFile(gif, &code);
		decoded_free(d);
		fail(error, error_length, "Out of memory");
		return false;
	}
	for (int i = 0; i < frames; i++) {
		SavedImage *image = &gif->SavedImages[i];
		GraphicsControlBlock control = {.DisposalMode = DISPOSAL_UNSPECIFIED, .DelayTime = 10, .TransparentColor = NO_TRANSPARENT_COLOR};
		DGifSavedExtensionToGCB(gif, i, &control);
		ColorMapObject *colours = image->ImageDesc.ColorMap != NULL ? image->ImageDesc.ColorMap : gif->SColorMap;
		int left = image->ImageDesc.Left, top = image->ImageDesc.Top;
		int iw = image->ImageDesc.Width, ih = image->ImageDesc.Height;
		if (control.DisposalMode == DISPOSE_PREVIOUS) {
			memcpy(saved, canvas, area * 4);
		}
		for (int y = 0; y < ih && image->RasterBits != NULL && colours != NULL; y++) {
			int row = image->ImageDesc.Interlace ? gif_row(y, ih) : y;
			if (top + row < 0 || top + row >= h) {
				continue;
			}
			for (int x = 0; x < iw; x++) {
				int index = image->RasterBits[(size_t)y * (size_t)iw + (size_t)x];
				if (index == control.TransparentColor || left + x < 0 || left + x >= w || index >= colours->ColorCount) {
					continue;
				}
				GifColorType c = colours->Colors[index];
				canvas[(size_t)(top + row) * (size_t)w + (size_t)(left + x)] = 0xffu << 24 | (uint32_t)c.Red << 16 | (uint32_t)c.Green << 8 | c.Blue;
			}
		}
		memcpy(d->pixels + (size_t)i * area, canvas, area * 4);
		int delay = control.DelayTime * 10;
		d->delays_ms[i] = delay < 20 ? 100 : delay;
		if (control.DisposalMode == DISPOSE_BACKGROUND) {
			for (int y = top; y < top + ih && y < h; y++) {
				for (int x = left; x < left + iw && x < w; x++) {
					if (y >= 0 && x >= 0) {
						canvas[(size_t)y * (size_t)w + (size_t)x] = 0;
					}
				}
			}
		} else if (control.DisposalMode == DISPOSE_PREVIOUS) {
			memcpy(canvas, saved, area * 4);
		}
	}
	free(canvas);
	free(saved);
	DGifCloseFile(gif, &code);
	snprintf(d->format, sizeof(d->format), frames > 1 ? "GIF (animated)" : "GIF");
	return true;
}
#endif

/* --- HEIC and AVIF --------------------------------------------------------------------------------- */

#ifdef HAVE_HEIF
static bool decode_heif(const char *path, struct decoded *d, char *error, size_t error_length) {
	heif_init(NULL);
	struct heif_context *context = heif_context_alloc();
	struct heif_image_handle *handle = NULL;
	struct heif_image *image = NULL;
	bool ok = false;
	struct heif_error status = heif_context_read_from_file(context, path, NULL);
	if (status.code == heif_error_Ok) {
		status = heif_context_get_primary_image_handle(context, &handle);
	}
	if (status.code != heif_error_Ok) {
		fail(error, error_length, "Not a HEIC or AVIF it can read: %s", status.message);
		goto out;
	}
	struct heif_decoding_options *options = heif_decoding_options_alloc();
	status = heif_decode_image(handle, &image, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, options);
	heif_decoding_options_free(options);
	if (status.code != heif_error_Ok || image == NULL) {
		fail(error, error_length, "Decoding it failed: %s", status.message);
		goto out;
	}
	int w = heif_image_get_width(image, heif_channel_interleaved), h = heif_image_get_height(image, heif_channel_interleaved);
	int stride;
	const uint8_t *plane = heif_image_get_plane_readonly(image, heif_channel_interleaved, &stride);
	if (plane == NULL || !allocate(d, w, h, 1, error, error_length)) {
		goto out;
	}
	for (int y = 0; y < h; y++) {
		const uint8_t *in = plane + (size_t)y * (size_t)stride;
		uint32_t *to = d->pixels + (size_t)y * (size_t)w;
		for (int x = 0; x < w; x++) {
			to[x] = (uint32_t)in[x * 4 + 3] << 24 | (uint32_t)in[x * 4] << 16 | (uint32_t)in[x * 4 + 1] << 8 | in[x * 4 + 2];
		}
	}
	int bits = heif_image_handle_get_luma_bits_per_pixel(handle);
	snprintf(d->depth, sizeof(d->depth), "%d bits", bits);
	heif_item_id ids[1];
	if (heif_image_handle_get_list_of_metadata_block_IDs(handle, "Exif", ids, 1) == 1) {
		size_t size = heif_image_handle_get_metadata_size(handle, ids[0]);
		unsigned char *block = size > 0 && size < (1 << 20) ? malloc(size) : NULL;
		if (block != NULL && heif_image_handle_get_metadata(handle, ids[0], block).code == heif_error_Ok) {
			exif_parse_block(block, size, &d->exif);
			d->exif.orientation = 1; /* the decoder has turned it */
		}
		free(block);
	}
	snprintf(d->format, sizeof(d->format), "HEIF");
	ok = true;
out:
	heif_image_release(image);
	heif_image_handle_release(handle);
	heif_context_free(context);
	return ok;
}
#endif

/* --- JPEG XL ------------------------------------------------------------------------------------------ */

#ifdef HAVE_JXL
static bool decode_jxl(const unsigned char *data, size_t size, struct decoded *d, char *error, size_t error_length) {
	JxlDecoder *decoder = JxlDecoderCreate(NULL);
	if (decoder == NULL) {
		fail(error, error_length, "Out of memory");
		return false;
	}
	JxlDecoderSubscribeEvents(decoder, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE);
	JxlDecoderSetInput(decoder, data, size);
	JxlDecoderCloseInput(decoder);
	JxlPixelFormat format = {4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
	uint8_t *rgba = NULL;
	size_t rgba_size = 0;
	int w = 0, h = 0;
	bool ok = false;
	for (;;) {
		JxlDecoderStatus status = JxlDecoderProcessInput(decoder);
		if (status == JXL_DEC_BASIC_INFO) {
			JxlBasicInfo info;
			if (JxlDecoderGetBasicInfo(decoder, &info) != JXL_DEC_SUCCESS) {
				break;
			}
			w = (int)info.xsize;
			h = (int)info.ysize;
			snprintf(d->depth, sizeof(d->depth), "%u bits", info.bits_per_sample);
		} else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
			if (w <= 0 || h <= 0 || (long long)w * h > pixels_max ||
					JxlDecoderImageOutBufferSize(decoder, &format, &rgba_size) != JXL_DEC_SUCCESS) {
				break;
			}
			rgba = malloc(rgba_size);
			if (rgba == NULL || JxlDecoderSetImageOutBuffer(decoder, &format, rgba, rgba_size) != JXL_DEC_SUCCESS) {
				break;
			}
		} else if (status == JXL_DEC_FULL_IMAGE) {
			ok = rgba != NULL && allocate(d, w, h, 1, error, error_length);
			if (ok) {
				for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
					d->pixels[i] = (uint32_t)rgba[i * 4 + 3] << 24 | (uint32_t)rgba[i * 4] << 16 |
						(uint32_t)rgba[i * 4 + 1] << 8 | rgba[i * 4 + 2];
				}
			}
			break;
		} else if (status == JXL_DEC_SUCCESS || status == JXL_DEC_ERROR || status == JXL_DEC_NEED_MORE_INPUT) {
			break;
		}
	}
	free(rgba);
	JxlDecoderDestroy(decoder);
	if (!ok && error[0] == '\0') {
		fail(error, error_length, "Not a JPEG XL it can read");
	}
	snprintf(d->format, sizeof(d->format), "JPEG XL");
	return ok;
}
#endif

/* --- Camera RAW -------------------------------------------------------------------------------------- */

#ifdef HAVE_RAW
static bool decode_raw(const char *path, struct decoded *d, char *error, size_t error_length) {
	libraw_data_t *raw = libraw_init(0);
	bool ok = false;
	if (raw == NULL) {
		fail(error, error_length, "Out of memory");
		return false;
	}
	if (libraw_open_file(raw, path) != LIBRAW_SUCCESS) {
		fail(error, error_length, "Not a camera file it can read");
		goto out;
	}
#ifdef HAVE_JPEG
	/* The picture the camera made of it, if it kept one that is not small. */
	if (libraw_unpack_thumb(raw) == LIBRAW_SUCCESS && raw->thumbnail.tformat == LIBRAW_THUMBNAIL_JPEG &&
			raw->thumbnail.twidth * raw->thumbnail.theight >= 1000000 &&
			decode_jpeg_memory((const unsigned char *)raw->thumbnail.thumb, raw->thumbnail.tlength, d, false, error, error_length)) {
		int flip = raw->sizes.flip;
		decode_orient(d, flip == 3 ? 3 : flip == 5 ? 8 : flip == 6 ? 6 : 1);
		snprintf(d->format, sizeof(d->format), "RAW (preview)");
		snprintf(d->exif.make, sizeof(d->exif.make), "%.47s", raw->idata.make);
		snprintf(d->exif.model, sizeof(d->exif.model), "%.63s", raw->idata.model);
		d->exif.aperture = raw->other.aperture;
		d->exif.exposure = raw->other.shutter;
		d->exif.focal = raw->other.focal_len;
		d->exif.iso = (int)raw->other.iso_speed;
		d->exif.any = true;
		ok = true;
		goto out;
	}
	error[0] = '\0';
#endif
	raw->params.half_size = 1;
	raw->params.output_bps = 8;
	if (libraw_unpack(raw) != LIBRAW_SUCCESS || libraw_dcraw_process(raw) != LIBRAW_SUCCESS) {
		fail(error, error_length, "Developing the camera file failed");
		goto out;
	}
	int status;
	libraw_processed_image_t *image = libraw_dcraw_make_mem_image(raw, &status);
	if (image == NULL || image->type != LIBRAW_IMAGE_BITMAP || image->colors != 3 || image->bits != 8) {
		fail(error, error_length, "Developing the camera file gave nothing");
		libraw_dcraw_clear_mem(image);
		goto out;
	}
	if (allocate(d, image->width, image->height, 1, error, error_length)) {
		for (size_t i = 0; i < (size_t)image->width * (size_t)image->height; i++) {
			d->pixels[i] = 0xffu << 24 | (uint32_t)image->data[i * 3] << 16 | (uint32_t)image->data[i * 3 + 1] << 8 | image->data[i * 3 + 2];
		}
		snprintf(d->format, sizeof(d->format), "RAW");
		ok = true;
	}
	libraw_dcraw_clear_mem(image);
out:
	libraw_close(raw);
	return ok;
}
#endif

/* --- Which --------------------------------------------------------------------------------------------- */

static const char *const raw_extensions[] = {"cr2", "cr3", "crw", "nef", "nrw", "arw", "srf", "sr2", "dng", "orf",
	"rw2", "raf", "pef", "srw", "x3f", "3fr", "erf", "kdc", "mrw", "mef", "mos", "raw", "iiq", "rwl", NULL};
static const char *const ffmpeg_extensions[] = {"bmp", "tif", "tiff", "ico", "tga", "dds", "jp2", "j2k", "pgm", "ppm",
	"pbm", "pam", "xpm", "qoi", "exr", "hdr", "psd", "pcx", "sgi", "xbm", "xwd", "dpx", "icns", NULL};

static const char *extension_of(const char *path) {
	const char *dot = strrchr(path, '.');
	return dot != NULL && strchr(dot, '/') == NULL ? dot + 1 : "";
}

static bool in_list(const char *const *list, const char *ext) {
	for (size_t i = 0; list[i] != NULL; i++) {
		if (strcasecmp(list[i], ext) == 0) {
			return true;
		}
	}
	return false;
}

bool decode_supported(const char *path) {
	const char *ext = extension_of(path);
	static const char *const own[] = {"png", "apng", "jpg", "jpeg", "jpe", "jfif", "webp", "gif", "heic", "heif",
		"avif", "avifs", "jxl", "svg", "svgz", NULL};
	return in_list(own, ext) || in_list(raw_extensions, ext) || in_list(ffmpeg_extensions, ext);
}

bool decode_file(const char *path, struct decoded *d, char *error, size_t error_length) {
	memset(d, 0, sizeof(*d));
	error[0] = '\0';
	unsigned char head[32] = {0};
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t got = fd >= 0 ? read(fd, head, sizeof(head)) : -1;
	if (fd >= 0) {
		close(fd);
	}
	if (got <= 0) {
		fail(error, error_length, got == 0 ? "The file is empty" : "Cannot read it: %s", strerror(errno));
		return false;
	}
	const char *ext = extension_of(path);
	bool ok = false, tried = false;
	if (got >= 8 && memcmp(head, "\x89PNG\r\n\x1a\n", 8) == 0) {
		ok = decode_png(path, d, error, error_length);
		tried = true;
	} else if (got >= 3 && head[0] == 0xff && head[1] == 0xd8 && head[2] == 0xff) {
#ifdef HAVE_JPEG
		size_t size;
		unsigned char *data = read_file(path, &size, error, error_length);
		ok = data != NULL && decode_jpeg(data, size, d, error, error_length);
		free(data);
#else
		fail(error, error_length, "This build has no JPEG support");
#endif
		tried = true;
	} else if (got >= 12 && memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WEBP", 4) == 0) {
#ifdef HAVE_WEBP
		size_t size;
		unsigned char *data = read_file(path, &size, error, error_length);
		ok = data != NULL && decode_webp(data, size, d, error, error_length);
		free(data);
#else
		fail(error, error_length, "This build has no WebP support");
#endif
		tried = true;
	} else if (got >= 6 && (memcmp(head, "GIF87a", 6) == 0 || memcmp(head, "GIF89a", 6) == 0)) {
#ifdef HAVE_GIF
		ok = decode_gif(path, d, error, error_length);
#else
		fail(error, error_length, "This build has no GIF support");
#endif
		tried = true;
	} else if (got >= 12 && memcmp(head + 4, "ftyp", 4) == 0 &&
			(memcmp(head + 8, "heic", 4) == 0 || memcmp(head + 8, "heix", 4) == 0 || memcmp(head + 8, "mif1", 4) == 0 ||
			memcmp(head + 8, "avif", 4) == 0 || memcmp(head + 8, "msf1", 4) == 0 || memcmp(head + 8, "heim", 4) == 0 ||
			memcmp(head + 8, "hevc", 4) == 0 || memcmp(head + 8, "avis", 4) == 0)) {
#ifdef HAVE_HEIF
		ok = decode_heif(path, d, error, error_length);
#else
		fail(error, error_length, "This build has no HEIC or AVIF support");
#endif
		tried = true;
	} else if ((got >= 2 && head[0] == 0xff && head[1] == 0x0a) || (got >= 12 && memcmp(head, "\0\0\0\fJXL \r\n\x87\n", 12) == 0)) {
#ifdef HAVE_JXL
		size_t size;
		unsigned char *data = read_file(path, &size, error, error_length);
		ok = data != NULL && decode_jxl(data, size, d, error, error_length);
		free(data);
#else
		fail(error, error_length, "This build has no JPEG XL support");
#endif
		tried = true;
	}
	if (!tried) {
		if (in_list(raw_extensions, ext)) {
#ifdef HAVE_RAW
			ok = decode_raw(path, d, error, error_length);
#else
			fail(error, error_length, "This build has no camera RAW support");
#endif
		} else if (strcasecmp(ext, "svg") == 0 || strcasecmp(ext, "svgz") == 0) {
			ok = decode_svg(path, d, error, error_length);
		} else {
			char label[24];
			snprintf(label, sizeof(label), "%s", ext[0] != '\0' ? ext : "picture");
			for (char *c = label; *c != '\0'; c++) {
				*c = (char)toupper((unsigned char)*c);
			}
			ok = decode_ffmpeg(path, d, label, error, error_length);
		}
	}
	if (!ok) {
		decoded_free(d);
		if (error[0] == '\0') {
			fail(error, error_length, "Not a picture it can read");
		}
		return false;
	}
	alpha_scan(d);
	if (d->frames < 1) {
		d->frames = 1;
	}
	if (d->frames == 1) {
		d->delays_ms[0] = 0;
	}
	return true;
}

#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../common/image.h"
#include "decode_parts.h"
#include "module.h"

#ifdef HAVE_JPEG
#include <jpeglib.h>
#endif
void decode_fail(char *error, size_t length, const char *format, ...) {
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
bool decode_allocate(struct decoded *d, int width, int height, int frames, char *error, size_t error_length) {
	if (width <= 0 || height <= 0 || frames <= 0 || (long long)width * height > pixels_max ||
			(long long)width * height * frames * 4 > bytes_max) {
		decode_fail(error, error_length, "The picture is too big (%d x %d, %d frame%s)", width, height, frames,
			frames == 1 ? "" : "s");
		return false;
	}
	d->pixels = malloc((size_t)width * (size_t)height * (size_t)frames * 4);
	if (d->pixels == NULL) {
		decode_fail(error, error_length, "Out of memory for a picture of %d x %d", width, height);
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

unsigned char *decode_read_file(const char *path, size_t *size, char *error, size_t error_length) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat info;
	if (fd < 0 || fstat(fd, &info) != 0) {
		decode_fail(error, error_length, "Cannot read it: %s", strerror(errno));
		if (fd >= 0) {
			close(fd);
		}
		return NULL;
	}
	if (info.st_size <= 0 || info.st_size > file_max) {
		decode_fail(error, error_length, info.st_size <= 0 ? "The file is empty" : "The file is too big");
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
		decode_fail(error, error_length, "Cannot read it");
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
		decode_fail(error, error_length, "Not a picture it can read");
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
		/* Goes with the reader that started it, whatever it was doing. */
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		signal(SIGPIPE, SIG_DFL);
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
	return from_image(d, image_load_within(path, pixels_max), "PNG", error, error_length);
}

static bool decode_svg(const char *path, struct decoded *d, char *error, size_t error_length) {
	size_t size;
	/* Drawn wide, so that zooming in still has pixels to show. */
	unsigned char *png = command_output((char *[]){"rsvg-convert", "-w", "2048", "-a", (char *)path, NULL}, &size);
	if (png == NULL) {
		decode_fail(error, error_length, "Drawing an SVG needs rsvg-convert (librsvg), which did not produce a picture");
		return false;
	}
	bool ok = from_image(d, image_load_memory(png, size, pixels_max), "SVG", error, error_length);
	free(png);
	return ok;
}

/* Anything ffmpeg reads: the first picture of it, as PNG. */
static bool decode_ffmpeg(const char *path, struct decoded *d, const char *format, char *error, size_t error_length) {
	size_t size;
	/* A file may be a playlist that names others, on the network too: only files are read. */
	unsigned char *png = command_output((char *[]){"ffmpeg", "-v", "error", "-nostdin", "-protocol_whitelist", "file",
		"-i", (char *)path, "-frames:v", "1",
		"-f", "image2pipe", "-c:v", "png", "-compression_level", "1", "-", NULL}, &size);
	if (png == NULL) {
		decode_fail(error, error_length, "Nothing here reads this picture (ffmpeg did not either)");
		return false;
	}
	bool ok = from_image(d, image_load_memory(png, size, pixels_max), format, error, error_length);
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

bool decode_jpeg_memory(const unsigned char *data, size_t size, struct decoded *d, bool want_exif,
		char *error, size_t error_length) {
	struct jpeg_decompress_struct cinfo;
	struct jpeg_trap trap;
	cinfo.err = jpeg_std_error(&trap.manager);
	trap.manager.error_exit = jpeg_trap_exit;
	trap.manager.emit_message = jpeg_trap_quiet;
	trap.message[0] = '\0';
	if (setjmp(trap.jump) != 0) {
		jpeg_destroy_decompress(&cinfo);
		decode_fail(error, error_length, "Not a JPEG it can read: %s", trap.message);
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
	if (!decode_allocate(d, (int)cinfo.image_width, (int)cinfo.image_height, 1, error, error_length)) {
		jpeg_destroy_decompress(&cinfo);
		return false;
	}
	jpeg_start_decompress(&cinfo);
	snprintf(d->depth, sizeof(d->depth), "%d bits", cinfo.data_precision);
	unsigned char *row = cmyk ? malloc((size_t)cinfo.output_width * 4) : NULL;
	if (cmyk && row == NULL) {
		jpeg_destroy_decompress(&cinfo);
		decoded_free(d);
		decode_fail(error, error_length, "Out of memory");
		return false;
	}
	while (cinfo.output_scanline < cinfo.output_height) {
		uint32_t *line = d->pixels + (size_t)cinfo.output_scanline * (size_t)d->width;
		if (!cmyk) {
			JSAMPROW rows[1] = {(JSAMPROW)line};
			jpeg_read_scanlines(&cinfo, rows, 1);
		} else {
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

/* --- Which --------------------------------------------------------------------------------------------- */

static const char *const raw_extensions[] = {"cr2", "cr3", "crw", "nef", "nrw", "arw", "srf", "sr2", "dng", "orf",
	"rw2", "raf", "pef", "srw", "x3f", "3fr", "erf", "kdc", "mrw", "mef", "mos", "raw", "iiq", "rwl", NULL};
static const char *const ffmpeg_extensions[] = {"bmp", "tif", "tiff", "ico", "tga", "dds", "jp2", "j2k", "pgm", "ppm",
	"pbm", "pam", "xpm", "qoi", "exr", "hdr", "psd", "pcx", "sgi", "xbm", "xwd", "dpx", "icns", NULL};

/* A format whose library is in a module of its own. */
__attribute__((unused)) /* by the formats that are built */
static bool decode_with(const char *module, const char *path, struct decoded *d, char *error, size_t error_length) {
	const struct decode_module *found = module_symbol(module, DECODE_MODULE, error, error_length);
	return found != NULL && found->decode(path, d, error, error_length);
}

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
		decode_fail(error, error_length, got == 0 ? "The file is empty" : "Cannot read it: %s", strerror(errno));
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
		unsigned char *data = decode_read_file(path, &size, error, error_length);
		ok = data != NULL && decode_jpeg(data, size, d, error, error_length);
		free(data);
#else
		decode_fail(error, error_length, "This build has no JPEG support");
#endif
		tried = true;
	} else if (got >= 12 && memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WEBP", 4) == 0) {
#ifdef HAVE_WEBP
		ok = decode_with("view-webp", path, d, error, error_length);
#else
		decode_fail(error, error_length, "This build has no WebP support");
#endif
		tried = true;
	} else if (got >= 6 && (memcmp(head, "GIF87a", 6) == 0 || memcmp(head, "GIF89a", 6) == 0)) {
#ifdef HAVE_GIF
		ok = decode_with("view-gif", path, d, error, error_length);
#else
		decode_fail(error, error_length, "This build has no GIF support");
#endif
		tried = true;
	} else if (got >= 12 && memcmp(head + 4, "ftyp", 4) == 0 &&
			(memcmp(head + 8, "heic", 4) == 0 || memcmp(head + 8, "heix", 4) == 0 || memcmp(head + 8, "mif1", 4) == 0 ||
			memcmp(head + 8, "avif", 4) == 0 || memcmp(head + 8, "msf1", 4) == 0 || memcmp(head + 8, "heim", 4) == 0 ||
			memcmp(head + 8, "hevc", 4) == 0 || memcmp(head + 8, "avis", 4) == 0)) {
#ifdef HAVE_HEIF
		ok = decode_with("view-heif", path, d, error, error_length);
#else
		decode_fail(error, error_length, "This build has no HEIC or AVIF support");
#endif
		tried = true;
	} else if ((got >= 2 && head[0] == 0xff && head[1] == 0x0a) || (got >= 12 && memcmp(head, "\0\0\0\fJXL \r\n\x87\n", 12) == 0)) {
		/* Through ffmpeg, not libjxl: that library changes name with every release, and
		 * one tw-view linked would keep all of it from starting after a system update. */
		ok = decode_ffmpeg(path, d, "JPEG XL", error, error_length);
		tried = true;
	}
	if (!tried) {
		if (in_list(raw_extensions, ext)) {
#ifdef HAVE_RAW
			ok = decode_with("view-raw", path, d, error, error_length);
#else
			decode_fail(error, error_length, "This build has no camera RAW support");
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
			decode_fail(error, error_length, "Not a picture it can read");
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

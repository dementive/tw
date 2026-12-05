/* Camera RAW pictures, with libraw.
 * A module of tw-view (module.h): loaded when such a file is opened. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libraw/libraw.h>

#include "decode_parts.h"

static bool decode_raw(const char *path, struct decoded *d, char *error, size_t error_length) {
	/* Its structures are read here, so it has to be the release they were
	 * built from, which its file name does not promise. */
	if (libraw_versionNumber() >> 8 != LIBRAW_VERSION >> 8) {
		decode_fail(error, error_length, "This format needs tw rebuilt: built for libraw %s, found %s",
			LIBRAW_VERSION_STR, libraw_version());
		return false;
	}
	libraw_data_t *raw = libraw_init(0);
	bool ok = false;
	if (raw == NULL) {
		decode_fail(error, error_length, "Out of memory");
		return false;
	}
	if (libraw_open_file(raw, path) != LIBRAW_SUCCESS) {
		decode_fail(error, error_length, "Not a camera file it can read");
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
		decode_fail(error, error_length, "Developing the camera file failed");
		goto out;
	}
	int status;
	libraw_processed_image_t *image = libraw_dcraw_make_mem_image(raw, &status);
	if (image == NULL || image->type != LIBRAW_IMAGE_BITMAP || image->colors != 3 || image->bits != 8) {
		decode_fail(error, error_length, "Developing the camera file gave nothing");
		libraw_dcraw_clear_mem(image);
		goto out;
	}
	if (decode_allocate(d, image->width, image->height, 1, error, error_length)) {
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


const struct decode_module tw_decode_module = {.decode = decode_raw};

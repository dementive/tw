/* HEIC and AVIF pictures, with libheif.
 * A module of tw-view (module.h): loaded when such a file is opened. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libheif/heif.h>

#include "decode_parts.h"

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
		decode_fail(error, error_length, "Not a HEIC or AVIF it can read: %s", status.message);
		goto out;
	}
	struct heif_decoding_options *options = heif_decoding_options_alloc();
	status = heif_decode_image(handle, &image, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, options);
	heif_decoding_options_free(options);
	if (status.code != heif_error_Ok || image == NULL) {
		decode_fail(error, error_length, "Decoding it failed: %s", status.message);
		goto out;
	}
	int w = heif_image_get_width(image, heif_channel_interleaved), h = heif_image_get_height(image, heif_channel_interleaved);
	int stride;
	const uint8_t *plane = heif_image_get_plane_readonly(image, heif_channel_interleaved, &stride);
	if (plane == NULL || !decode_allocate(d, w, h, 1, error, error_length)) {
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


const struct decode_module tw_decode_module = {.decode = decode_heif};

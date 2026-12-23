/* WebP pictures, still and animated, with libwebp.
 * A module of tw-view (module.h): loaded when such a file is opened. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <webp/decode.h>
#include <webp/demux.h>

#include "decode_parts.h"

static bool decode_webp(const unsigned char *data, size_t size, struct decoded *d, char *error, size_t error_length) {
	WebPBitstreamFeatures features;
	if (WebPGetFeatures(data, size, &features) != VP8_STATUS_OK) {
		decode_fail(error, error_length, "Not a WebP it can read");
		return false;
	}
	snprintf(d->format, sizeof(d->format), features.has_animation ? "WebP (animated)" : "WebP");
	if (!features.has_animation) {
		int w, h;
		uint8_t *pixels = WebPDecodeBGRA(data, size, &w, &h);
		if (pixels == NULL) {
			decode_fail(error, error_length, "The WebP is damaged");
			return false;
		}
		bool ok = decode_allocate(d, w, h, 1, error, error_length);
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
		decode_fail(error, error_length, "The animated WebP is damaged");
		return false;
	}
	int frames = info.frame_count < decode_frames_max ? (int)info.frame_count : decode_frames_max;
	/* Frames that would not fit are left off the end. */
	while (frames > 1 && (long long)info.canvas_width * info.canvas_height * frames * 4 > bytes_max) {
		frames--;
	}
	if (!decode_allocate(d, (int)info.canvas_width, (int)info.canvas_height, frames > 0 ? frames : 1, error, error_length)) {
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
	WebPAnimDecoderDelete(decoder);
	if (count == 0) {
		decode_fail(error, error_length, "The animated WebP is damaged");
		return false;
	}
	d->frames = count;
	return true;
}


static bool decode_webp_file(const char *path, struct decoded *d, char *error, size_t error_length) {
	size_t size;
	unsigned char *data = decode_read_file(path, &size, error, error_length);
	bool ok = data != NULL && decode_webp(data, size, d, error, error_length);
	free(data);
	return ok;
}

const struct decode_module tw_decode_module = {.decode = decode_webp_file};

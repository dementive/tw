/* GIF pictures and animations, with giflib.
 * A module of tw-view (module.h): loaded when such a file is opened. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gif_lib.h>

#include "decode_parts.h"

static bool decode_gif(const char *path, struct decoded *d, char *error, size_t error_length) {
	int code = 0;
	GifFileType *gif = DGifOpenFileName(path, &code);
	if (gif == NULL || DGifSlurp(gif) != GIF_OK) {
		if (gif != NULL) {
			DGifCloseFile(gif, &code);
		}
		decode_fail(error, error_length, "Not a GIF it can read");
		return false;
	}
	int w = gif->SWidth, h = gif->SHeight;
	int frames = gif->ImageCount < decode_frames_max ? gif->ImageCount : decode_frames_max;
	/* Frames that would not fit are left off the end. */
	while (frames > 1 && (long long)w * h * frames * 4 > bytes_max) {
		frames--;
	}
	if (frames < 1 || !decode_allocate(d, w, h, frames, error, error_length)) {
		DGifCloseFile(gif, &code);
		if (frames < 1) {
			decode_fail(error, error_length, "The GIF has no pictures");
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
		decode_fail(error, error_length, "Out of memory");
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
		/* (DGifSlurp has put the rows of an interlaced picture in order.) */
		for (int y = 0; y < ih && image->RasterBits != NULL && colours != NULL; y++) {
			if (top + y < 0 || top + y >= h) {
				continue;
			}
			for (int x = 0; x < iw; x++) {
				int index = image->RasterBits[(size_t)y * (size_t)iw + (size_t)x];
				if (index == control.TransparentColor || left + x < 0 || left + x >= w || index >= colours->ColorCount) {
					continue;
				}
				GifColorType c = colours->Colors[index];
				canvas[(size_t)(top + y) * (size_t)w + (size_t)(left + x)] = 0xffu << 24 | (uint32_t)c.Red << 16 | (uint32_t)c.Green << 8 | c.Blue;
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


const struct decode_module tw_decode_module = {.decode = decode_gif};

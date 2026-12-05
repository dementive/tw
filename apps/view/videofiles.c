/* Which files are videos or sound, and the loading of what plays them
 * (video.c, a module). */
#define _GNU_SOURCE
#include <string.h>
#include <strings.h>

#include "core.h"
#include "module.h"

static const char *const video_extensions[] = {"mp4", "m4v", "mkv", "webm", "mov", "avi", "ogv", "flv", "wmv", "mpg",
	"mpeg", "ts", "m2ts", "mts", "3gp", "3g2", "vob", "divx", "asf", "rm", "rmvb", "f4v", "gifv", NULL};
static const char *const audio_extensions[] = {"mp3", "flac", "ogg", "oga", "opus", "wav", "m4a", "aac", "wma", "aiff",
	"aif", "ape", "wv", "mka", "mid", "midi", "ac3", "dts", NULL};

static bool has_extension(const char *path, const char *const *list) {
	const char *dot = strrchr(path, '.');
	if (dot == NULL || strchr(dot, '/') != NULL) {
		return false;
	}
	for (size_t i = 0; list[i] != NULL; i++) {
		if (strcasecmp(dot + 1, list[i]) == 0) {
			return true;
		}
	}
	return false;
}

static int score(const char *path, const char *mime, const unsigned char *head, size_t head_length) {
	(void)head;
	(void)head_length;
	if (strncmp(mime, "video/", 6) == 0 || has_extension(path, video_extensions)) {
		return 100;
	}
	if (strncmp(mime, "audio/", 6) == 0 || has_extension(path, audio_extensions)) {
		return 95;
	}
	return 0;
}

static const struct renderer *load(char *error, size_t error_length) {
	return module_symbol("view-video", "tw_view_video", error, error_length);
}

const struct renderer renderer_video = {
	.name = "video",
	.score = score,
	.load = load,
};

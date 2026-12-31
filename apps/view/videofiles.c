/* Which files are videos or sound, and the loading of what plays them
 * (video.c, a module). */
#define _GNU_SOURCE
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <strings.h>

#include "mime.h"
#include "path.h"
#include "core.h"
#include "module.h"

static const char *const video_extensions[] = {"mp4", "m4v", "mkv", "webm", "mov", "avi", "ogv", "flv", "wmv", "mpg",
	"mpeg", "m2ts", "3gp", "3g2", "vob", "divx", "asf", "rm", "rmvb", "f4v", "gifv", NULL};
static const char *const audio_extensions[] = {"mp3", "flac", "ogg", "oga", "opus", "wav", "m4a", "aac", "wma", "aiff",
	"aif", "ape", "wv", "mka", "mid", "midi", "ac3", "dts", NULL};

/* TypeScript has the names of transport streams, and the MIME type guessed
 * from them. A stream shows itself: a sync byte at every packet of 188 bytes,
 * or of 192 with a timestamp before each. */
static const char *const shared_extensions[] = {"ts", "mts", NULL};

static bool transport_stream(const unsigned char *head, size_t length) {
	for (size_t packet = 188; packet <= 192; packet += 4) {
		size_t first = packet - 188;
		if (length > first + 2 * packet && head[first] == 0x47 && head[first + packet] == 0x47 &&
				head[first + 2 * packet] == 0x47) {
			return true;
		}
	}
	return false;
}

enum media_kind media_kind(const char *path, mode_t mode) {
	const char *ext = path_extension(path);
	if (extension_in(shared_extensions, ext)) {
		unsigned char head[4 + 2 * 192 + 1];
		int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
		if (fd < 0) {
			return MEDIA_NONE;
		}
		ssize_t got = read(fd, head, sizeof(head));
		close(fd);
		return got > 0 && transport_stream(head, (size_t)got) ? MEDIA_VIDEO : MEDIA_NONE;
	}
	if (extension_in(video_extensions, ext)) {
		return MEDIA_VIDEO;
	}
	const char *mime = mode != 0 ? mime_of_file(path, path_base(path), mode) : "application/octet-stream";
	if (strncmp(mime, "video/", 6) == 0) {
		return MEDIA_VIDEO;
	}
	if (strncmp(mime, "audio/", 6) == 0 || extension_in(audio_extensions, ext)) {
		return MEDIA_AUDIO;
	}
	return MEDIA_NONE;
}

static const struct renderer *load(char *error, size_t error_length) {
	return module_symbol("view-video", "tw_view_video_v2", error, error_length);
}

const struct renderer renderer_video = {
	.name = "video",
	.load = load,
};

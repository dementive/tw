#define _GNU_SOURCE
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <xf86drm.h>

#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>

#include "config.h"
#include "film.h"
#include "say.h"
#include "sound.h"

enum {
	/* Between key frames, and what a crash may cost. */
	fragment_us = film_fragment_us,
	clock_rate = 90000,    /* of the video's times */
	/* What goes through the filters to ready them has the times before this. */
	filters_start = clock_rate,
};

/* Who makes the video. */
enum way {
	WAY_PROCESSOR,
	WAY_VULKAN, /* NVIDIA's own driver, which has no VA-API to encode with */
	WAY_VAAPI,  /* Mesa's and Intel's */
};

static enum way way;
static int video_width, video_height;
static AVFormatContext *file;
static AVStream *video_stream, *sound_stream;
static AVCodecContext *video, *sound;
static AVPacket *packet;
static bool failed;
static bool still; /* the picture is the last one again */
static char error[256];

static int64_t start = -1, latest, last_key;
static int64_t *told;   /* film_tell() */
static int64_t whole;   /* how much of the file is known to be good */
static int64_t packets; /* in it */

/* On the card: the picture's device, the encoder's, and what turns the one's
 * pictures into the other's, made for pictures of one kind. */
static AVBufferRef *card, *coder;
static AVBufferRef *pictures;
static AVFilterGraph *graph;
static AVFilterContext *graph_in, *graph_out;
static struct film_picture kind;

/* By the processor. */
static struct SwsContext *scaler;
static AVFrame *canvas;

static AVFrame *sound_frame;
static int sound_filled;
static int64_t sound_count;

/* Has what is written put on the disk, beside everything else. */
static int disk = -1;
static pthread_t syncer;
static bool syncing;
static sem_t sync_wanted;
static bool sync_ends;

static bool fail(const char *format, ...) __attribute__((format(printf, 1, 2)));
static bool fail(const char *format, ...) {
	if (!failed) {
		va_list args;
		va_start(args, format);
		vsnprintf(error, sizeof(error), format, args);
		va_end(args);
		say("film: %s", error);
	}
	failed = true;
	return false;
}

void film_tell(int64_t *where) {
	told = where;
}

const char *film_error(void) {
	return error;
}

bool film_card(const char *device) {
	int fd = open(device, O_RDWR | O_CLOEXEC);
	drmVersion *driver = fd >= 0 ? drmGetVersion(fd) : NULL;
	bool found = driver != NULL;
	/* Vulkan is not so much as asked for on another card: that would wake the
	 * NVIDIA one of a laptop, whose screen this is not. */
	way = found && strcmp(driver->name, "nvidia-drm") == 0 ? WAY_VULKAN : WAY_VAAPI;
	drmFreeVersion(driver);
	if (fd >= 0) {
		close(fd);
	}
	return found;
}

/* --- The disk ----------------------------------------------------------------------- */

static void *sync_run(void *data) {
	for (;;) {
		while (sem_wait(&sync_wanted) != 0) {
		}
		if (__atomic_load_n(&sync_ends, __ATOMIC_ACQUIRE)) {
			return NULL;
		}
		fdatasync(disk);
	}
}

static void sync_end(void) {
	if (syncing) {
		__atomic_store_n(&sync_ends, true, __ATOMIC_RELEASE);
		sem_post(&sync_wanted);
		pthread_join(syncer, NULL);
		sem_destroy(&sync_wanted);
		syncing = false;
	}
}

static void sync_begin(const char *path) {
	disk = open(path, O_WRONLY | O_CLOEXEC);
	sync_ends = false;
	sem_init(&sync_wanted, 0, 0);
	syncing = disk >= 0 && pthread_create(&syncer, NULL, sync_run, NULL) == 0;
	if (!syncing) {
		sem_destroy(&sync_wanted);
	}
}

bool film_crowded(int least_mb) {
	struct statvfs drive;
	return disk >= 0 && fstatvfs(disk, &drive) == 0 &&
		(uint64_t)drive.f_bavail * drive.f_frsize < (uint64_t)least_mb << 20;
}

/* --- Packets -------------------------------------------------------------------------- */

/* The last picture encoded, kept until the next one says how long it is
 * shown. In a file of fragments that cannot be mended later: the muxer puts
 * what follows a fragment right after it, so one that ended with a picture of
 * a guessed length would have all after a screen that stood still too early. */
static AVPacket *held;
static int64_t fragment_start;

static bool written(int result) {
	if (result >= 0 && file->pb->error < 0) {
		result = file->pb->error;
	}
	return result >= 0 || fail("%s", av_err2str(result));
}

/* What there is so far becomes a fragment, which plays whatever happens to the
 * rest. */
static bool fragment_end(void) {
	if (!written(av_interleaved_write_frame(file, NULL)) || !written(av_write_frame(file, NULL))) {
		return false;
	}
	avio_flush(file->pb);
	if (!written(0)) {
		return false;
	}
	whole = avio_tell(file->pb);
	if (told != NULL) {
		*told = whole;
	}
	if (syncing) {
		sem_post(&sync_wanted);
	}
	return true;
}

static bool held_write(int64_t until) {
	if (held->size == 0) {
		return true;
	}
	held->duration = until - held->pts;
	held->stream_index = video_stream->index;
	av_packet_rescale_ts(held, (AVRational){1, clock_rate}, video_stream->time_base);
	packets++;
	return written(av_interleaved_write_frame(file, held));
}

/* Writes what an encoder has ready. */
static bool drain(AVCodecContext *from, AVStream *stream) {
	for (;;) {
		int result = avcodec_receive_packet(from, packet);
		if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
			return true;
		}
		if (result < 0) {
			return fail("the encoder failed: %s", av_err2str(result));
		}
		if (stream == video_stream) {
			packet->dts = packet->pts; /* the order is the same */
			if (!held_write(packet->pts)) {
				return false;
			}
			if (packet->pts - fragment_start >= (int64_t)fragment_us * clock_rate / 1000000) {
				fragment_start = packet->pts;
				if (!fragment_end()) {
					return false;
				}
			}
			/* A copy: Vulkan's encoder lends memory that goes with it, and the
			 * file may be written to after that. */
			av_packet_unref(held);
			if (av_new_packet(held, packet->size) < 0 || av_packet_copy_props(held, packet) < 0) {
				return fail("out of memory");
			}
			memcpy(held->data, packet->data, (size_t)packet->size);
			av_packet_unref(packet);
			continue;
		}
		packet->stream_index = stream->index;
		av_packet_rescale_ts(packet, from->time_base, stream->time_base);
		packets++;
		if (!written(av_interleaved_write_frame(file, packet))) {
			return false;
		}
	}
}

/* --- The encoders ----------------------------------------------------------------------- */

static const AVCodec *video_codec(void) {
	return avcodec_find_encoder_by_name(way == WAY_VULKAN ? "h264_vulkan" :
		way == WAY_VAAPI ? "h264_vaapi" : "libx264");
}

/* Opens the video's encoder, for frames of `frames` where the card's. It may be
 * opened anew within a file: with the same settings it goes on where the last
 * left off. */
static bool video_open(AVBufferRef *frames) {
	const AVCodec *codec = video_codec();
	if (codec == NULL) {
		return fail("this ffmpeg has no H.264 encoder for it");
	}
	/* Intel's newer cards have only the encoder their driver calls low
	 * power, which has to be asked for. */
	for (int low_power = 0; low_power <= (way == WAY_VAAPI); low_power++) {
		video = avcodec_alloc_context3(codec);
		if (video == NULL) {
			return fail("out of memory");
		}
		video->width = video_width;
		video->height = video_height;
		video->time_base = (AVRational){1, clock_rate};
		video->framerate = (AVRational){frames_per_second, 1};
		video->sample_aspect_ratio = (AVRational){1, 1};
		video->gop_size = frames_per_second * 60; /* key frames are asked for by the time */
		video->max_b_frames = 0;
		video->flags = AV_CODEC_FLAG_GLOBAL_HEADER;
		video->color_range = AVCOL_RANGE_MPEG;
		video->colorspace = AVCOL_SPC_BT709;
		video->color_primaries = AVCOL_PRI_BT709;
		video->color_trc = AVCOL_TRC_BT709;
		AVDictionary *options = NULL;
		if (way == WAY_PROCESSOR) {
			video->pix_fmt = AV_PIX_FMT_YUV420P;
			av_dict_set(&options, "preset", "veryfast", 0);
			/* Nothing is held back for later pictures, which on a screen that
			 * stands still may not come. */
			av_dict_set(&options, "tune", "zerolatency", 0);
			av_dict_set_int(&options, "crf", quality_processor, 0);
			av_dict_set(&options, "forced-idr", "1", 0);
		} else {
			video->pix_fmt = way == WAY_VULKAN ? AV_PIX_FMT_VULKAN : AV_PIX_FMT_VAAPI;
			video->hw_frames_ctx = av_buffer_ref(frames);
			av_dict_set(&options, "rc_mode", way == WAY_VULKAN ? "cqp" : "CQP", 0);
			av_dict_set_int(&options, "qp", quality_card, 0);
			if (way == WAY_VAAPI) {
				av_dict_set_int(&options, "low_power", low_power, 0);
			}
		}
		int result = avcodec_open2(video, codec, &options);
		av_dict_free(&options);
		if (result >= 0) {
			return true;
		}
		avcodec_free_context(&video);
		if (low_power == (way == WAY_VAAPI)) {
			return fail("%s does not open: %s", codec->name, av_err2str(result));
		}
	}
	return false;
}

static bool sound_open_encoder(void) {
	sound = avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_AAC));
	if (sound == NULL) {
		return fail("out of memory");
	}
	sound->sample_rate = sound_rate;
	sound->sample_fmt = AV_SAMPLE_FMT_FLTP;
	av_channel_layout_default(&sound->ch_layout, sound_channels);
	sound->time_base = (AVRational){1, sound_rate};
	sound->bit_rate = sound_bits;
	sound->flags = AV_CODEC_FLAG_GLOBAL_HEADER;
	int result = avcodec_open2(sound, NULL, NULL);
	sound_frame = av_frame_alloc();
	if (result < 0 || sound_frame == NULL) {
		return fail("no AAC encoder");
	}
	sound_frame->nb_samples = sound->frame_size;
	sound_frame->format = sound->sample_fmt;
	av_channel_layout_copy(&sound_frame->ch_layout, &sound->ch_layout);
	if (av_frame_get_buffer(sound_frame, 0) < 0) {
		return fail("out of memory");
	}
	sound_filled = 0;
	sound_count = 0;
	return true;
}

/* The file's beginning, once the video's encoder says what it makes. */
static bool file_begin(void) {
	if (video_stream != NULL) {
		return true;
	}
	video_stream = avformat_new_stream(file, NULL);
	if (video_stream == NULL ||
			avcodec_parameters_from_context(video_stream->codecpar, video) < 0) {
		return fail("out of memory");
	}
	video_stream->time_base = video->time_base;
	video_stream->avg_frame_rate = video->framerate;
	if (sound != NULL) {
		sound_stream = avformat_new_stream(file, NULL);
		if (sound_stream == NULL ||
				avcodec_parameters_from_context(sound_stream->codecpar, sound) < 0) {
			return fail("out of memory");
		}
		sound_stream->time_base = sound->time_base;
	}
	AVDictionary *options = NULL;
	av_dict_set(&options, "movflags", "+hybrid_fragmented+frag_custom", 0);
	av_dict_set_int(&options, "video_track_timescale", clock_rate, 0);
	int result = avformat_write_header(file, &options);
	av_dict_free(&options);
	return result >= 0 || fail("%s", av_err2str(result));
}

/* --- On the card -------------------------------------------------------------------------- */

static enum AVPixelFormat pixels_of(uint32_t format) {
	switch (format) {
	case DRM_FORMAT_XRGB8888:
	case DRM_FORMAT_ARGB8888:
		return AV_PIX_FMT_BGR0;
	case DRM_FORMAT_XBGR8888:
	case DRM_FORMAT_ABGR8888:
		return AV_PIX_FMT_RGB0;
	case DRM_FORMAT_XRGB2101010:
	case DRM_FORMAT_ARGB2101010:
		return AV_PIX_FMT_X2RGB10;
	case DRM_FORMAT_XBGR2101010:
	case DRM_FORMAT_ABGR2101010:
		return AV_PIX_FMT_X2BGR10;
	case DRM_FORMAT_RGB888:
		return AV_PIX_FMT_BGR24;
	case DRM_FORMAT_BGR888:
		return AV_PIX_FMT_RGB24;
	default:
		return AV_PIX_FMT_NONE;
	}
}

static bool same_kind(const struct film_picture *a, const struct film_picture *b) {
	return a->width == b->width && a->height == b->height && a->format == b->format &&
		a->white == b->white && memcmp(&a->part, &b->part, sizeof(a->part)) == 0;
}

static void graph_close(void) {
	avfilter_graph_free(&graph);
	graph_in = graph_out = NULL;
	av_buffer_unref(&pictures);
}

/* A shader for libplacebo that makes an HDR screen's values an ordinary one's:
 * through the PQ curve (SMPTE ST 2084) to light, white to 1, BT.2020's colours
 * to sRGB's, what is brighter or more colourful than those cut off, and the
 * power that undoes a screen's 2.2. Windows come out as they are without HDR;
 * libplacebo's own way takes white for 203 cd/m2, which tw lets one change. */
static const char ordinary_colors[] =
	"//!HOOK MAIN\n"
	"//!BIND HOOKED\n"
	"//!DESC tw-clip: HDR to an ordinary video\n"
	"vec4 hook() {\n"
	"	vec4 seen = HOOKED_tex(HOOKED_pos);\n"
	"	vec3 p = pow(clamp(seen.rgb, 0.0, 1.0), vec3(1.0 / 78.84375));\n"
	"	vec3 light = pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p),\n"
	"		vec3(1.0 / 0.1593017578125)) * 10000.0 / %d.0;\n"
	"	light = mat3(1.660491, -0.124550, -0.018151, -0.587641, 1.132900, -0.100579,\n"
	"		-0.072850, -0.008349, 1.118730) * light;\n"
	"	return vec4(pow(clamp(light, 0.0, 1.0), vec3(1.0 / 2.2)), seen.a);\n"
	"}\n";

/* A filter after `last`, with the encoder's device, and that shader if `white`
 * is more than 0. NULL if it cannot be. */
static AVFilterContext *filter_shader(AVFilterContext *last, const char *name, const char *settings,
		int white) {
	const AVFilter *filter = avfilter_get_by_name(name);
	AVFilterContext *made = filter != NULL ? avfilter_graph_alloc_filter(graph, filter, name) : NULL;
	if (made == NULL) {
		fail("this ffmpeg has no %s", name);
		return NULL;
	}
	made->hw_device_ctx = av_buffer_ref(coder);
	int result = 0;
	if (white > 0) {
		char shader[sizeof(ordinary_colors) + 16];
		int length = snprintf(shader, sizeof(shader), ordinary_colors, white);
		result = av_opt_set_bin(made, "custom_shader_bin", (const uint8_t *)shader, length,
			AV_OPT_SEARCH_CHILDREN);
	}
	if (result >= 0) {
		result = avfilter_init_str(made, settings);
	}
	if (result >= 0) {
		result = avfilter_link(last, 0, made, 0);
	}
	if (result < 0) {
		fail("%s: %s", name, av_err2str(result));
		return NULL;
	}
	return made;
}

static AVFilterContext *filter_add(AVFilterContext *last, const char *name, const char *settings) {
	return filter_shader(last, name, settings, 0);
}

/* What makes the encoder's frames of pictures like this one: the part of it, at
 * the video's size, in its colours, on the card. */
static bool graph_open(const struct film_picture *picture) {
	pictures = av_hwframe_ctx_alloc(card);
	if (pictures == NULL) {
		return fail("out of memory");
	}
	AVHWFramesContext *frames = (AVHWFramesContext *)pictures->data;
	frames->format = AV_PIX_FMT_DRM_PRIME;
	frames->sw_format = pixels_of(picture->format);
	frames->width = picture->width;
	frames->height = picture->height;
	int result = av_hwframe_ctx_init(pictures);
	graph = avfilter_graph_alloc();
	graph_in = graph != NULL ? avfilter_graph_alloc_filter(graph,
		avfilter_get_by_name("buffer"), "in") : NULL;
	AVBufferSrcParameters *source = av_buffersrc_parameters_alloc();
	if (result < 0 || graph_in == NULL || source == NULL) {
		av_free(source);
		return fail("the pictures' memory cannot be used: %s", av_err2str(result));
	}
	source->format = AV_PIX_FMT_DRM_PRIME;
	source->time_base = (AVRational){1, clock_rate};
	source->width = picture->width;
	source->height = picture->height;
	source->hw_frames_ctx = pictures;
	source->color_space = AVCOL_SPC_RGB;
	source->color_range = AVCOL_RANGE_JPEG;
	av_buffersrc_parameters_set(graph_in, source);
	av_free(source);
	result = avfilter_init_str(graph_in, NULL);
	if (result < 0) {
		return fail("buffer: %s", av_err2str(result));
	}

	const struct plan_box part = picture->part;
	struct plan_box to = plan_fit(part.width, part.height, video_width, video_height);
	char settings[512];
	AVFilterContext *last = filter_add(graph_in, "hwmap", "mode=read");
	/* Some of what follows would take the memory as it is, and fail to. */
	if (last != NULL) {
		last = filter_add(last, "format", way == WAY_VULKAN ? "vulkan" : "vaapi");
	}
	/* ffmpeg's libplacebo filter (9.1) takes blue for red in a picture that has
	 * blue first, as a screen's has. Turned round before it, which is right with
	 * that and without. */
	if (last != NULL && way == WAY_VULKAN && pixels_of(picture->format) == AV_PIX_FMT_BGR0) {
		last = filter_add(last, "scale_vulkan", "format=rgb0");
	}
	if (last != NULL && way == WAY_VULKAN) {
		snprintf(settings, sizeof(settings),
			"w=%d:h=%d:crop_x=%d:crop_y=%d:crop_w=%d:crop_h=%d:pos_x=%d:pos_y=%d:pos_w=%d:pos_h=%d:"
			"format=nv12:colorspace=bt709:color_primaries=bt709:color_trc=bt709:range=tv:"
			"fillcolor=black:upscaler=bilinear:downscaler=bilinear:dithering=none:peak_detect=0",
			video_width, video_height, part.x, part.y, part.width, part.height,
			to.x, to.y, to.width, to.height);
		last = filter_shader(last, "libplacebo", settings, picture->white);
	} else if (last != NULL) {
		if (part.width != picture->width || part.height != picture->height) {
			snprintf(settings, sizeof(settings), "%d:%d:%d:%d:exact=1",
				part.width, part.height, part.x, part.y);
			last = filter_add(last, "crop", settings);
		}
		snprintf(settings, sizeof(settings),
			"w=%d:h=%d:format=nv12:out_color_matrix=bt709:out_range=tv", to.width, to.height);
		last = last != NULL ? filter_add(last, "scale_vaapi", settings) : NULL;
		if (last != NULL && (to.width != video_width || to.height != video_height)) {
			snprintf(settings, sizeof(settings), "w=%d:h=%d:x=%d:y=%d:color=black",
				video_width, video_height, to.x, to.y);
			last = filter_add(last, "pad_vaapi", settings);
		}
	}
	graph_out = last != NULL ? filter_add(last, "buffersink", NULL) : NULL;
	if (graph_out == NULL) {
		return false;
	}
	result = avfilter_graph_config(graph, NULL);
	if (result < 0) {
		return fail("the card cannot make the video's pictures: %s", av_err2str(result));
	}
	kind = *picture;
	return true;
}

struct lent {
	AVDRMFrameDescriptor descriptor;
	void (*done)(void *data);
	void *data;
};

static void lent_back(void *opaque, uint8_t *data) {
	struct lent *lent = opaque;
	if (lent->done != NULL) {
		lent->done(lent->data);
	}
	free(lent);
}

static bool encode(AVFrame *frame);
static bool film_flush(void);

/* Encodes what the filters have ready. One of them (libplacebo) lets a picture
 * go only as the next one comes. */
static bool filters_drain(void) {
	for (;;) {
		AVFrame *made = av_frame_alloc();
		int result = made != NULL ? av_buffersink_get_frame(graph_out, made) : AVERROR(ENOMEM);
		if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
			av_frame_free(&made);
			return true;
		}
		if (result < 0) {
			av_frame_free(&made);
			return fail("the card could not take the picture: %s", av_err2str(result));
		}
		if (made->pts < filters_start) {
			/* One of no picture (film_warm()): what it is like is all it tells. */
			bool ok = video != NULL || (video_open(made->hw_frames_ctx) && file_begin());
			av_frame_free(&made);
			if (!ok) {
				return false;
			}
			continue;
		}
		made->pts -= filters_start;
		if (!encode(made)) {
			return false;
		}
	}
}

/* Puts the picture through the filters. */
static bool card_picture(const struct film_picture *picture, int64_t pts) {
	/* Frames made by one set of filters are not the next one's. */
	if ((graph != NULL && !same_kind(picture, &kind) && !film_flush()) ||
			(graph == NULL && !graph_open(picture))) {
		if (picture->done != NULL) {
			picture->done(picture->data);
		}
		return false;
	}
	struct lent *lent = calloc(1, sizeof(*lent));
	AVFrame *frame = av_frame_alloc();
	if (lent == NULL || frame == NULL) {
		free(lent);
		av_frame_free(&frame);
		if (picture->done != NULL) {
			picture->done(picture->data);
		}
		return fail("out of memory");
	}
	off_t size = lseek(picture->fd, 0, SEEK_END);
	lent->descriptor = (AVDRMFrameDescriptor){
		.nb_objects = 1,
		.objects = {{
			.fd = picture->fd,
			.size = size > 0 ? (size_t)size : (size_t)picture->stride * (size_t)picture->height,
			.format_modifier = picture->modifier,
		}},
		.nb_layers = 1,
		.layers = {{
			.format = picture->format,
			.nb_planes = 1,
			.planes = {{0, picture->offset, picture->stride}},
		}},
	};
	lent->done = picture->done;
	lent->data = picture->data;
	frame->format = AV_PIX_FMT_DRM_PRIME;
	frame->width = picture->width;
	frame->height = picture->height;
	frame->pts = pts;
	frame->hw_frames_ctx = av_buffer_ref(pictures);
	frame->data[0] = (uint8_t *)&lent->descriptor;
	frame->buf[0] = av_buffer_create(frame->data[0], sizeof(lent->descriptor), lent_back, lent, 0);
	frame->color_range = AVCOL_RANGE_JPEG;
	frame->colorspace = AVCOL_SPC_RGB;
	/* The screen's values are the video's: called sRGB they would be changed,
	 * if slightly, on the way. Those of a screen in HDR are by the time they
	 * are looked at (ordinary_colors). */
	frame->color_primaries = AVCOL_PRI_BT709;
	frame->color_trc = AVCOL_TRC_BT709;
	int result = av_buffersrc_add_frame(graph_in, frame);
	av_frame_free(&frame);
	return result >= 0 ? filters_drain() :
		fail("the card could not take the picture: %s", av_err2str(result));
}

/* --- By the processor ------------------------------------------------------------------------ */

static AVFrame *processor_frame(const struct film_picture *picture) {
	enum AVPixelFormat format = pixels_of(picture->format);
	const struct plan_box part = picture->part;
	struct plan_box to = plan_fit(part.width, part.height, video_width, video_height);
	if (canvas == NULL) {
		canvas = av_frame_alloc();
		if (canvas == NULL) {
			fail("out of memory");
			return NULL;
		}
		canvas->format = AV_PIX_FMT_YUV420P;
		canvas->width = video_width;
		canvas->height = video_height;
		if (av_frame_get_buffer(canvas, 0) < 0) {
			fail("out of memory");
			return NULL;
		}
	}
	if (scaler == NULL || !same_kind(picture, &kind)) {
		sws_freeContext(scaler);
		scaler = sws_alloc_context();
		if (scaler == NULL) {
			fail("out of memory");
			return NULL;
		}
		av_opt_set_int(scaler, "srcw", part.width, 0);
		av_opt_set_int(scaler, "srch", part.height, 0);
		av_opt_set_int(scaler, "src_format", format, 0);
		av_opt_set_int(scaler, "dstw", to.width, 0);
		av_opt_set_int(scaler, "dsth", to.height, 0);
		av_opt_set_int(scaler, "dst_format", AV_PIX_FMT_YUV420P, 0);
		av_opt_set_int(scaler, "sws_flags", SWS_BILINEAR, 0);
		const int *bt709 = sws_getCoefficients(SWS_CS_ITU709);
		if (sws_init_context(scaler, NULL, NULL) < 0 ||
				sws_setColorspaceDetails(scaler, bt709, 1, bt709, 0, 0, 1 << 16, 1 << 16) < 0) {
			fail("the pictures cannot be turned into a video's");
			return NULL;
		}
		kind = *picture;
	}
	/* The encoder may still be reading the last one. */
	if (av_frame_make_writable(canvas) < 0) {
		fail("out of memory");
		return NULL;
	}
	if (to.width != video_width || to.height != video_height) {
		ptrdiff_t strides[4] = {canvas->linesize[0], canvas->linesize[1], canvas->linesize[2]};
		av_image_fill_black(canvas->data, strides, AV_PIX_FMT_YUV420P, AVCOL_RANGE_MPEG,
			video_width, video_height);
	}
	int each = format == AV_PIX_FMT_RGB24 || format == AV_PIX_FMT_BGR24 ? 3 : 4;
	const uint8_t *from[4] = {(const uint8_t *)picture->pixels + picture->offset +
		(size_t)part.y * picture->stride + (size_t)part.x * (size_t)each};
	const int from_strides[4] = {(int)picture->stride};
	uint8_t *into[4] = {
		canvas->data[0] + to.y * canvas->linesize[0] + to.x,
		canvas->data[1] + to.y / 2 * canvas->linesize[1] + to.x / 2,
		canvas->data[2] + to.y / 2 * canvas->linesize[2] + to.x / 2,
	};
	if (sws_scale(scaler, from, from_strides, 0, part.height, into, canvas->linesize) < 0) {
		fail("the pictures cannot be turned into a video's");
		return NULL;
	}
	return av_frame_clone(canvas);
}

/* --- What the program calls -------------------------------------------------------------------- */

static void log_line(void *context, int level, const char *format, va_list args) {
	if (level <= AV_LOG_WARNING && verbose) {
		char line[512];
		vsnprintf(line, sizeof(line), format, args);
		line[strcspn(line, "\n")] = '\0';
		say("ffmpeg: %s", line);
	}
}

/* Everything but the file: what film_open() failed at half way too. */
static void let_go(void) {
	graph_close();
	avcodec_free_context(&video);
	avcodec_free_context(&sound);
	av_buffer_unref(&coder);
	av_buffer_unref(&card);
	sws_freeContext(scaler);
	scaler = NULL;
	av_frame_free(&canvas);
	av_frame_free(&sound_frame);
	av_packet_free(&packet);
	av_packet_free(&held);
	sync_end();
	if (disk >= 0) {
		close(disk);
		disk = -1;
	}
	if (file != NULL) {
		avio_closep(&file->pb);
		avformat_free_context(file);
		file = NULL;
	}
	video_stream = sound_stream = NULL;
	start = -1;
}

bool film_open(const char *path, const char *device, int width, int height, bool with) {
	av_log_set_callback(log_line);
	failed = false;
	whole = packets = 0;
	error[0] = '\0';
	video_width = width;
	video_height = height;
	if (device == NULL) {
		way = WAY_PROCESSOR;
	}
	char *url = NULL;
	int result = asprintf(&url, "file:%s", path) < 0 ? AVERROR(ENOMEM) :
		avformat_alloc_output_context2(&file, NULL, "mp4", url);
	if (result >= 0) {
		result = avio_open(&file->pb, url, AVIO_FLAG_READ_WRITE);
	}
	free(url);
	packet = av_packet_alloc();
	held = av_packet_alloc();
	fragment_start = 0;
	if (result < 0 || packet == NULL || held == NULL) {
		fail("%s", av_err2str(result));
	} else if (device != NULL) {
		result = av_hwdevice_ctx_create(&card, AV_HWDEVICE_TYPE_DRM, device, NULL, 0);
		if (result >= 0) {
			result = av_hwdevice_ctx_create_derived(&coder, way == WAY_VULKAN ?
				AV_HWDEVICE_TYPE_VULKAN : AV_HWDEVICE_TYPE_VAAPI, card, 0);
		}
		if (result < 0) {
			fail("the card cannot be used: %s", av_err2str(result));
		}
	}
	if (!failed && with) {
		sound_open_encoder();
	}
	/* The processor's encoder needs to know nothing of the pictures. */
	if (!failed && way == WAY_PROCESSOR && video_open(NULL)) {
		file_begin();
	}
	if (failed) {
		let_go();
		return false;
	}
	sync_begin(path);
	return true;
}

/* Gives the encoder a frame, which is let go of. */
static bool encode(AVFrame *frame) {
	bool key = last_key < 0 || (!still && frame->pts - last_key >= (int64_t)fragment_us * clock_rate / 1000000);
	if ((video == NULL && !video_open(frame->hw_frames_ctx)) || !file_begin()) {
		av_frame_free(&frame);
		return false;
	}
	last_key = key ? frame->pts : last_key;
	frame->duration = clock_rate / frames_per_second;
	frame->pict_type = key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
	int result = avcodec_send_frame(video, frame);
	av_frame_free(&frame);
	return result >= 0 ? drain(video, video_stream) :
		fail("the encoder failed: %s", av_err2str(result));
}

bool film_warm(const struct film_picture *picture) {
	if (picture->white > 0 && way != WAY_VULKAN) {
		return fail("a screen in HDR takes an NVIDIA card");
	}
	if (way == WAY_PROCESSOR) {
		return true;
	}
	/* The second pushes the first one out. */
	struct film_picture again = *picture;
	again.done = NULL;
	return card_picture(&again, 0) && card_picture(picture, 1) && video != NULL;
}

bool film_picture(const struct film_picture *picture, int64_t time, bool again) {
	if (failed) {
		if (picture->done != NULL) {
			picture->done(picture->data);
		}
		return false;
	}
	if (start < 0) {
		start = time;
		latest = last_key = -1;
	}
	still = again;
	int64_t pts = (time - start) * clock_rate / 1000000;
	/* A time already had: two pictures of one moment, the later a little on. */
	pts = pts > latest ? pts : latest + 1;
	if (way != WAY_PROCESSOR) {
		int64_t before = pts - clock_rate / frames_per_second;
		if (again && before > latest) {
			/* The one that pushes the next out of the filters. */
			struct film_picture twice = *picture;
			twice.done = NULL;
			if (!card_picture(&twice, filters_start + before)) {
				if (picture->done != NULL) {
					picture->done(picture->data);
				}
				return false;
			}
		}
		latest = pts;
		return card_picture(picture, filters_start + pts);
	}
	AVFrame *frame = processor_frame(picture);
	if (picture->done != NULL) {
		picture->done(picture->data);
	}
	if (frame == NULL) {
		return false;
	}
	latest = frame->pts = pts;
	return encode(frame);
}

/* Ends what the card has been given: its pictures are no longer read. */
static bool film_flush(void) {
	bool ok = !failed;
	if (graph != NULL) {
		ok = ok && av_buffersrc_add_frame(graph_in, NULL) >= 0 && filters_drain();
	}
	if (way != WAY_PROCESSOR && video != NULL) {
		ok = ok && avcodec_send_frame(video, NULL) >= 0 && drain(video, video_stream);
		avcodec_free_context(&video);
		last_key = -1; /* the next encoder begins with a key frame */
	}
	graph_close();
	return ok;
}

static bool sound_send(AVFrame *frame) {
	int result = avcodec_send_frame(sound, frame);
	if (result < 0) {
		return fail("the sound's encoder failed: %s", av_err2str(result));
	}
	return drain(sound, sound_stream);
}

bool film_sound(const int16_t *samples, size_t count) {
	if (failed || sound == NULL || video_stream == NULL) {
		return !failed;
	}
	for (size_t i = 0; i < count; i++) {
		if (sound_filled == 0 && av_frame_make_writable(sound_frame) < 0) {
			return fail("out of memory");
		}
		for (int c = 0; c < sound_channels; c++) {
			((float *)(void *)sound_frame->data[c])[sound_filled] =
				(float)samples[i * sound_channels + (size_t)c] / 32768;
		}
		if (++sound_filled == sound->frame_size) {
			sound_filled = 0;
			sound_frame->pts = sound_count;
			sound_count += sound->frame_size;
			if (!sound_send(sound_frame)) {
				return false;
			}
		}
	}
	return true;
}

/* The file's end replaces its beginning, which is what makes a file without an
 * end play: it is begun only with the room for it, some 16 bytes a packet. */
static bool end_fits(void) {
	return fallocate(disk, FALLOC_FL_KEEP_SIZE, whole, (off_t)(packets * 32 + 65536)) == 0 ||
		errno != ENOSPC || fail("%s", strerror(ENOSPC));
}

bool film_close(int64_t end) {
	/* The last picture stayed until the end. */
	int64_t until = start >= 0 ? (end - start) * clock_rate / 1000000 : 0;
	bool ok = way == WAY_PROCESSOR || film_flush();
	ok = ok && !failed && video_stream != NULL;
	if (ok && video != NULL) {
		ok = avcodec_send_frame(video, NULL) >= 0 && drain(video, video_stream);
	}
	if (ok && sound != NULL) {
		if (sound_filled > 0) {
			sound_frame->nb_samples = sound_filled;
			sound_frame->pts = sound_count;
			ok = sound_send(sound_frame);
		}
		ok = ok && sound_send(NULL);
	}
	ok = ok && held_write(until > held->pts ? until : held->pts + clock_rate / frames_per_second);
	bool cut = !ok; /* what a write that failed has left of a packet goes */
	if (ok && end_fits()) {
		/* From here on it is not to be cut: its index goes to its end. */
		if (told != NULL) {
			*told = -1;
		}
		int result = av_write_trailer(file);
		result = file->pb->error < 0 ? file->pb->error : result;
		ok = result >= 0 || fail("%s", av_err2str(result));
	}
	ok = ok && !failed;
	sync_end();
	/* Its last part too, before it is said to be saved; and no more room than
	 * it takes. */
	struct stat now;
	if (file != NULL) {
		avio_closep(&file->pb);
	}
	if (disk >= 0 && fstat(disk, &now) == 0 &&
			ftruncate(disk, cut && whole > 0 ? (off_t)whole : now.st_size) != 0) {
		say("film: the end could not be cut: %s", strerror(errno));
	}
	if (disk >= 0 && fsync(disk) != 0 && ok) {
		ok = fail("%s", strerror(errno));
	}
	let_go();
	return ok;
}

/*
 * tw-clip's parts that need no Wayland and no encoder, and what record.sh
 * needs to judge a recording:
 *
 *   record-test                    runs the tests
 *   record-test look <file> [<ms>:<x>,<y>=<rrggbb>]...
 *                                  decodes the file from end to end and
 *                                  prints "<w>x<h> <ms of video> ms <pictures>
 *                                  pictures, sound <ms of it> ms <hertz> hz"
 *                                  ("no sound"); fails where a picture shown
 *                                  at that time has another colour there
 *   record-test tone <hertz>       writes sound as pw-record does, as fast as
 *                                  it is heard, until nobody reads it
 */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>

#include "plan.h"

/* --- The parts ---------------------------------------------------------------- */

static bool same(struct plan_box box, int x, int y, int width, int height) {
	return box.x == x && box.y == y && box.width == width && box.height == height;
}

static void test_size(void) {
	int width, height;
	plan_size(2560, 1440, &width, &height);
	assert(width == 2560 && height == 1440);
	plan_size(641, 361, &width, &height);
	assert(width == 640 && height == 360);
	plan_size(1, 1, &width, &height);
	assert(width == 2 && height == 2);
	plan_size(7680, 4320, &width, &height);
	assert(width == 4096 && height == 2304);
	plan_size(100, 5000, &width, &height);
	assert(width == 80 && height == 4096);
	plan_size(INT32_MAX, 1, &width, &height);
	assert(width == 4096 && height == 2);

	assert(same(plan_fit(640, 360, 640, 360), 0, 0, 640, 360));
	assert(same(plan_fit(641, 361, 640, 360), 0, 0, 640, 360));
	assert(same(plan_fit(320, 360, 640, 360), 160, 0, 320, 360));
	assert(same(plan_fit(1280, 360, 640, 360), 0, 90, 640, 180));
	assert(same(plan_fit(1, 4000, 640, 360), 318, 0, 2, 360));

	assert(same(plan_clip((struct plan_box){10, 20, 30, 40}, 100, 100), 10, 20, 30, 40));
	assert(same(plan_clip((struct plan_box){-10, 90, 30, 40}, 100, 100), 0, 90, 20, 10));
	assert(plan_clip((struct plan_box){100, 0, 10, 10}, 100, 100).width == 0);
	assert(plan_clip((struct plan_box){INT32_MAX, 0, INT32_MAX, 10}, 100, 100).width == 0);
}

/* A screen shows a picture every `period`; how many are taken in a second when
 * the next is asked for a quarter of an interval early, as clip.c does. */
static int taken(double period) {
	int64_t interval = 1000000 / 60, due = 0, came = 0;
	int count = 0;
	for (int i = 0;; i++) {
		int64_t shown = (int64_t)(i * period);
		if (shown >= 1000000) {
			return count;
		}
		if (count == 0 || shown >= due - interval / 4) {
			came = shown;
			due = count == 0 ? came + interval : plan_due(due, came, interval);
			count++;
		}
	}
}

static void test_due(void) {
	const double rates[] = {60, 59.94, 120, 144, 165, 240, 255};
	for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
		int count = taken(1000000 / rates[i]);
		assert(count >= 59 && count <= 61);
	}
	assert(abs(taken(1000000 / 30.0) - 30) <= 1); /* no more than are shown */
	assert(plan_due(1000, 900000, 100) == 900100); /* what stood still is not made up for */
}

static void test_sound(void) {
	assert(plan_sound(1000, 990, 100) == 990);
	assert(plan_sound(980, 990, 100) == 990);
	assert(plan_sound(2000, 990, 100) == 2000);
	assert(plan_sound(500, 990, 100) == 500);
}

static void test_corner(void) {
	assert(plan_corner((struct plan_box){100, 100, 200, 200}, 1280, 720, 40) == 0);
	assert(plan_corner((struct plan_box){640, 0, 640, 720}, 1280, 720, 40) == 1);
	assert(plan_corner((struct plan_box){0, 0, 1280, 600}, 1280, 720, 40) == 2);
	assert(plan_corner((struct plan_box){30, 0, 1250, 720}, 1280, 720, 40) == -1);
	assert(plan_corner((struct plan_box){0, 0, 1280, 720}, 1280, 720, 40) == -1);
}

static void test_choice(void) {
	struct plan_choice choice;
	assert(plan_choice("region DP-1 10 20 300 200\n", &choice) && !choice.window &&
		strcmp(choice.output, "DP-1") == 0 && same(choice.box, 10, 20, 300, 200));
	assert(plan_choice("window 7 HDMI-A-1 -5 0 640 720\n", &choice) && choice.window &&
		choice.id == 7 && strcmp(choice.output, "HDMI-A-1") == 0 &&
		same(choice.box, -5, 0, 640, 720));
	char line[choice_line_max];
	for (uint32_t id = 0; id < 2; id++) {
		assert(choice_format(line, id, "DP-2", (struct plan_box){-8, 2, 64, 120}) > 0);
		assert(plan_choice(line, &choice) && choice.window == (id != 0) && choice.id == id &&
			strcmp(choice.output, "DP-2") == 0 && same(choice.box, -8, 2, 64, 120));
	}
	const char *wrong[] = {"", "\n", "region", "region DP-1 1 2 3", "region DP-1 1 2 3 4 5",
		"region DP-1 1 2 0 4", "region DP-1 1 2 3 -4", "window DP-1 1 2 3 4", "cancelled"};
	for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
		assert(!plan_choice(wrong[i], &choice));
	}
}

/* --- A recording ---------------------------------------------------------------- */

struct spot {
	int64_t ms;
	int x, y;
	unsigned color;
	unsigned found;
	bool seen;
};

static int channel(double value) {
	return value < 0 ? 0 : value > 255 ? 255 : (int)lround(value);
}

/* As a player turns it into a screen's: BT.709, the video's range. */
static unsigned color_at(const AVFrame *frame, int x, int y) {
	bool pairs = frame->format == AV_PIX_FMT_NV12;
	int half = y / 2;
	double luma = 1.164384 * (frame->data[0][y * frame->linesize[0] + x] - 16);
	double u = (pairs ? frame->data[1][half * frame->linesize[1] + x / 2 * 2] :
		frame->data[1][half * frame->linesize[1] + x / 2]) - 128.0;
	double v = (pairs ? frame->data[1][half * frame->linesize[1] + x / 2 * 2 + 1] :
		frame->data[2][half * frame->linesize[2] + x / 2]) - 128.0;
	return (unsigned)channel(luma + 1.792741 * v) << 16 |
		(unsigned)channel(luma - 0.213249 * u - 0.532909 * v) << 8 |
		(unsigned)channel(luma + 2.112402 * u);
}

static bool near(unsigned a, unsigned b) {
	for (int shift = 0; shift < 24; shift += 8) {
		if (abs((int)(a >> shift & 0xff) - (int)(b >> shift & 0xff)) > 10) {
			return false;
		}
	}
	return true;
}

static struct spot spots[32];
static size_t spot_count;

static AVCodecContext *decoder(AVFormatContext *file, enum AVMediaType type, int *index) {
	const AVCodec *codec = NULL;
	*index = av_find_best_stream(file, type, -1, -1, &codec, 0);
	if (*index < 0) {
		return NULL;
	}
	AVCodecContext *context = avcodec_alloc_context3(codec);
	assert(avcodec_parameters_to_context(context, file->streams[*index]->codecpar) >= 0);
	context->err_recognition = AV_EF_EXPLODE;
	assert(avcodec_open2(context, codec, NULL) >= 0);
	return context;
}

static int look(const char *path) {
	AVFormatContext *file = NULL;
	av_log_set_level(AV_LOG_QUIET);
	if (avformat_open_input(&file, path, NULL, NULL) < 0 ||
			avformat_find_stream_info(file, NULL) < 0) {
		printf("not a video\n");
		return 1;
	}
	int video_index, sound_index;
	AVCodecContext *video = decoder(file, AVMEDIA_TYPE_VIDEO, &video_index);
	AVCodecContext *sound = decoder(file, AVMEDIA_TYPE_AUDIO, &sound_index);
	assert(video != NULL && video->codec_id == AV_CODEC_ID_H264);
	assert(video->colorspace == AVCOL_SPC_BT709 && video->color_range == AVCOL_RANGE_MPEG);
	AVPacket *packet = av_packet_alloc();
	AVFrame *frame = av_frame_alloc();
	int64_t pictures = 0, last = -1, end = 0, samples = 0, periods = 0, up = 0, at = 0;
	static int64_t lengths[4800]; /* how many of the tone's periods last so many samples */
	float before = 0;
	for (bool more = true; more;) {
		int result = av_read_frame(file, packet);
		more = result >= 0;
		for (int side = 0; side < 2; side++) {
			AVCodecContext *context = side == 0 ? video : sound;
			int index = side == 0 ? video_index : sound_index;
			if (context == NULL || (more && packet->stream_index != index)) {
				continue;
			}
			if (avcodec_send_packet(context, more ? packet : NULL) < 0) {
				printf("broken after %lld ms\n", (long long)last);
				exit(1);
			}
			while (avcodec_receive_frame(context, frame) >= 0) {
				if (side == 1) {
					const float *wave = (const float *)(const void *)frame->data[0];
					for (int i = 0; i < frame->nb_samples; i++) {
						if (fabsf(wave[i]) > 0.01f) { /* silence is not quite that */
							if (before < 0 && wave[i] > 0) {
								if (at + i - up < 4800) {
									lengths[at + i - up]++;
									periods++;
								}
								up = at + i;
							}
							before = wave[i];
						}
					}
					samples += frame->nb_samples;
					at = samples;
					continue;
				}
				int64_t ms = av_rescale_q(frame->pts, file->streams[index]->time_base,
					(AVRational){1, 1000});
				if (pictures > 0 && ms < last) {
					printf("backwards at %lld ms\n", (long long)ms);
					exit(1);
				}
				last = ms;
				end = ms + av_rescale_q(frame->duration, file->streams[index]->time_base,
					(AVRational){1, 1000});
				pictures++;
				/* What is shown at a time is the last picture before it. */
				for (size_t i = 0; i < spot_count; i++) {
					if (ms <= spots[i].ms && spots[i].x < frame->width && spots[i].y < frame->height) {
						spots[i].found = color_at(frame, spots[i].x, spots[i].y);
						spots[i].seen = true;
					}
				}
			}
		}
		av_packet_unref(packet);
	}
	printf("%dx%d %lld ms %lld pictures, ", video->width, video->height, (long long)end,
		(long long)pictures);
	/* The middle one of the periods: a machine too busy to play the tone
	 * without a gap plays the right one still. */
	int64_t middle = 0;
	for (int64_t seen = 0; periods > 100 && middle < 4800 && seen <= periods / 2;) {
		seen += lengths[middle++];
	}
	if (sound == NULL) {
		printf("no sound\n");
	} else {
		printf("sound %lld ms %lld hz\n", (long long)(samples * 1000 / sound->sample_rate),
			middle > 1 ? (long long)(sound->sample_rate / (middle - 1)) : 0);
	}
	fflush(stdout);
	int wrong = 0;
	for (size_t i = 0; i < spot_count; i++) {
		if (!spots[i].seen || !near(spots[i].found, spots[i].color)) {
			printf("at %lld ms %d,%d is %06x, not %06x\n", (long long)spots[i].ms, spots[i].x,
				spots[i].y, spots[i].found, spots[i].color);
			wrong = 1;
		}
	}
	av_frame_free(&frame);
	av_packet_free(&packet);
	avcodec_free_context(&video);
	avcodec_free_context(&sound);
	avformat_close_input(&file);
	return wrong;
}

static int tone(double hertz) {
	enum { block = 960 }; /* 20 ms */
	int16_t samples[block][2];
	struct timespec next;
	signal(SIGPIPE, SIG_DFL);
	clock_gettime(CLOCK_MONOTONIC, &next);
	for (int64_t at = 0;;) {
		for (int i = 0; i < block; i++, at++) {
			samples[i][0] = samples[i][1] =
				(int16_t)lround(8000 * sin(2 * 3.14159265358979 * hertz * (double)at / 48000));
		}
		next.tv_nsec += 20000000;
		if (next.tv_nsec >= 1000000000) {
			next.tv_nsec -= 1000000000;
			next.tv_sec++;
		}
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
		if (write(STDOUT_FILENO, samples, sizeof(samples)) != (ssize_t)sizeof(samples)) {
			return 0;
		}
	}
}

int main(int argc, char *argv[]) {
	if (argc == 3 && strcmp(argv[1], "tone") == 0) {
		return tone(atof(argv[2]));
	}
	if (argc >= 3 && strcmp(argv[1], "look") == 0) {
		for (int i = 3; i < argc; i++) {
			struct spot *spot = &spots[spot_count++];
			long long ms;
			assert(spot_count <= sizeof(spots) / sizeof(spots[0]));
			assert(sscanf(argv[i], "%lld:%d,%d=%x", &ms, &spot->x, &spot->y, &spot->color) == 4);
			spot->ms = ms;
		}
		return look(argv[2]);
	}
	test_size();
	test_due();
	test_sound();
	test_corner();
	test_choice();
	printf("ok\n");
	return 0;
}

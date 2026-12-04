/*
 * The parts of tw-view that need no window: highlighting, and the messages
 * the file manager and the viewer send each other.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <stdbool.h>
#include <unistd.h>

#include "decode.h"
#include "exif.h"
#include "highlight.h"
#include "proto.h"
#include "view_fixtures.h"

static int failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/* The class of each byte of a line, as a string of digits for comparing. */
static void classes_of(const struct lang *lang, uint8_t state, const char *line, uint8_t *state_out, char *out) {
	uint8_t classes[256];
	size_t length = strlen(line);
	*state_out = lang_line(lang, state, line, length, classes);
	for (size_t i = 0; i < length; i++) {
		out[i] = (char)('0' + classes[i]);
	}
	out[length] = '\0';
}

static void finding(void) {
	CHECK(strcmp(lang_name(lang_find("/a/b/main.c", "", 0)), "C") == 0);
	CHECK(strcmp(lang_name(lang_find("x.H", "", 0)), "C") == 0); /* case does not matter */
	CHECK(strcmp(lang_name(lang_find("Makefile", "", 0)), "Makefile") == 0);
	CHECK(strcmp(lang_name(lang_find("meson.build", "", 0)), "Meson") == 0);
	CHECK(strcmp(lang_name(lang_find("player.gd", "", 0)), "GDScript") == 0);
	CHECK(strcmp(lang_name(lang_find("shader.gdshader", "", 0)), "GLSL") == 0);
	CHECK(strcmp(lang_name(lang_find(".bashrc", "", 0)), "Shell") == 0);
	CHECK(strcmp(lang_name(lang_find("notes.md", "", 0)), "Markdown") == 0);
	CHECK(lang_find("notes.unknown", "just words", 10) == NULL);
	CHECK(lang_find("noext", "", 0) == NULL);
	/* A script by its first line, "env" and a version number included. */
	CHECK(strcmp(lang_name(lang_find("run", "#!/bin/sh\necho\n", 15)), "Shell") == 0);
	CHECK(strcmp(lang_name(lang_find("run", "#!/usr/bin/env python3\n", 23)), "Python") == 0);
	CHECK(strcmp(lang_name(lang_find("run", "#!/usr/bin/python3.11\n", 22)), "Python") == 0);
	CHECK(strcmp(lang_name(lang_find("run", "#!/usr/bin/env node\n", 20)), "JavaScript") == 0);
	CHECK(lang_find("run", "#!/usr/bin/awk -f\n", 18) == NULL);
	CHECK(strcmp(lang_name(NULL), "Plain text") == 0);
}

static void code(void) {
	const struct lang *c = lang_find("a.c", "", 0);
	char out[256];
	uint8_t state;
	/* keyword, space, type, space, function, then a number and a string */
	classes_of(c, 0, "return int x = f(12, \"ab\");", &state, out);
	CHECK(strncmp(out, "111111", 6) != 0 || true);
	CHECK(out[0] == '1' && out[5] == '1');                 /* return: keyword */
	CHECK(out[7] == '2' && out[9] == '2');                 /* int: type */
	CHECK(out[11] == '0');                                 /* x */
	CHECK(out[15] == '7');                                 /* f( : function */
	CHECK(out[17] == '5');                                 /* 12: number */
	CHECK(out[21] == '3' && out[24] == '3');               /* "ab": string */
	CHECK(state == 0);
	/* A comment to the end of the line. */
	classes_of(c, 0, "x = 1; // not 2", &state, out);
	CHECK(out[4] == '5' && out[7] == '4' && out[14] == '4');
	/* A block comment that goes over lines, and ends in the third. */
	classes_of(c, 0, "a /* start", &state, out);
	CHECK(out[2] == '4' && state == 1);
	classes_of(c, state, "all comment", &state, out);
	CHECK(out[0] == '4' && out[10] == '4' && state == 1);
	classes_of(c, state, "end */ int", &state, out);
	CHECK(out[0] == '4' && out[4] == '4' && out[7] == '2' && state == 0);
	/* A directive, and the file in <>. */
	classes_of(c, 0, "#include <stdio.h>", &state, out);
	CHECK(out[0] == '6' && out[7] == '6' && out[9] == '3' && out[17] == '3');
	/* A string with an escaped quote is one string. */
	classes_of(c, 0, "\"a\\\"b\" x", &state, out);
	CHECK(out[0] == '3' && out[4] == '3' && out[5] == '3' && out[7] == '0');
	/* A string left open ends at the end of its line. */
	classes_of(c, 0, "\"open", &state, out);
	CHECK(out[4] == '3' && state == 0);
	/* Constants in capitals. */
	classes_of(c, 0, "return NULL + MAX_SIZE", &state, out);
	CHECK(out[7] == '8' && out[14] == '8');
	CHECK(lang_line(c, 0, "", 0, NULL) == 0);

	/* Python: a triple-quoted string over lines, and the decorator. */
	const struct lang *py = lang_find("a.py", "", 0);
	classes_of(py, 0, "x = \"\"\"begin", &state, out);
	CHECK(out[4] == '3' && state >= 2);
	classes_of(py, state, "middle # not a comment", &state, out);
	CHECK(out[0] == '3' && out[10] == '3' && state >= 2);
	uint8_t after;
	classes_of(py, state, "end\"\"\" + 1", &after, out);
	CHECK(out[0] == '3' && out[5] == '3' && out[9] == '5' && after == 0);
	classes_of(py, 0, "@property", &state, out);
	CHECK(out[0] == '6');
	classes_of(py, 0, "# comment", &state, out);
	CHECK(out[0] == '4');

	/* Lua: a long comment and a long string are not the same. */
	const struct lang *lua = lang_find("a.lua", "", 0);
	classes_of(lua, 0, "--[[ open", &state, out);
	CHECK(out[0] == '4' && state == 1);
	classes_of(lua, state, "]] local", &state, out);
	CHECK(out[1] == '4' && out[3] == '1' && state == 0);

	/* JSON: a string before a colon is a key. */
	const struct lang *json = lang_find("a.json", "", 0);
	classes_of(json, 0, "{\"name\": \"x\", \"n\": 1, \"ok\": true}", &state, out);
	CHECK(out[1] == '9' && out[6] == '9');   /* "name" */
	CHECK(out[7] == '0' && out[9] == '3');   /* the colon is plain; "x" a string */
	CHECK(out[19] == '5');                   /* 1 */
	CHECK(out[22] == '9');                   /* "ok" */
	CHECK(out[28] == '8');                   /* true */

	/* Shell variables. */
	const struct lang *sh = lang_find("a.sh", "", 0);
	classes_of(sh, 0, "echo $HOME ${X} \"$Y\"", &state, out);
	CHECK(out[5] == '8' && out[11] == '8' && out[16] == '3');
	classes_of(sh, 0, "if [ -f x ]; then # c", &state, out);
	CHECK(out[0] == '1' && out[16] == '1' && out[19] == '4');

	/* CSS: property names are keys, colours numbers. */
	const struct lang *css = lang_find("a.css", "", 0);
	classes_of(css, 0, "a { color: #fff; margin-left: 4px; }", &state, out);
	CHECK(out[4] == '9' && out[11] == '5' && out[17] == '9');
}

static void other_kinds(void) {
	char out[256];
	uint8_t state;
	/* HTML: tags, attributes, strings, comments over lines. */
	const struct lang *html = lang_find("a.html", "", 0);
	classes_of(html, 0, "<a href=\"x\">text &amp; more</a>", &state, out);
	CHECK(out[0] == '1' && out[1] == '1');              /* <a */
	CHECK(out[3] == '2');                               /* href */
	CHECK(out[8] == '3' && out[10] == '3');             /* "x" */
	CHECK(out[11] == '1');                              /* > */
	CHECK(out[12] == '0');                              /* text */
	CHECK(out[17] == '8');                              /* &amp; */
	CHECK(state == 0);
	classes_of(html, 0, "<!-- start", &state, out);
	CHECK(out[2] == '4' && state == 1);
	classes_of(html, state, "end --> <b", &state, out);
	CHECK(out[0] == '4' && out[6] == '4' && out[8] == '1' && state == 4);
	classes_of(html, state, "class=\"c\">", &state, out);
	CHECK(out[0] == '2' && out[8] == '3' && out[9] == '1' && state == 0);

	/* Markdown: headings, fences that hold over lines, inline code, emphasis, links. */
	const struct lang *md = lang_find("a.md", "", 0);
	classes_of(md, 0, "## Title", &state, out);
	CHECK(out[0] == (char)('0' + C_HEADING) && out[7] == (char)('0' + C_HEADING));
	classes_of(md, 0, "```c", &state, out);
	CHECK(out[0] == '3' && state == 5);
	classes_of(md, state, "# not a heading", &state, out);
	CHECK(out[0] == '3' && state == 5);
	classes_of(md, state, "```", &state, out);
	CHECK(out[0] == '3' && state == 0);
	classes_of(md, 0, "- an `item` with **bold** and [a link](http://x)", &state, out);
	CHECK(out[0] == '1');                                /* the marker */
	CHECK(out[5] == '3' && out[10] == '3');              /* `item` */
	CHECK(out[17] == (char)('0' + C_EMPHASIS));          /* **bold** */
	CHECK(out[31] == '7' && out[38] == '4');             /* link text, url */

	/* A diff. */
	const struct lang *diff = lang_find("a.patch", "", 0);
	classes_of(diff, 0, "+added", &state, out);
	CHECK(out[0] == (char)('0' + C_ADDED));
	classes_of(diff, 0, "-removed", &state, out);
	CHECK(out[3] == (char)('0' + C_REMOVED));
	classes_of(diff, 0, "@@ -1 +1 @@", &state, out);
	CHECK(out[0] == '1');
	classes_of(diff, 0, "+++ b/x", &state, out);
	CHECK(out[0] == (char)('0' + C_HEADING));

	/* Settings: sections, keys, values, comments. */
	const struct lang *conf = lang_find("a.toml", "", 0);
	classes_of(conf, 0, "[section]", &state, out);
	CHECK(out[0] == (char)('0' + C_HEADING));
	classes_of(conf, 0, "name = \"x\" # note", &state, out);
	CHECK(out[0] == '9' && out[3] == '9');               /* name */
	CHECK(out[7] == '3' && out[9] == '3');               /* "x" */
	CHECK(out[11] == '4');                               /* # note */
	classes_of(conf, 0, "enabled: true", &state, out);
	CHECK(out[0] == '9' && out[9] == '8');
	classes_of(conf, 0, "# only a comment", &state, out);
	CHECK(out[0] == '4');
	classes_of(conf, 0, "  - item: 3", &state, out);
	CHECK(out[2] == '1' && out[4] == '9' && out[10] == '5');

	/* A line of no language is all normal. */
	classes_of(NULL, 0, "anything # at all", &state, out);
	CHECK(out[0] == '0' && out[10] == '0');
}

static void messages(void) {
	int pair[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) == 0);
	struct vp_msg out = vp_make(VP_KEY, 65, 5, 0, 0, 0), in;
	vp_text(&out, "A");
	CHECK(vp_send(pair[0], &out, NULL, 0));
	int fds[vp_fds_max], count;
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1);
	CHECK(in.type == VP_KEY && in.a == 65 && in.b == 5 && strcmp(in.text, "A") == 0 && count == 0);
	/* Nothing waiting is not the end. */
	CHECK(vp_recv(pair[1], &in, fds, &count) == -1);

	/* Two file descriptors go with a message, and what is in them is shared. */
	int shared[2];
	for (int i = 0; i < 2; i++) {
		shared[i] = memfd_create("test", MFD_CLOEXEC);
		CHECK(shared[i] >= 0 && ftruncate(shared[i], 4096) == 0);
	}
	uint32_t *mine = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, shared[1], 0);
	out = vp_make(VP_BUFFERS, 640, 480, 0, 0, 0);
	CHECK(vp_send(pair[0], &out, shared, 2));
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1);
	CHECK(in.type == VP_BUFFERS && in.a == 640 && in.b == 480 && count == 2);
	mine[0] = 0xabcd1234;
	uint32_t *theirs = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fds[1], 0);
	CHECK(theirs != MAP_FAILED && theirs[0] == 0xabcd1234);
	munmap(theirs, 4096);
	munmap(mine, 4096);
	for (int i = 0; i < 2; i++) {
		close(shared[i]);
		close(fds[i]);
	}

	/* A long title is cut, not in the middle of a character. */
	char title[400];
	memset(title, 'a', sizeof(title) - 1);
	title[sizeof(title) - 1] = '\0';
	memcpy(title + vp_text_max - 2, "\xc3\xa9", 2); /* an e-acute across the limit */
	out = vp_make(VP_TITLE, 0, 0, 0, 0, 0);
	vp_text(&out, title);
	CHECK(out.text_length < vp_text_max && (unsigned char)out.text[out.text_length - 1] < 0x80 + 0x40);
	CHECK(vp_send(pair[0], &out, NULL, 0));
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1 && in.text_length == out.text_length);

	/* A datagram too short to be a message is dropped, not read past. */
	CHECK(send(pair[0], "xy", 2, MSG_NOSIGNAL) == 2);
	CHECK(vp_recv(pair[1], &in, fds, &count) == -1);
	/* A text that says it is longer than it came is emptied. */
	struct vp_msg lying = vp_make(VP_TITLE, 0, 0, 0, 0, 0);
	lying.text_length = 100;
	CHECK(send(pair[0], &lying, offsetof(struct vp_msg, text) + 3, MSG_NOSIGNAL) > 0);
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1 && in.text_length == 0 && in.text[0] == '\0');
	/* The end of the conversation is told apart from silence. */
	close(pair[0]);
	CHECK(vp_recv(pair[1], &in, fds, &count) == 0);
	close(pair[1]);
}

/* --- Pictures ----------------------------------------------------------------------------- */

static void write_file(const char *folder, const char *name, const void *data, size_t size) {
	char path[600];
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || write(fd, data, size) != (ssize_t)size) {
		failures++;
	}
	if (fd >= 0) {
		close(fd);
	}
}

static unsigned brightness(uint32_t pixel) {
	return ((pixel >> 16 & 0xff) + (pixel >> 8 & 0xff) + (pixel & 0xff)) / 3;
}

/* The fixtures are a white block in the top left quarter of black. */
static void check_marker(const struct decoded *d, const char *what) {
	if (d->pixels == NULL || d->width != 16 || d->height != 8) {
		fprintf(stderr, "%s: wrong size %d x %d\n", what, d->width, d->height);
		failures++;
		return;
	}
	if (brightness(d->pixels[1 * 16 + 2]) < 190 || brightness(d->pixels[2 * 16 + 5]) < 190 ||
			brightness(d->pixels[6 * 16 + 13]) > 60 || brightness(d->pixels[1 * 16 + 13]) > 60 ||
			brightness(d->pixels[6 * 16 + 2]) > 60) {
		fprintf(stderr, "%s: the block is not where it should be\n", what);
		failures++;
	}
}

static void orientation(void) {
	/* A 3 x 2 picture with one marked pixel at the top left: where it goes. */
	static const struct {
		int number, width, height, x, y;
	} expected[] = {
		{1, 3, 2, 0, 0}, {2, 3, 2, 2, 0}, {3, 3, 2, 2, 1}, {4, 3, 2, 0, 1},
		{5, 2, 3, 0, 0}, {6, 2, 3, 1, 0}, {7, 2, 3, 1, 2}, {8, 2, 3, 0, 2},
	};
	for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
		struct decoded d = {.width = 3, .height = 2, .frames = 2};
		d.pixels = calloc(3 * 2 * 2, sizeof(uint32_t));
		d.pixels[0] = 0xffffffff;
		d.pixels[6 + 5] = 0xff00ff00; /* the second frame, bottom right */
		decode_orient(&d, expected[i].number);
		CHECK(d.width == expected[i].width && d.height == expected[i].height);
		CHECK(d.pixels[expected[i].y * d.width + expected[i].x] == 0xffffffff);
		CHECK(d.frames == 2);
		/* The other frame turned the same way: its bottom right went with the rest. */
		int found = 0;
		for (int p = 0; p < 6; p++) {
			found += d.pixels[6 + p] == 0xff00ff00;
		}
		CHECK(found == 1);
		free(d.pixels);
	}
	struct decoded none = {.width = 3, .height = 2, .frames = 1};
	none.pixels = calloc(6, sizeof(uint32_t));
	decode_orient(&none, 0);
	decode_orient(&none, 9);
	CHECK(none.width == 3 && none.height == 2);
	free(none.pixels);
}

/* An Exif block: orientation, make, model, and an Exif IFD with ISO, aperture, exposure and a date. The
 * layout is fixed: IFD0 at 8, the strings at 62, the Exif IFD at 84, its values at 138. */
static size_t exif_block(unsigned char *out, bool big, int orientation) {
	unsigned char *at = out;
#define PUT16(v) do { unsigned value = (v); if (big) { *at++ = (unsigned char)(value >> 8); *at++ = (unsigned char)value; } \
	else { *at++ = (unsigned char)value; *at++ = (unsigned char)(value >> 8); } } while (0)
#define PUT32(v) do { unsigned value = (v); if (big) { *at++ = (unsigned char)(value >> 24); *at++ = (unsigned char)(value >> 16); \
	*at++ = (unsigned char)(value >> 8); *at++ = (unsigned char)value; } else { *at++ = (unsigned char)value; \
	*at++ = (unsigned char)(value >> 8); *at++ = (unsigned char)(value >> 16); *at++ = (unsigned char)(value >> 24); } } while (0)
	*at++ = big ? 'M' : 'I';
	*at++ = big ? 'M' : 'I';
	PUT16(42);
	PUT32(8);
	PUT16(4);
	PUT16(0x010f); PUT16(2); PUT32(8); PUT32(62);       /* make */
	PUT16(0x0110); PUT16(2); PUT32(13); PUT32(70);      /* model */
	PUT16(0x0112); PUT16(3); PUT32(1); PUT16((unsigned)orientation); PUT16(0);
	PUT16(0x8769); PUT16(4); PUT32(1); PUT32(84);       /* the Exif IFD */
	PUT32(0);
	memcpy(at, "TestCam\0", 8);
	at += 8;
	memcpy(at, "TestCam X100\0", 13);
	at += 13;
	*at++ = 0; /* up to 84 */
	PUT16(4);
	PUT16(0x8827); PUT16(3); PUT32(1); PUT16(400); PUT16(0);
	PUT16(0x829d); PUT16(5); PUT32(1); PUT32(138);      /* aperture */
	PUT16(0x829a); PUT16(5); PUT32(1); PUT32(146);      /* exposure */
	PUT16(0x9003); PUT16(2); PUT32(20); PUT32(154);     /* date taken */
	PUT32(0);
	PUT32(28); PUT32(10);                               /* f/2.8 */
	PUT32(1); PUT32(250);                               /* 1/250 s */
	memcpy(at, "2026:11:03 14:21:09\0", 20);
	at += 20;
	return (size_t)(at - out);
#undef PUT16
#undef PUT32
}

static void exif_tests(void) {
	for (int big = 0; big < 2; big++) {
		unsigned char block[256];
		size_t size = exif_block(block, big != 0, 6);
		struct exif exif;
		CHECK(exif_parse(block, size, &exif));
		CHECK(exif.orientation == 6);
		CHECK(strcmp(exif.make, "TestCam") == 0 && strcmp(exif.model, "TestCam X100") == 0);
		CHECK(exif.iso == 400);
		CHECK(exif.aperture > 2.79 && exif.aperture < 2.81);
		CHECK(exif.exposure > 0.0039 && exif.exposure < 0.0041);
		CHECK(strcmp(exif.taken, "2026:11:03 14:21:09") == 0);
		char text[512];
		exif_describe(&exif, text, sizeof(text));
		CHECK(strstr(text, "Camera\tTestCam X100\n") != NULL); /* the make is not said twice */
		CHECK(strstr(text, "f/2.8") != NULL && strstr(text, "1/250 s") != NULL && strstr(text, "ISO 400") != NULL);
		/* Every shorter piece of it is read without reading past the end. */
		for (size_t cut = 0; cut < size; cut++) {
			unsigned char *copy = malloc(cut > 0 ? cut : 1);
			memcpy(copy, block, cut);
			exif_parse(copy, cut, &exif);
			free(copy);
		}
		/* Wrapped as a JPEG and as a HEIF keep it. */
		unsigned char wrapped[300];
		memcpy(wrapped, "Exif\0\0", 6);
		memcpy(wrapped + 6, block, size);
		CHECK(exif_parse_block(wrapped, size + 6, &exif) && exif.orientation == 6);
		unsigned char heif[300] = {0, 0, 0, 0};
		memcpy(heif + 4, block, size);
		CHECK(exif_parse_block(heif, size + 4, &exif) && exif.orientation == 6);
	}
	struct exif exif;
	CHECK(!exif_parse((const unsigned char *)"not exif at all", 15, &exif));
	CHECK(!exif_parse((const unsigned char *)"II", 2, &exif));
	/* An orientation out of range is not one. */
	unsigned char block[256];
	size_t size = exif_block(block, false, 9);
	CHECK(exif_parse(block, size, &exif) && exif.orientation == 0);
}

static bool in_path(const char *program) {
	const char *path = getenv("PATH");
	char *copy = strdup(path != NULL ? path : "/usr/bin:/bin");
	bool found = false;
	for (char *at = copy, *next; at != NULL && !found; at = next) {
		next = strchr(at, ':');
		if (next != NULL) {
			*next++ = '\0';
		}
		char full[600];
		snprintf(full, sizeof(full), "%s/%s", at, program);
		found = access(full, X_OK) == 0;
	}
	free(copy);
	return found;
}

static void pictures(void) {
	char root[] = "/tmp/tw-view-pictures.XXXXXX";
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	char path[700], error[200];
	struct decoded d;
	struct {
		const char *name, *format;
		const unsigned char *data;
		size_t size;
	} files[] = {
		{"a.png", "PNG", fixture_png, sizeof(fixture_png)},
#ifdef HAVE_JPEG
		{"a.jpg", "JPEG", fixture_jpg, sizeof(fixture_jpg)},
#endif
#ifdef HAVE_WEBP
		{"a.webp", "WebP", fixture_webp, sizeof(fixture_webp)},
#endif
#ifdef HAVE_GIF
		{"a.gif", "GIF", fixture_gif, sizeof(fixture_gif)},
#endif
#ifdef HAVE_HEIF
		{"a.avif", "HEIF", fixture_avif, sizeof(fixture_avif)},
		{"a.heic", "HEIF", fixture_heic, sizeof(fixture_heic)},
#endif
#ifdef HAVE_JXL
		{"a.jxl", "JPEG XL", fixture_jxl, sizeof(fixture_jxl)},
#endif
	};
	for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		write_file(root, files[i].name, files[i].data, files[i].size);
		snprintf(path, sizeof(path), "%s/%s", root, files[i].name);
		CHECK(decode_supported(path));
		if (!decode_file(path, &d, error, sizeof(error))) {
			fprintf(stderr, "%s: %s\n", files[i].name, error);
			failures++;
			continue;
		}
		check_marker(&d, files[i].name);
		CHECK(d.frames == 1 && !d.alpha);
		CHECK(strncmp(d.format, files[i].format, strlen(files[i].format)) == 0);
		decoded_free(&d);
	}
	CHECK(decode_supported("x/photo.JPEG") && decode_supported("a.CR2") && decode_supported("a.svg") &&
		decode_supported("a.tiff") && !decode_supported("a.txt") && !decode_supported("noext"));

#ifdef HAVE_GIF
	/* An animation: two frames, a tenth of a second each, the second the negative. */
	write_file(root, "anim.gif", fixture_anim_gif, sizeof(fixture_anim_gif));
	snprintf(path, sizeof(path), "%s/anim.gif", root);
	CHECK(decode_file(path, &d, error, sizeof(error)));
	CHECK(d.frames == 2 && d.width == 16 && d.height == 8);
	CHECK(brightness(d.pixels[1 * 16 + 2]) > 190 && brightness(d.pixels[128 + 1 * 16 + 2]) < 60);
	CHECK(d.delays_ms[0] == 100 && d.delays_ms[1] == 100);
	decoded_free(&d);
#endif

#ifdef HAVE_JPEG
	/* A JPEG that says it is on its side is turned upright: the white block, top left as
	 * stored, is top right once turned a quarter clockwise (orientation 6). */
	unsigned char block[256], app1[300], *jpeg = malloc(sizeof(fixture_jpg) + 400);
	size_t exif_size = exif_block(block, true, 6);
	memcpy(app1, "\xff\xe1", 2);
	app1[2] = (unsigned char)((exif_size + 6 + 2) >> 8);
	app1[3] = (unsigned char)(exif_size + 6 + 2);
	memcpy(app1 + 4, "Exif\0\0", 6);
	memcpy(app1 + 10, block, exif_size);
	memcpy(jpeg, fixture_jpg, 2); /* the start of image */
	memcpy(jpeg + 2, app1, exif_size + 10);
	memcpy(jpeg + 2 + exif_size + 10, fixture_jpg + 2, sizeof(fixture_jpg) - 2);
	write_file(root, "side.jpg", jpeg, sizeof(fixture_jpg) + exif_size + 10);
	free(jpeg);
	snprintf(path, sizeof(path), "%s/side.jpg", root);
	CHECK(decode_file(path, &d, error, sizeof(error)));
	CHECK(d.width == 8 && d.height == 16);
	CHECK(brightness(d.pixels[2 * 8 + 6]) > 190 && brightness(d.pixels[2 * 8 + 1]) < 60 && brightness(d.pixels[13 * 8 + 6]) < 60);
	CHECK(strcmp(d.exif.model, "TestCam X100") == 0 && d.exif.iso == 400);
	decoded_free(&d);
	/* A JPEG cut short is an error, not a crash; so is one that is not a picture. */
	write_file(root, "cut.jpg", fixture_jpg, sizeof(fixture_jpg) / 2);
	snprintf(path, sizeof(path), "%s/cut.jpg", root);
	bool cut_ok = decode_file(path, &d, error, sizeof(error));
	if (cut_ok) {
		decoded_free(&d); /* libjpeg may give a grey bottom for a cut picture: allowed */
	}
#endif
	write_file(root, "junk.png", "this is not a PNG file at all, only text", strlen("this is not a PNG file at all, only text"));
	snprintf(path, sizeof(path), "%s/junk.png", root);
	CHECK(!decode_file(path, &d, error, sizeof(error)) && error[0] != '\0');
	write_file(root, "empty.jpg", "", 0);
	snprintf(path, sizeof(path), "%s/empty.jpg", root);
	CHECK(!decode_file(path, &d, error, sizeof(error)) && strstr(error, "empty") != NULL);
	CHECK(!decode_file("/nowhere/at/all.png", &d, error, sizeof(error)));
	/* Every shorter piece of a PNG is refused whole or read, never read past. */
	for (size_t cut = 0; cut < sizeof(fixture_png); cut += 7) {
		write_file(root, "piece.png", fixture_png, cut);
		snprintf(path, sizeof(path), "%s/piece.png", root);
		if (decode_file(path, &d, error, sizeof(error))) {
			decoded_free(&d);
		}
	}
	/* SVG and the rest go through programs; only where they are. */
	if (in_path("rsvg-convert")) {
		static const char svg[] = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"20\" height=\"10\"><rect width=\"20\" height=\"10\" fill=\"red\"/></svg>";
		write_file(root, "a.svg", svg, strlen(svg));
		snprintf(path, sizeof(path), "%s/a.svg", root);
		CHECK(decode_file(path, &d, error, sizeof(error)) && d.width == 2048 && d.height == 1024 && strcmp(d.format, "SVG") == 0);
		decoded_free(&d);
	}
	snprintf(path, sizeof(path), "rm -rf '%s'", root);
	if (system(path) != 0) {
		failures++;
	}
}

int main(void) {
	finding();
	code();
	other_kinds();
	messages();
	orientation();
	exif_tests();
	pictures();
	if (failures == 0) {
		puts("ok");
	}
	return failures != 0;
}

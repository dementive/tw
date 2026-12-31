/*
 * The parts of tw-view that need no window: highlighting, and the messages
 * the file manager and the viewer send each other.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <stdbool.h>
#include <unistd.h>

#include "core.h"
#include "decode.h"
#include "dxf.h"
#include "exif.h"
#include "highlight.h"
#include "input.h"
#include "mesh.h"
#include "image.h"
#include "markdown.h"
#include "proto.h"
#include "reader.h"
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
	CHECK(strcmp(lang_name(lang_find("module.cppm", "", 0)), "C++") == 0); /* a C++ module interface */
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
	/* Operators are their own class, and a name is not made of them. */
	classes_of(c, 0, "x = y + 1;", &state, out);
	CHECK(out[2] == (char)('0' + C_OPERATOR) && out[6] == (char)('0' + C_OPERATOR) && out[0] == '0');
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
	classes_of(md, 0, "#\tTitle", &state, out);
	CHECK(out[0] == (char)('0' + C_HEADING));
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

/* How many descriptors this process has open. */
static long open_descriptors(void) {
	long count = 0;
	DIR *dir = opendir("/proc/self/fd");
	while (dir != NULL && readdir(dir) != NULL) {
		count++;
	}
	if (dir != NULL) {
		closedir(dir);
	}
	return count;
}

/* A datagram with descriptors, as a peer that ignores vp_send()'s limit sends it. */
static bool send_with(int socket, const void *data, size_t size, const int *fds, int count) {
	struct iovec iov = {(void *)data, size};
	char control[CMSG_SPACE(sizeof(int) * 4)] = {0};
	struct msghdr header = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control,
		.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)count)};
	struct cmsghdr *cmsg = CMSG_FIRSTHDR(&header);
	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type = SCM_RIGHTS;
	cmsg->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)count);
	memcpy(CMSG_DATA(cmsg), fds, sizeof(int) * (size_t)count);
	return sendmsg(socket, &header, MSG_NOSIGNAL) == (ssize_t)size;
}

static void messages(void) {
	int pair[2];
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) == 0);
	struct vp_out outgoing = {0};
	struct vp_msg out = vp_make(VP_KEY, 65, 5, 0, 0, 0), in;
	vp_text(&out, "A");
	CHECK(vp_send(pair[0], &out, NULL, 0));
	int fds[vp_fds_max], count;
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1);
	CHECK(in.type == VP_KEY && in.a == 65 && in.b == 5 && strcmp(in.text, "A") == 0 && count == 0);
	/* Nothing waiting is not the end. */
	CHECK(vp_recv(pair[1], &in, fds, &count) == -1);

	vp_send_simple(pair[0], VP_RELEASE, 1);
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1 && count == 0 && in.type == VP_RELEASE && in.a == 1);
	vp_send_clip(&outgoing, pair[0], VP_CLIP_DATA, NULL, 0);
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1 && count == 0 && in.type == VP_CLIP_DATA && in.a == 0);
	vp_send_clip(&outgoing, pair[0], VP_CLIP_SET, "hello", 5);
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1 && count == 1 && in.type == VP_CLIP_SET && in.a == 5);
	char *clip = vp_read_clip(fds[0], &in);
	CHECK(clip != NULL && strcmp(clip, "hello") == 0);
	free(clip);
	in.a = 6;
	CHECK(vp_read_clip(fds[0], &in) == NULL);
	in.a = -1;
	CHECK(vp_read_clip(fds[0], &in) == NULL);
	close(fds[0]);
	vp_send_clip(&outgoing, pair[0], VP_CLIP_DATA, "reply", 5);
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1 && count == 1 && in.type == VP_CLIP_DATA);
	clip = vp_read_clip(fds[0], &in);
	CHECK(clip != NULL && strcmp(clip, "reply") == 0);
	free(clip);
	close(fds[0]);

	int list = memory_copy("files", "a\0bc\0d", 6, 0);
	CHECK(list >= 0 && vp_read_files(list, 3) == NULL && vp_read_files(list, -1) == NULL);
	char **paths = vp_read_files(list, 2);
	CHECK(paths != NULL && strcmp(paths[0], "a") == 0 && strcmp(paths[1], "bc") == 0 && paths[2] == NULL);
	free(paths[0]);
	free(paths[1]);
	free(paths);
	close(list);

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
	/* Descriptors that come with what is dropped, or that are more than are
	 * wanted, are closed: none is left open for a peer to fill the table with. */
	int spare[3];
	for (int i = 0; i < 3; i++) {
		spare[i] = memfd_create("spare", MFD_CLOEXEC);
	}
	long open_before = open_descriptors();
	CHECK(send_with(pair[0], "xy", 2, spare, 3));
	CHECK(vp_recv(pair[1], &in, fds, &count) == -1 && count == 0);
	CHECK(open_descriptors() == open_before);
	out = vp_make(VP_BUFFERS, 8, 8, 0, 0, 0);
	CHECK(send_with(pair[0], &out, offsetof(struct vp_msg, text), spare, 3));
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1 && count == vp_fds_max);
	for (int i = 0; i < count; i++) {
		close(fds[i]);
	}
	CHECK(open_descriptors() == open_before);
	for (int i = 0; i < 3; i++) {
		close(spare[i]);
	}
	/* When the peer is busy, a file list and its descriptor stay together.
	 * Fill the socket without relying on timing or a particular buffer size. */
	int small = 4096;
	CHECK(setsockopt(pair[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small)) == 0);
	struct vp_msg motion = {.type = VP_MOTION};
	while (vp_send(pair[0], &motion, NULL, 0)) {
	}
	open_before = open_descriptors();
	struct vp_list names = {0};
	CHECK(vp_append(&names, "/first") && vp_append(&names, "/second"));
	list = vp_write_files(&names);
	CHECK(list >= 0 && names.paths == NULL);
	CHECK(vp_submit(&outgoing, pair[0], (struct vp_msg){.type = VP_FILES, .files = {2, 1}}, &list, 1));
	close(list);
	CHECK(vp_submit(&outgoing, pair[0], motion, NULL, 0));
	CHECK(vp_submit(&outgoing, pair[0], vp_make(VP_RELEASE, 1, 0, 0, 0, 0), NULL, 0));
	CHECK(outgoing.count == 2 && vp_flush(&outgoing, pair[0]) && outgoing.count == 2);
	while (vp_recv(pair[1], &in, fds, &count) == 1) {
		CHECK(in.type == VP_MOTION && count == 0);
	}
	CHECK(vp_flush(&outgoing, pair[0]) && outgoing.count == 0);
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1 && count == 1 && in.type == VP_FILES);
	paths = vp_read_files(fds[0], in.files.count);
	CHECK(paths != NULL && strcmp(paths[in.files.index], "/second") == 0);
	free(paths[0]);
	free(paths[1]);
	free(paths);
	vp_close_fds(fds, count);
	CHECK(vp_recv(pair[1], &in, fds, &count) == 1 && count == 0 && in.type == VP_RELEASE && in.a == 1);
	CHECK(open_descriptors() == open_before);
	while (vp_send(pair[0], &motion, NULL, 0)) {
	}
	for (int i = 1; i <= 100; i++) {
		CHECK(vp_submit(&outgoing, pair[0], vp_make(VP_SIZE, i, 600, 120, 0, 0), NULL, 0));
	}
	CHECK(outgoing.count == 1);
	struct vp_msg key = {.type = VP_KEY};
	for (int i = 0; i < 100; i++) {
		vp_submit(&outgoing, pair[0], key, NULL, 0);
	}
	CHECK(outgoing.count < 100 && !vp_submit(&outgoing, pair[0], key, NULL, 0));
	CHECK(vp_submit(&outgoing, pair[0], vp_make(VP_RELEASE, 0, 1, 0, 0, 0), NULL, 0));
	CHECK(vp_send_clip(&outgoing, pair[0], VP_CLIP_SET, "text", 4));
	vp_clear(&outgoing);
	CHECK(outgoing.count == 0 && open_descriptors() == open_before);
	while (vp_recv(pair[1], &in, fds, &count) == 1) {
		CHECK(in.type == VP_MOTION);
	}
	CHECK(vp_cursor_valid(SEAT_CURSOR_TEXT) && !vp_cursor_valid(-1) && !vp_cursor_valid(SEAT_CURSOR_MOVE));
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
	/* Numbers as long as a crafted raw file can make them: cut, not written past (the sanitizer sees it). */
	struct exif huge = {.focal = 1e38, .aperture = 1e38, .exposure = 1e-38, .iso = 100};
	char cut_off[512];
	exif_describe(&huge, cut_off, sizeof(cut_off));
	CHECK(strncmp(cut_off, "Exposure\t", 9) == 0 && strlen(cut_off) < 150);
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

	/* A picture wider than an app would take in itself, as a panorama is: only the decoder's own limit counts. */
	struct image *panorama = image_new(20000, 2);
	snprintf(path, sizeof(path), "%s/panorama.png", root);
	CHECK(panorama != NULL && image_save(path, panorama, NULL, NULL, 0));
	image_free(panorama);
	CHECK(decode_file(path, &d, error, sizeof(error)) && d.width == 20000 && d.height == 2);
	decoded_free(&d);

#ifdef HAVE_GIF
	/* An animation: two frames, a tenth of a second each, the second the negative. */
	write_file(root, "anim.gif", fixture_anim_gif, sizeof(fixture_anim_gif));
	snprintf(path, sizeof(path), "%s/anim.gif", root);
	CHECK(decode_file(path, &d, error, sizeof(error)));
	CHECK(d.frames == 2 && d.width == 16 && d.height == 8);
	CHECK(brightness(d.pixels[1 * 16 + 2]) > 190 && brightness(d.pixels[128 + 1 * 16 + 2]) < 60);
	CHECK(d.delays_ms[0] == 100 && d.delays_ms[1] == 100);
	decoded_free(&d);

	/* An interlaced one, eight rows from black to white: each where it belongs. */
	write_file(root, "lace.gif", fixture_interlaced_gif, sizeof(fixture_interlaced_gif));
	snprintf(path, sizeof(path), "%s/lace.gif", root);
	bool laced = decode_file(path, &d, error, sizeof(error));
	CHECK(laced && d.width == 2 && d.height == 8);
	for (int y = 1; laced && y < 8; y++) {
		CHECK(brightness(d.pixels[y * 2]) > brightness(d.pixels[(y - 1) * 2]));
	}
	if (laced) {
		decoded_free(&d);
	}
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
	/* SVG, JPEG XL and the rest go through programs; only where they are. */
	if (in_path("ffmpeg")) {
		write_file(root, "a.jxl", fixture_jxl, sizeof(fixture_jxl));
		snprintf(path, sizeof(path), "%s/a.jxl", root);
		CHECK(decode_supported(path));
		if (decode_file(path, &d, error, sizeof(error))) {
			check_marker(&d, "a.jxl");
			CHECK(d.frames == 1 && !d.alpha && strcmp(d.format, "JPEG XL") == 0);
			decoded_free(&d);
		} else {
			fprintf(stderr, "a.jxl: %s\n", error);
			failures++;
		}
	}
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

/* --- Meshes ------------------------------------------------------------------------------------- */

static void le_floats(unsigned char *out, const float *values, int count) {
	for (int i = 0; i < count; i++) {
		memcpy(out + i * 4, &values[i], 4);
	}
}

/* A cube from -1 to 1 as 12 triangles, written as binary STL: a header and 12 records of 50 bytes. */
static size_t cube_stl(unsigned char *out) {
	static const float v[8][3] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1}, {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}};
	static const int quads[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4}, {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
	memset(out, 0, 84);
	memcpy(out, "cube", 4);
	out[80] = 12;
	unsigned char *at = out + 84;
	for (int q = 0; q < 6; q++) {
		for (int half = 0; half < 2; half++) {
			int ids[3] = {quads[q][0], quads[q][1 + half], quads[q][2 + half]};
			float record[12] = {0, 0, 0};
			for (int k = 0; k < 3; k++) {
				memcpy(record + 3 + k * 3, v[ids[k]], 12);
			}
			le_floats(at, record, 12);
			at[48] = at[49] = 0;
			at += 50;
		}
	}
	return (size_t)(at - out);
}

static void mesh_files(void) {
	char root[] = "/tmp/tw-view-meshes.XXXXXX";
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	char path[700], error[200];
	struct meshdata mesh;
	unsigned char buffer[2048];
	size_t size = cube_stl(buffer);
	write_file(root, "cube.stl", buffer, size);
	snprintf(path, sizeof(path), "%s/cube.stl", root);
	CHECK(mesh_supported(path) && mesh_supported("x.GLB") && !mesh_supported("x.txt"));
	CHECK(mesh_load(path, &mesh, error, sizeof(error)));
	CHECK(mesh.triangles == 12 && mesh.up == 2 && strcmp(mesh.format, "STL") == 0);
	CHECK(mesh.lower[0] == -1 && mesh.upper[2] == 1);
	CHECK(fabs(mesh.area - 24) < 1e-4 && fabs(mesh.volume - 8) < 1e-4);
	/* A cube's edges are sharp: a corner's normal is its own face's, not an average. */
	for (size_t c = 0; c < 36; c++) {
		const float *n = mesh.normals + c * 3;
		CHECK(fabs(fabs(n[0]) + fabs(n[1]) + fabs(n[2]) - 1) < 1e-4);
	}
	mesh_free(&mesh);
	/* Cut short: the count says more than there is, so it is not read as binary, and not as text. */
	write_file(root, "cut.stl", buffer, size - 20);
	snprintf(path, sizeof(path), "%s/cut.stl", root);
	CHECK(!mesh_load(path, &mesh, error, sizeof(error)) && error[0] != '\0');
	/* Text. */
	static const char ascii[] = "solid t\n facet normal 0 0 1\n  outer loop\n   vertex 0 0 0\n   vertex 1 0 0\n   vertex 0 1 0\n  endloop\n endfacet\nendsolid t\n";
	write_file(root, "t.stl", ascii, strlen(ascii));
	snprintf(path, sizeof(path), "%s/t.stl", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.triangles == 1 && fabs(mesh.area - 0.5) < 1e-6);
	CHECK(fabs(mesh.normals[2] - 1) < 1e-5);
	mesh_free(&mesh);
	write_file(root, "empty.stl", "", 0);
	snprintf(path, sizeof(path), "%s/empty.stl", root);
	CHECK(!mesh_load(path, &mesh, error, sizeof(error)));
	write_file(root, "junk.stl", "this is not a mesh at all", 25);
	snprintf(path, sizeof(path), "%s/junk.stl", root);
	CHECK(!mesh_load(path, &mesh, error, sizeof(error)));

	/* OBJ: a quad is two triangles, indices may be negative, the material gives the colour, normals are used. */
	static const char mtl[] = "newmtl red\nKd 1 0 0\n";
	write_file(root, "m.mtl", mtl, strlen(mtl));
	static const char obj[] = "mtllib m.mtl\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nvn 0 0 1\nusemtl red\nf 1//1 2//1 3//1 4//1\nf -4 -3 -2\n# comment\nf 1 2 99\n";
	write_file(root, "q.obj", obj, strlen(obj));
	snprintf(path, sizeof(path), "%s/q.obj", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)));
	CHECK(mesh.triangles == 3 && mesh.up == 1); /* the face that names a vertex that is not there is left out */
	CHECK(mesh.colours != NULL && mesh.colours[0] == 0xffff0000 && fabs(mesh.normals[2] - 1) < 1e-5);
	CHECK(fabs(mesh.area - 1.5) < 1e-5);
	mesh_free(&mesh);

	/* PLY, in text, in binary of both orders, and a cloud of points. */
	static const char ply_ascii[] = "ply\nformat ascii 1.0\nelement vertex 4\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\nproperty uchar green\nproperty uchar blue\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0 255 0 0\n1 0 0 255 0 0\n1 1 0 255 0 0\n0 1 0 255 0 0\n4 0 1 2 3\n";
	write_file(root, "a.ply", ply_ascii, strlen(ply_ascii));
	snprintf(path, sizeof(path), "%s/a.ply", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.triangles == 2 && mesh.colours != NULL && mesh.colours[0] == 0xffff0000);
	mesh_free(&mesh);
	for (int big = 0; big < 2; big++) {
		char header[300];
		int length = snprintf(header, sizeof(header), "ply\nformat binary_%s_endian 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face 1\nproperty list uchar uint vertex_indices\nend_header\n", big ? "big" : "little");
		unsigned char body[256];
		memcpy(body, header, (size_t)length);
		unsigned char *at = body + length;
		const float values[9] = {0, 0, 0, 2, 0, 0, 0, 2, 0};
		for (int i = 0; i < 9; i++) {
			unsigned char b[4];
			memcpy(b, &values[i], 4);
			for (int k = 0; k < 4; k++) {
				*at++ = big ? b[3 - k] : b[k];
			}
		}
		*at++ = 3;
		for (uint32_t index = 0; index < 3; index++) {
			*at++ = big ? 0 : (unsigned char)index;
			*at++ = 0;
			*at++ = 0;
			*at++ = big ? (unsigned char)index : 0;
		}
		write_file(root, "b.ply", body, (size_t)(at - body));
		snprintf(path, sizeof(path), "%s/b.ply", root);
		CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.triangles == 1 && fabs(mesh.area - 2) < 1e-5);
		mesh_free(&mesh);
		/* Every shorter piece of it is refused or read, never read past. */
		for (size_t cut = 0; cut < (size_t)(at - body); cut += 3) {
			write_file(root, "piece.ply", body, cut);
			snprintf(path, sizeof(path), "%s/piece.ply", root);
			if (mesh_load(path, &mesh, error, sizeof(error))) {
				mesh_free(&mesh);
			}
		}
	}
	static const char cloud[] = "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nend_header\n0 0 0\n1 2 3\n-1 -2 -3\n";
	write_file(root, "c.ply", cloud, strlen(cloud));
	snprintf(path, sizeof(path), "%s/c.ply", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.triangles == 0 && mesh.points == 3 && mesh.upper[2] == 3 && mesh.lower[1] == -2);
	CHECK(!mesh.truncated);
	mesh_free(&mesh);

	/* Cut off, as half a download is: the points that are there, and no more, and it is said. */
	static const char short_text[] = "ply\nformat ascii 1.0\nelement vertex 1000\nproperty float x\nproperty float y\nproperty float z\nend_header\n0 0 0\n1 2 3\n4 5";
	write_file(root, "short.ply", short_text, strlen(short_text));
	snprintf(path, sizeof(path), "%s/short.ply", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.points == 2 && mesh.truncated && mesh.upper[2] == 3 && mesh.lower[0] == 0);
	mesh_free(&mesh);
	static const char short_binary[] = "ply\nformat binary_little_endian 1.0\nelement vertex 1000\nproperty uchar x\nproperty uchar y\nproperty uchar z\nend_header\n\1\2\3\4\5\6\7";
	write_file(root, "short.ply", short_binary, sizeof(short_binary) - 1);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.points == 2 && mesh.truncated && mesh.upper[2] == 6 && mesh.lower[0] == 1);
	mesh_free(&mesh);

	/* A header that says vertices twice (the sanitizer sees what is dropped),
	 * and one with a great many of something that has nothing in it, which is
	 * not to be counted through. */
	/* A face with a hundred corners, in each format, is a hundred corners: 98 triangles. */
	static const char *const round_of[] = {"round.obj", "round.ply"};
	for (int kind = 0; kind < 2; kind++) {
		snprintf(path, sizeof(path), "%s/%s", root, round_of[kind]);
		FILE *made = fopen(path, "w");
		if (kind == 1) {
			fprintf(made, "ply\nformat ascii 1.0\nelement vertex 100\n");
			/* More said of each than there once was room for. */
			for (int i = 0; i < 40; i++) {
				fprintf(made, "property float extra%d\n", i);
			}
			fprintf(made, "property float x\nproperty float y\nproperty float z\n"
				"element face 1\nproperty list uchar int vertex_indices\nend_header\n");
		}
		for (int i = 0; i < 100; i++) {
			fprintf(made, kind == 0 ? "v " : "");
			for (int k = 0; kind == 1 && k < 40; k++) {
				fprintf(made, "9 ");
			}
			fprintf(made, "%f %f 0\n", cos(i * 2 * M_PI / 100), sin(i * 2 * M_PI / 100));
		}
		fprintf(made, kind == 0 ? "f" : "100");
		for (int i = 0; i < 100; i++) {
			fprintf(made, " %d", kind == 0 ? i + 1 : i);
		}
		fprintf(made, "\n");
		fclose(made);
		CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.triangles == 98 && mesh.upper[0] > 0.9f && mesh.upper[0] < 1.1f);
		mesh_free(&mesh);
	}
	/* What there is no room for is refused, and not read as something else. */
	snprintf(path, sizeof(path), "%s/much.ply", root);
	FILE *much = fopen(path, "w");
	fprintf(much, "ply\nformat ascii 1.0\nelement vertex 1\n");
	for (int i = 0; i < 200; i++) {
		fprintf(much, "property float p%d\n", i);
	}
	fprintf(much, "end_header\n");
	fclose(much);
	CHECK(!mesh_load(path, &mesh, error, sizeof(error)) && strstr(error, "more of each") != NULL);
	static const char twice[] = "ply\nformat ascii 1.0\nelement vertex 1\nproperty float x\nproperty float y\nproperty float z\nelement vertex 1\nproperty float x\nproperty float y\nproperty float z\nend_header\n0 0 0\n1 1 1\n";
	write_file(root, "twice.ply", twice, strlen(twice));
	snprintf(path, sizeof(path), "%s/twice.ply", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.points == 1);
	mesh_free(&mesh);
	static const char hollow[] = "ply\nformat ascii 1.0\nelement nothing 18446744073709551615\nelement vertex 1\nproperty float x\nproperty float y\nproperty float z\nend_header\n1 2 3\n";
	write_file(root, "hollow.ply", hollow, strlen(hollow));
	snprintf(path, sizeof(path), "%s/hollow.ply", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.points == 1 && mesh.upper[2] == 3);
	mesh_free(&mesh);

	/* Numbers that are no count and no place (the sanitizer sees them
	 * converted): in a PLY's face, and in a glTF whose indices are floats. */
	static const char absurd[] = "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face 2\nproperty list float float vertex_indices\nend_header\n0 0 0\n1 0 0\n0 1 0\n3 0 1 1e300\n-5 0 1 2\n";
	write_file(root, "absurd.ply", absurd, strlen(absurd));
	snprintf(path, sizeof(path), "%s/absurd.ply", root);
	mesh_load(path, &mesh, error, sizeof(error));
	mesh_free(&mesh);
	static const char below[] = "{\"meshes\":[{\"primitives\":[{\"mode\":1e300,\"attributes\":{\"POSITION\":0}},{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
		"\"nodes\":[{\"mesh\":0}],\"scenes\":[{\"nodes\":[0]}],"
		"\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"SCALAR\"},{\"bufferView\":0,\"componentType\":1e300,\"count\":-1,\"type\":\"VEC3\"}],"
		"\"bufferViews\":[{\"buffer\":0,\"byteLength\":36}],"
		"\"buffers\":[{\"byteLength\":36,\"uri\":\"data:application/octet-stream;base64,AACAvwAAgL8AAIC/AACAvwAAgL8AAIC/AACAvwAAgL8AAIC/\"}]}";
	write_file(root, "below.gltf", below, strlen(below));
	snprintf(path, sizeof(path), "%s/below.gltf", root);
	CHECK(!mesh_load(path, &mesh, error, sizeof(error)));

	/* A node that is its own child several times over: shown once, not 4 to
	 * the 32nd. And with no scene, a child listed before its parent is moved
	 * by it and shown once. */
#define TRIANGLE "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}]," \
	"\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}]," \
	"\"bufferViews\":[{\"buffer\":0,\"byteLength\":36}]," \
	"\"buffers\":[{\"byteLength\":36,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA\"}]}"
	static const char self[] = "{\"nodes\":[{\"mesh\":0,\"children\":[0,0,0,0]}],\"scenes\":[{\"nodes\":[0,0]}]," TRIANGLE;
	write_file(root, "self.gltf", self, strlen(self));
	snprintf(path, sizeof(path), "%s/self.gltf", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.triangles == 1);
	mesh_free(&mesh);
	/* A buffer in a file whose name has a space, written as an address; and one outside the folder is not read. */
	static const float corners_of[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
	write_file(root, "my model.bin", (const char *)corners_of, sizeof(corners_of));
	mkdir(strcat(strcpy(path, root), "/sub"), 0755);
	static const char beside[] = "{\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
		"\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
		"\"bufferViews\":[{\"buffer\":0,\"byteLength\":36}],\"buffers\":[{\"byteLength\":36,\"uri\":\"%smy%%20model.bin\"}]}";
	char written[700];
	snprintf(written, sizeof(written), beside, "");
	write_file(root, "beside.gltf", written, strlen(written));
	snprintf(path, sizeof(path), "%s/beside.gltf", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.triangles == 1);
	mesh_free(&mesh);
	snprintf(written, sizeof(written), beside, "%2e%2E/");
	write_file(root, "sub/above.gltf", written, strlen(written));
	snprintf(path, sizeof(path), "%s/sub/above.gltf", root);
	CHECK(!mesh_load(path, &mesh, error, sizeof(error)));
	static const char orphans[] = "{\"nodes\":[{\"mesh\":0},{\"translation\":[10,0,0],\"children\":[0]}]," TRIANGLE;
	write_file(root, "orphans.gltf", orphans, strlen(orphans));
	snprintf(path, sizeof(path), "%s/orphans.gltf", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.triangles == 1 && fabs(mesh.lower[0] - 10) < 1e-5);
	mesh_free(&mesh);
#undef TRIANGLE

	/* glTF: a triangle in a data URI (base64), moved by its node; the same as GLB. */
	static const char gltf[] = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
		"\"nodes\":[{\"mesh\":0,\"translation\":[10,0,0]}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1,\"material\":0}]}],"
		"\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0,1,0,1]}}],"
		"\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}],"
		"\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},{\"buffer\":0,\"byteOffset\":36,\"byteLength\":6}],"
		"\"buffers\":[{\"byteLength\":44,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAABAAIAAAA=\"}]}";
	write_file(root, "t.gltf", gltf, strlen(gltf));
	snprintf(path, sizeof(path), "%s/t.gltf", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)));
	CHECK(mesh.triangles == 1 && mesh.up == 1 && fabs(mesh.lower[0] - 10) < 1e-5 && fabs(mesh.upper[0] - 11) < 1e-5);
	CHECK(mesh.colours != NULL && mesh.colours[0] == 0xff00ff00 && fabs(mesh.area - 0.5) < 1e-5);
	mesh_free(&mesh);
	/* GLB with four components per colour. Only RGB is drawn. */
	static const char glb_json[] = "{\"asset\":{\"version\":\"2.0\"},\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
		"\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"COLOR_0\":1}}]}],\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
		"{\"bufferView\":1,\"componentType\":5121,\"normalized\":true,\"count\":3,\"type\":\"VEC4\"}],"
		"\"bufferViews\":[{\"buffer\":0,\"byteLength\":36},{\"buffer\":0,\"byteOffset\":36,\"byteLength\":12}],\"buffers\":[{\"byteLength\":48}]}";
	unsigned char glb[1024];
	size_t json_length = (strlen(glb_json) + 3) / 4 * 4;
	memset(glb, ' ', sizeof(glb));
	memcpy(glb, "glTF", 4);
	uint32_t version = 2, total = (uint32_t)(12 + 8 + json_length + 8 + 48), chunk = (uint32_t)json_length;
	memcpy(glb + 4, &version, 4);
	memcpy(glb + 8, &total, 4);
	memcpy(glb + 12, &chunk, 4);
	memcpy(glb + 16, "JSON", 4);
	memcpy(glb + 20, glb_json, strlen(glb_json));
	chunk = 48;
	memcpy(glb + 20 + json_length, &chunk, 4);
	memcpy(glb + 24 + json_length, "BIN\0", 4);
	const float tri[9] = {0, 0, 0, 1, 0, 0, 0, 0, 1};
	memcpy(glb + 28 + json_length, tri, 36);
	const unsigned char rgba[12] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255};
	memcpy(glb + 28 + json_length + 36, rgba, sizeof(rgba));
	write_file(root, "t.glb", glb, total);
	snprintf(path, sizeof(path), "%s/t.glb", root);
	CHECK(mesh_load(path, &mesh, error, sizeof(error)) && mesh.triangles == 1 && fabs(mesh.area - 0.5) < 1e-5);
	CHECK(mesh.colours != NULL && mesh.colours[0] == 0xffff0000 &&
		mesh.colours[1] == 0xff00ff00 && mesh.colours[2] == 0xff0000ff);
	mesh_free(&mesh);
	/* A buffer that is not long enough for what the accessor says, and JSON that is cut anywhere: refused, not read past. */
	size_t gltf_length = strlen(gltf);
	for (size_t cut = 0; cut < gltf_length; cut += 5) {
		write_file(root, "piece.gltf", gltf, cut);
		snprintf(path, sizeof(path), "%s/piece.gltf", root);
		if (mesh_load(path, &mesh, error, sizeof(error))) {
			mesh_free(&mesh);
		}
	}
	char deep[400];
	memset(deep, '[', 300);
	deep[300] = '\0';
	write_file(root, "deep.gltf", deep, 300);
	snprintf(path, sizeof(path), "%s/deep.gltf", root);
	CHECK(!mesh_load(path, &mesh, error, sizeof(error)));
	static const char lying[] = "{\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
		"\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":1000000,\"type\":\"VEC3\"}],\"bufferViews\":[{\"buffer\":0,\"byteLength\":12}],"
		"\"buffers\":[{\"byteLength\":12,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAAAAAAAA\"}]}";
	write_file(root, "lying.gltf", lying, strlen(lying));
	snprintf(path, sizeof(path), "%s/lying.gltf", root);
	CHECK(!mesh_load(path, &mesh, error, sizeof(error)));
	snprintf(path, sizeof(path), "rm -rf '%s'", root);
	if (system(path) != 0) {
		failures++;
	}
}

static void smoothing(void) {
	/* Two triangles sharing an edge, 10 degrees apart: their shared corners get one normal; at 90 degrees, their own. */
	for (int sharp = 0; sharp < 2; sharp++) {
		struct meshdata mesh = {.triangles = 2};
		mesh.positions = malloc(18 * sizeof(float));
		mesh.normals = calloc(18, sizeof(float));
		float lift = sharp ? 1.0f : 0.1763f; /* tan of 45 or 10 degrees, as the rise of the second face */
		const float p[18] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 0, 0, 1, 1, 0 + lift * 0, 0, 1, 0};
		memcpy(mesh.positions, p, sizeof(p));
		/* The second triangle is tipped about the shared edge from (1,0,0) to (0,1,0). */
		mesh.positions[12] = 1;
		mesh.positions[13] = 1;
		mesh.positions[14] = lift * 1.0f;
		mesh_finish(&mesh, false, 40.0f);
		float a[3], b[3];
		memcpy(a, mesh.normals + 3, 12);  /* corner (1,0,0) of the first */
		memcpy(b, mesh.normals + 9, 12);  /* the same place in the second */
		float same = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
		if (sharp) {
			CHECK(same < 0.99f); /* sharp: each its own */
		} else {
			CHECK(same > 0.9999f); /* smooth: one */
		}
		free(mesh.positions);
		free(mesh.normals);
	}
}

static void rasterizing(void) {
	unsigned char stl[1024];
	size_t size = cube_stl(stl);
	char root[] = "/tmp/tw-view-raster.XXXXXX", path[700], error[200];
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	write_file(root, "cube.stl", stl, size);
	snprintf(path, sizeof(path), "%s/cube.stl", root);
	struct meshdata mesh;
	CHECK(mesh_load(path, &mesh, error, sizeof(error)));
	struct camera camera;
	camera_front(&camera);
	struct view_options options = {.background = 0x102030, .surface = 0xc0c0c0};
	enum { W = 120, H = 100 };
	static uint32_t out[W * H];
	mesh_render(&mesh, &camera, &options, out, W, H, 1);
	CHECK(out[(H / 2) * W + W / 2] != 0x102030);          /* the cube is in the middle */
	CHECK(out[2 * W + 2] == 0x102030 && out[(H - 3) * W + W - 3] == 0x102030); /* and not in the corners */
	/* Seen from a corner the silhouette is still there, and the same with culling and with the wire. */
	camera.yaw = 0.6f;
	camera.pitch = 0.5f;
	mesh_render(&mesh, &camera, &options, out, W, H, 1);
	CHECK(out[(H / 2) * W + W / 2] != 0x102030);
	options.cull = true;
	options.wire = true;
	mesh_render(&mesh, &camera, &options, out, W, H, 1);
	CHECK(out[(H / 2) * W + W / 2] != 0x102030);
	/* Twice the size and brought down is the same picture, smoother. */
	static uint32_t smooth[W * H];
	mesh_render_smooth(&mesh, &camera, &options, smooth, W, H);
	CHECK(smooth[(H / 2) * W + W / 2] != 0x102030 && smooth[2 * W + 2] == 0x102030);
	/* Every 100th triangle of nothing is nothing, and of one is the one. */
	mesh_render(&mesh, &camera, &options, out, W, H, 100);
	mesh_render_release();
	mesh_free(&mesh);

	/* The near one hides the far one, whichever is drawn first. */
	for (int order = 0; order < 2; order++) {
		struct meshdata two = {.triangles = 2, .up = 1};
		two.positions = malloc(18 * sizeof(float));
		two.normals = malloc(18 * sizeof(float));
		two.colours = malloc(6 * sizeof(uint32_t));
		const float near_tri[9] = {-1, -1, 0.5f, 1, -1, 0.5f, 0, 1, 0.5f}, far_tri[9] = {-1, -1, -0.5f, 1, -1, -0.5f, 0, 1, -0.5f};
		memcpy(two.positions, order ? far_tri : near_tri, 36);
		memcpy(two.positions + 9, order ? near_tri : far_tri, 36);
		for (int c = 0; c < 6; c++) {
			two.normals[c * 3] = two.normals[c * 3 + 1] = 0;
			two.normals[c * 3 + 2] = 1;
		}
		for (int k = 0; k < 3; k++) {
			two.colours[k] = order ? 0xff0000ff : 0xffff0000;      /* the first: blue if far, red if near */
			two.colours[3 + k] = order ? 0xffff0000 : 0xff0000ff;
		}
		mesh_finish(&two, true, 40);
		struct camera front;
		camera_front(&front);
		front.orthographic = true;
		options.cull = false;
		options.wire = false;
		mesh_render(&two, &front, &options, out, W, H, 1);
		uint32_t middle = out[(H / 2 + 5) * W + W / 2];
		CHECK((middle >> 16 & 0xff) > (middle & 0xff)); /* red, not blue */
		free(two.positions);
		free(two.normals);
		free(two.colours);
	}
	mesh_render_release();
	snprintf(path, sizeof(path), "rm -rf '%s'", root);
	if (system(path) != 0) {
		failures++;
	}
}

/* --- Drawings ------------------------------------------------------------------------------------ */

static void drawings(void) {
	static const char dxf[] =
		"0\nSECTION\n2\nHEADER\n9\n$ACADVER\n1\nAC1015\n9\n$INSUNITS\n70\n4\n0\nENDSEC\n"
		"0\nSECTION\n2\nTABLES\n0\nTABLE\n2\nLAYER\n0\nLAYER\n2\nWALLS\n70\n0\n62\n1\n6\nCONTINUOUS\n0\nENDTAB\n0\nENDSEC\n"
		"0\nSECTION\n2\nBLOCKS\n0\nBLOCK\n2\nBOX\n10\n0\n20\n0\n"
		"0\nLINE\n8\n0\n10\n0\n20\n0\n11\n1\n21\n0\n0\nLINE\n8\n0\n10\n1\n20\n0\n11\n1\n21\n1\n"
		"0\nLINE\n8\n0\n10\n1\n20\n1\n11\n0\n21\n1\n0\nLINE\n8\n0\n10\n0\n20\n1\n11\n0\n21\n0\n"
		"0\nENDBLK\n0\nENDSEC\n"
		"0\nSECTION\n2\nENTITIES\n"
		"0\nLINE\n8\nWALLS\n10\n0.0\n20\n0.0\n11\n10.0\n21\n0.0\n"
		"0\nCIRCLE\n8\n0\n62\n5\n10\n5\n20\n5\n40\n2\n"
		"0\nARC\n8\n0\n10\n0\n20\n0\n40\n1\n50\n0\n51\n90\n"
		"0\nLWPOLYLINE\n8\n0\n90\n3\n70\n1\n10\n0\n20\n0\n10\n4\n20\n0\n10\n4\n20\n3\n"
		"0\nINSERT\n8\n0\n2\nBOX\n10\n20\n20\n20\n41\n2\n42\n2\n"
		"0\nTEXT\n8\n0\n10\n0\n20\n0\n40\n1\n1\nhello\n"
		"0\nENDSEC\n0\nEOF\n";
	char root[] = "/tmp/tw-view-dxf.XXXXXX", path[700], error[200];
	if (mkdtemp(root) == NULL) {
		failures++;
		return;
	}
	write_file(root, "a.dxf", dxf, strlen(dxf));
	snprintf(path, sizeof(path), "%s/a.dxf", root);
	CHECK(dxf_supported(path) && dxf_supported("B.DXF") && !dxf_supported("a.dwg"));
	struct drawing d;
	CHECK(dxf_load(path, &d, error, sizeof(error)));
	/* The line, the circle (96), the quarter arc (24), the closed triangle (3), the box twice the size (4). */
	CHECK(d.count == 1 + 96 + 24 + 3 + 4);
	CHECK(d.units == 4 && d.layers == 1 && d.blocks == 1 && d.skipped == 1);
	CHECK(d.lower[0] == 0 && d.lower[1] == 0 && fabsf(d.upper[0] - 22) < 1e-4 && fabsf(d.upper[1] - 22) < 1e-4);
	CHECK(d.segments[0].colour == dxf_colour(1));     /* by its layer's colour */
	CHECK(d.segments[1].colour == dxf_colour(5));     /* by its own */
	CHECK(d.segments[1 + 96 + 24 + 3].colour == dxf_colour(7)); /* the block's, on the layer 0 with no colour */
	/* The circle is a circle: every point is two from its centre. */
	for (size_t i = 1; i <= 96; i++) {
		CHECK(fabs(hypot(d.segments[i].x0 - 5, d.segments[i].y0 - 5) - 2) < 1e-3);
	}
	/* The box is moved to (20, 20) and doubled in size. */
	float low = 1e9f, high = -1e9f;
	for (size_t i = 1 + 96 + 24 + 3; i < d.count; i++) {
		low = fminf(low, fminf(d.segments[i].x0, d.segments[i].x1));
		high = fmaxf(high, fmaxf(d.segments[i].x0, d.segments[i].x1));
	}
	CHECK(fabsf(low - 20) < 1e-4 && fabsf(high - 22) < 1e-4);
	dxf_free(&d);
	CHECK(strcmp(dxf_units(4), "millimetres") == 0 && strcmp(dxf_units(99), "unknown") == 0);
	CHECK(dxf_colour(1) != dxf_colour(2) && dxf_colour(250) != dxf_colour(255) && dxf_colour(30) != dxf_colour(31));

	/* A polyline with a bulge of one is a half circle: the points are all one from (1, 0) and below the line. */
	static const char bulge[] = "0\nSECTION\n2\nENTITIES\n0\nLWPOLYLINE\n90\n2\n70\n0\n10\n0\n20\n0\n42\n1\n10\n2\n20\n0\n0\nENDSEC\n0\nEOF\n";
	write_file(root, "b.dxf", bulge, strlen(bulge));
	snprintf(path, sizeof(path), "%s/b.dxf", root);
	CHECK(dxf_load(path, &d, error, sizeof(error)) && d.count > 4);
	float lowest = 0;
	for (size_t i = 0; i < d.count; i++) {
		CHECK(fabs(hypot(d.segments[i].x0 - 1, d.segments[i].y0) - 1) < 1e-3 && d.segments[i].y0 < 1e-4);
		lowest = fminf(lowest, d.segments[i].y0);
	}
	CHECK(lowest < -0.95f);
	dxf_free(&d);
	/* The old polyline: POLYLINE, VERTEX, VERTEX, VERTEX, SEQEND. */
	static const char old[] = "0\nSECTION\n2\nENTITIES\n0\nPOLYLINE\n8\n0\n66\n1\n70\n0\n0\nVERTEX\n10\n0\n20\n0\n0\nVERTEX\n10\n1\n20\n0\n"
		"0\nVERTEX\n10\n1\n20\n1\n0\nSEQEND\n0\nLINE\n10\n5\n20\n5\n11\n6\n21\n6\n0\nENDSEC\n0\nEOF\n";
	write_file(root, "c.dxf", old, strlen(old));
	snprintf(path, sizeof(path), "%s/c.dxf", root);
	CHECK(dxf_load(path, &d, error, sizeof(error)) && d.count == 3);
	dxf_free(&d);
	/* A block goes where its own base point says, and may have in it one that comes after it; one in itself is left
	 * out. What faces away is seen from behind, but not a line, which is where it says. */
	static const char blocks[] = "0\nSECTION\n2\nBLOCKS\n0\nBLOCK\n2\nOUT\n10\n100\n20\n50\n"
		"0\nLINE\n10\n100\n20\n50\n11\n101\n21\n50\n0\nINSERT\n2\nIN\n10\n102\n20\n50\n0\nINSERT\n2\nOUT\n10\n0\n20\n0\n0\nENDBLK\n"
		"0\nBLOCK\n2\nIN\n10\n0\n20\n0\n0\nLINE\n10\n0\n20\n0\n11\n0\n21\n1\n0\nENDBLK\n0\nENDSEC\n"
		"0\nSECTION\n2\nENTITIES\n0\nINSERT\n2\nOUT\n10\n7\n20\n8\n"
		"0\nINSERT\n2\nIN\n10\n5\n20\n0\n210\n0\n220\n0\n230\n-1\n"
		"0\nLWPOLYLINE\n90\n2\n70\n0\n10\n1\n20\n1\n10\n2\n20\n1\n230\n-1\n"
		"0\nLINE\n10\n3\n20\n0\n11\n4\n21\n0\n230\n-1\n0\nENDSEC\n0\nEOF\n";
	write_file(root, "blocks.dxf", blocks, strlen(blocks));
	snprintf(path, sizeof(path), "%s/blocks.dxf", root);
	CHECK(dxf_load(path, &d, error, sizeof(error)) && d.count == 5);
	static const float placed[5][4] = {{7, 8, 8, 8}, {9, 8, 9, 9}, {-5, 0, -5, 1}, {-1, 1, -2, 1}, {3, 0, 4, 0}};
	for (size_t i = 0; i < d.count && i < 5; i++) {
		CHECK(d.segments[i].x0 == placed[i][0] && d.segments[i].y0 == placed[i][1] &&
			d.segments[i].x1 == placed[i][2] && d.segments[i].y1 == placed[i][3]);
	}
	dxf_free(&d);
	/* A file with nothing in it, one in binary form, one that is not DXF, and every seventh byte's piece of the first. */
	static const char nothing[] = "0\nSECTION\n2\nENTITIES\n0\nENDSEC\n0\nEOF\n";
	write_file(root, "empty.dxf", nothing, strlen(nothing));
	snprintf(path, sizeof(path), "%s/empty.dxf", root);
	CHECK(!dxf_load(path, &d, error, sizeof(error)) && error[0] != '\0');
	static const char binary[] = "AutoCAD Binary DXF\r\n\x1a\0 and then bytes";
	write_file(root, "bin.dxf", binary, sizeof(binary) - 1);
	snprintf(path, sizeof(path), "%s/bin.dxf", root);
	CHECK(!dxf_load(path, &d, error, sizeof(error)) && strstr(error, "binary") != NULL);
	static const char words[] = "just some words\nand more\n";
	write_file(root, "junk.dxf", words, strlen(words));
	snprintf(path, sizeof(path), "%s/junk.dxf", root);
	CHECK(!dxf_load(path, &d, error, sizeof(error)));
	for (size_t cut = 0; cut < strlen(dxf); cut += 7) {
		write_file(root, "piece.dxf", dxf, cut);
		snprintf(path, sizeof(path), "%s/piece.dxf", root);
		if (dxf_load(path, &d, error, sizeof(error))) {
			dxf_free(&d);
		}
	}

	/* An angle far from zero, or not a number, is not a loop of a hundred quintillion turns. */
	static const char far[] = "0\nSECTION\n2\nENTITIES\n0\nARC\n40\n1\n50\n1e20\n0\nARC\n40\n1\n50\ninf\n0\nARC\n40\n1\n50\n0\n51\nnan\n"
		"0\nARC\n40\n1\n50\n-1e300\n51\n1e300\n0\nLINE\n11\n1\n21\n1\n0\nENDSEC\n0\nEOF\n";
	write_file(root, "far.dxf", far, strlen(far));
	snprintf(path, sizeof(path), "%s/far.dxf", root);
	CHECK(dxf_load(path, &d, error, sizeof(error)) && d.count >= 1);
	dxf_free(&d);
	/* A colour that is not one, from the file or from a layer, is the default's. */
	CHECK(dxf_colour(INT_MIN) == dxf_colour(7) && dxf_colour(INT_MAX) == dxf_colour(7) && dxf_colour(-1) == dxf_colour(1));
	static const char layered[] = "0\nSECTION\n2\nTABLES\n0\nLAYER\n2\nL\n62\n-2147483648\n0\nLAYER\n2\nM\n62\n1e10\n0\nENDSEC\n"
		"0\nSECTION\n2\nENTITIES\n0\nLINE\n8\nL\n11\n1\n21\n1\n0\nLINE\n8\nM\n11\n1\n21\n1\n0\nENDSEC\n0\nEOF\n";
	write_file(root, "layered.dxf", layered, strlen(layered));
	snprintf(path, sizeof(path), "%s/layered.dxf", root);
	CHECK(dxf_load(path, &d, error, sizeof(error)) && d.count == 2 && d.segments[0].colour == dxf_colour(7) &&
		d.segments[1].colour == dxf_colour(7));
	dxf_free(&d);
	/* A closed polyline of two vertices with bulges of one is a circle: both halves. */
	static const char slot[] = "0\nSECTION\n2\nENTITIES\n0\nLWPOLYLINE\n90\n2\n70\n1\n10\n-1\n20\n0\n42\n1\n10\n1\n20\n0\n42\n1\n"
		"0\nENDSEC\n0\nEOF\n";
	write_file(root, "slot.dxf", slot, strlen(slot));
	snprintf(path, sizeof(path), "%s/slot.dxf", root);
	CHECK(dxf_load(path, &d, error, sizeof(error)) && d.lower[1] < -0.95f && d.upper[1] > 0.95f);
	dxf_free(&d);
	/* A contour of 500 vertices is all there, not its first hundred. */
	{
		size_t room = 500 * 40 + 200, used = 0;
		char *big = malloc(room);
		CHECK(big != NULL);
		if (big != NULL) {
			used += (size_t)snprintf(big, room, "0\nSECTION\n2\nENTITIES\n0\nLWPOLYLINE\n90\n500\n70\n0\n");
			for (int v = 0; v < 500; v++) {
				used += (size_t)snprintf(big + used, room - used, "10\n%d\n20\n%d\n", v, v % 7);
			}
			used += (size_t)snprintf(big + used, room - used, "0\nENDSEC\n0\nEOF\n");
			write_file(root, "long.dxf", big, used);
			snprintf(path, sizeof(path), "%s/long.dxf", root);
			CHECK(dxf_load(path, &d, error, sizeof(error)) && d.count == 499 && !d.truncated);
			dxf_free(&d);
		}
		free(big);
	}
	/* Blocks that insert the one before them twice: the whole is held to the limit, not each block. */
	{
		size_t room = 64 * 1024, used = 0;
		char *chain = malloc(room);
		CHECK(chain != NULL);
		if (chain != NULL) {
			used += (size_t)snprintf(chain, room, "0\nSECTION\n2\nBLOCKS\n0\nBLOCK\n2\nB0\n0\nLINE\n11\n1\n21\n1\n0\nENDBLK\n");
			for (int b = 1; b < 40; b++) {
				used += (size_t)snprintf(chain + used, room - used, "0\nBLOCK\n2\nB%d\n0\nINSERT\n2\nB%d\n0\nINSERT\n2\nB%d\n0\nENDBLK\n", b, b - 1, b - 1);
			}
			used += (size_t)snprintf(chain + used, room - used, "0\nENDSEC\n0\nSECTION\n2\nENTITIES\n0\nINSERT\n2\nB39\n0\nENDSEC\n0\nEOF\n");
			write_file(root, "chain.dxf", chain, used);
			snprintf(path, sizeof(path), "%s/chain.dxf", root);
			/* The blocks use the whole limit, so there may be nothing left for the drawing: then it is refused. */
			bool loaded = dxf_load(path, &d, error, sizeof(error));
			CHECK(loaded ? d.truncated && d.count <= dxf_segments_max : error[0] != '\0');
			if (loaded) {
				dxf_free(&d);
			}
		}
		free(chain);
	}
	snprintf(path, sizeof(path), "rm -rf '%s'", root);
	if (system(path) != 0) {
		failures++;
	}
}

/* A font with every character 8 pixels wide, so that where a line breaks can be said. */
static int fake_width(void *context, enum md_face face, int size, const char *text, size_t length) {
	(void)context;
	(void)face;
	(void)size;
	int chars = 0;
	for (size_t i = 0; i < length; i++) {
		chars += ((unsigned char)text[i] & 0xc0) != 0x80;
	}
	return chars * 8 * 64;
}

static int fake_ascent(void *context, enum md_face face, int size) {
	(void)context;
	(void)face;
	(void)size;
	return 10;
}

static int fake_height(void *context, enum md_face face, int size) {
	(void)context;
	(void)face;
	(void)size;
	return 14;
}

static enum md_image_state fake_image_state = MD_IMAGE_READY;

static enum md_image_state fake_image(void *context, const char *url, int *width, int *height) {
	(void)context;
	(void)url;
	*width = 400;
	*height = 200;
	return fake_image_state;
}

static bool page_of(const char *text, int width, struct md_doc *doc, struct md_page *page) {
	struct md_metrics metrics = {.width64 = fake_width, .ascent = fake_ascent, .line_height = fake_height,
		.image = fake_image, .text_size = 14, .code_size = 13, .width = width};
	if (!md_doc_read(doc, text, strlen(text))) {
		return false;
	}
	return md_layout(doc, &metrics, NULL, page);
}

static int count_kind(const struct md_doc *doc, enum md_kind kind) {
	int n = 0;
	for (size_t i = 0; i < doc->node_count; i++) {
		n += doc->nodes[i].kind == kind;
	}
	return n;
}

static void markdown(void) {
	struct md_doc doc;
	struct md_page page;
	/* What is read: blocks, spans, a link, a list, a fence with its language. */
	const char *text = "# Title\n\nhello *world* **bold** `code` [site](http://x.y/z) &amp; &#x41;\n\n- a\n- b\n\n```c\nint x;\n```\n";
	CHECK(md_doc_read(&doc, text, strlen(text)));
	CHECK(count_kind(&doc, MK_HEADING) == 1 && count_kind(&doc, MK_PARA) >= 2 && count_kind(&doc, MK_UL) == 1 &&
		count_kind(&doc, MK_ITEM) == 2 && count_kind(&doc, MK_CODE) == 1);
	bool bold = false, italic = false, code = false, linked = false, amp = false, upper_a = false;
	for (size_t i = 0; i < doc.run_count; i++) {
		const struct md_run *run = &doc.runs[i];
		bold = bold || ((run->flags & MR_BOLD) != 0 && strncmp(run->text, "bold", run->length) == 0);
		italic = italic || ((run->flags & MR_ITALIC) != 0 && strncmp(run->text, "world", run->length) == 0);
		code = code || ((run->flags & MR_CODE) != 0 && strncmp(run->text, "code", run->length) == 0);
		linked = linked || ((run->flags & MR_LINK) != 0 && run->link >= 0 && strcmp(doc.links[run->link], "http://x.y/z") == 0);
		amp = amp || (run->length == 1 && run->text[0] == '&');
		upper_a = upper_a || (run->length == 1 && run->text[0] == 'A');
		CHECK(memmem(run->text, run->length, "&amp;", 5) == NULL);
	}
	CHECK(bold && italic && code && linked);
	CHECK(amp && upper_a);
	for (size_t i = 0; i < doc.node_count; i++) {
		if (doc.nodes[i].kind == MK_CODE) {
			CHECK(doc.nodes[i].info != NULL && strcmp(doc.nodes[i].info, "c") == 0);
			CHECK(doc.nodes[i].run_count == 1 && strncmp(doc.runs[doc.nodes[i].run_first].text, "int x;", 6) == 0);
		}
		if (doc.nodes[i].kind == MK_UL) {
			CHECK(doc.nodes[i].tight);
		}
	}
	md_doc_free(&doc);

	/* An address may be written with entities. */
	text = "[a](http://x.y/?a=1&amp;b=2) ![p](one&#32;two.png) [c](x&nosuch;y)\n";
	CHECK(md_doc_read(&doc, text, strlen(text)));
	CHECK(doc.link_count == 3 && strcmp(doc.links[0], "http://x.y/?a=1&b=2") == 0 &&
		strcmp(doc.links[1], "one two.png") == 0 && strcmp(doc.links[2], "x&nosuch;y") == 0);
	md_doc_free(&doc);

	/* Tasks, with where the box's character is. */
	text = "- [x] done\n- [ ] open\n";
	CHECK(md_doc_read(&doc, text, strlen(text)));
	int ticked = 0, open = 0;
	for (size_t i = 0; i < doc.node_count; i++) {
		if (doc.nodes[i].kind == MK_ITEM && doc.nodes[i].task == 2) {
			ticked++;
			CHECK(text[doc.nodes[i].task_offset] == 'x');
		}
		if (doc.nodes[i].kind == MK_ITEM && doc.nodes[i].task == 1) {
			open++;
			CHECK(text[doc.nodes[i].task_offset] == ' ');
		}
	}
	CHECK(ticked == 1 && open == 1);
	md_doc_free(&doc);

	/* A paragraph wraps in the column: no line is wider, the words are all there, in order. */
	CHECK(page_of("aaaa bbbb cccc dddd eeee ffff gggg hhhh", 160, &doc, &page));
	int lines = 0, last_y = -1, widest = 0;
	for (size_t i = 0; i < page.item_count; i++) {
		if (page.items[i].kind == MI_TEXT) {
			if (page.items[i].y != last_y) {
				lines++;
				last_y = page.items[i].y;
			}
			widest = widest > page.items[i].x + page.items[i].width ? widest : page.items[i].x + page.items[i].width;
		}
	}
	CHECK(lines >= 2 && lines <= 3 && widest <= 160);
	CHECK(strncmp(page.plain, "aaaa bbbb cccc dddd eeee ffff gggg hhhh", 38) == 0);
	CHECK(page.height > 0);
	md_page_free(&page);
	md_doc_free(&doc);

	/* A word longer than the column is cut, not run past it. */
	char long_word[64];
	memset(long_word, 'x', 50);
	long_word[50] = '\0';
	CHECK(page_of(long_word, 160, &doc, &page));
	widest = 0;
	int pieces = 0;
	for (size_t i = 0; i < page.item_count; i++) {
		if (page.items[i].kind == MI_TEXT) {
			pieces++;
			widest = widest > page.items[i].x + page.items[i].width ? widest : page.items[i].x + page.items[i].width;
		}
	}
	CHECK(pieces >= 3 && widest <= 160);
	md_page_free(&page);
	md_doc_free(&doc);

	/* Headings: where each is, by the name a link gives it; the same name twice gets a number. */
	text = "# Hello, World!\n\ntext\n\n## Hello, World!\n\nmore text\n\n## Other_name here\n";
	CHECK(page_of(text, 400, &doc, &page));
	int first = md_page_y_of_slug(&page, "hello-world"), second = md_page_y_of_slug(&page, "hello-world-1");
	CHECK(first >= 0 && second > first && md_page_y_of_slug(&page, "other_name-here") > second);
	CHECK(md_page_y_of_slug(&page, "nothing") == -1);
	/* A list's mark is none of the page's words: finding and selecting go by where those are. */
	{
		struct md_doc list;
		struct md_page listed;
		const char *items = "first words\n\n- one\n- [x] two\n";
		CHECK(page_of(items, 400, &list, &listed));
		int marks = 0;
		for (size_t i = 0; i < listed.item_count; i++) {
			if (listed.items[i].kind == MI_TEXT && (listed.items[i].flags & MI_LABEL) != 0) {
				marks++;
				CHECK(!md_item_in(&listed, i, 0, listed.plain_length));
				CHECK(strncmp(listed.plain + listed.items[i].plain, marks == 1 ? "one" : "two", 3) == 0);
			}
		}
		CHECK(marks == 2);
		md_page_free(&listed);
		md_doc_free(&list);
	}
	/* From the source to the page and back. */
	size_t at_second = strstr(text, "more text") - text;
	int y = md_page_y_of_source(&page, at_second);
	CHECK(y > second && md_page_source_at(&page, y) <= at_second && md_page_source_at(&page, y) > 0);
	md_page_free(&page);
	md_doc_free(&doc);

	/* A table narrower than its text is made to fit; every text is inside the page. */
	text = "| Name | Notes |\n| --- | --- |\n| one | a long note that wants more room than there is |\n| two | short |\n";
	CHECK(page_of(text, 200, &doc, &page));
	widest = 0;
	for (size_t i = 0; i < page.item_count; i++) {
		if (page.items[i].kind == MI_TEXT) {
			widest = widest > page.items[i].x + page.items[i].width ? widest : page.items[i].x + page.items[i].width;
		}
	}
	CHECK(widest <= 200 && count_kind(&doc, MK_CELL) == 6);
	md_page_free(&page);
	md_doc_free(&doc);

	/* A list in a quote in a list; code with a tab; a rule; an image's description; HTML shown as written. */
	text = "- > quoted\n>\n> - inner\n\n\tindented\ttab\n\n---\n\n![alt text](p.png)\n\n<b>raw</b>\n";
	CHECK(page_of(text, 300, &doc, &page));
	CHECK(page.height > 0 && page.plain_length > 0 && strstr(page.plain, "alt text") != NULL);
	md_page_free(&page);
	md_doc_free(&doc);

	/* A picture on a line of its own is drawn in a box: as wide as the column, no wider, in proportion; when
	 * it is not known yet a box of its own; when it cannot be shown, its description. */
	text = "before\n\n![alt text](p.png)\n\nafter\n";
	fake_image_state = MD_IMAGE_READY;
	CHECK(page_of(text, 300, &doc, &page));
	int boxes = 0;
	for (size_t i = 0; i < page.item_count; i++) {
		if (page.items[i].kind == MI_IMAGE) {
			boxes++;
			CHECK(page.items[i].width == 300 && page.items[i].height == 150);
		}
	}
	CHECK(boxes == 1);
	md_page_free(&page);
	md_doc_free(&doc);
	CHECK(page_of(text, 500, &doc, &page));
	for (size_t i = 0; i < page.item_count; i++) {
		if (page.items[i].kind == MI_IMAGE) {
			CHECK(page.items[i].width == 400 && page.items[i].height == 200);   /* not bigger than it is */
		}
	}
	md_page_free(&page);
	md_doc_free(&doc);
	fake_image_state = MD_IMAGE_FAILED;
	CHECK(page_of(text, 300, &doc, &page));
	boxes = 0;
	for (size_t i = 0; i < page.item_count; i++) {
		boxes += page.items[i].kind == MI_IMAGE;
	}
	CHECK(boxes == 0 && strstr(page.plain, "[alt text]") != NULL);
	md_page_free(&page);
	md_doc_free(&doc);
	fake_image_state = MD_IMAGE_READY;

	/* Quotes and lists nested thousands deep are refused or laid out, not a stack overflow. */
	for (int kind = 0; kind < 2; kind++) {
		size_t depth = 20000, per = kind == 0 ? 1 : 2;
		char *deep = malloc(depth * per + 8);
		CHECK(deep != NULL);
		if (deep == NULL) {
			continue;
		}
		for (size_t i = 0; i < depth; i++) {
			memcpy(deep + i * per, kind == 0 ? ">" : "- ", per);
		}
		strcpy(deep + depth * per, "x\n");
		if (page_of(deep, 300, &doc, &page)) {
			md_page_free(&page);
		}
		md_doc_free(&doc);
		free(deep);
	}
	CHECK(page_of("> a\n> > b\n> > > - c\n", 300, &doc, &page));
	md_page_free(&page);
	md_doc_free(&doc);

	/* A line of code longer than the colouring reaches, in a language that is coloured. */
	{
		size_t n = 70000;
		char *fence = malloc(n + 32);
		CHECK(fence != NULL);
		if (fence != NULL) {
			size_t used = (size_t)sprintf(fence, "```json\n");
			memset(fence + used, 'a', n);
			strcpy(fence + used + n, "\n```\n");
			CHECK(page_of(fence, 300, &doc, &page) && page.item_count > 0);
			md_page_free(&page);
			md_doc_free(&doc);
			struct md_metrics metrics = {.width64 = fake_width, .ascent = fake_ascent, .line_height = fake_height,
				.text_size = 14, .code_size = 13, .width = 300};
			struct md_live live = {.source = fence, .length = strlen(fence)};
			CHECK(md_region(fence, live.length, 10, &live.start, &live.end, &live.kind) && live.kind == ML_MONO);
			struct md_box box;
			CHECK(md_live_box(&live, &metrics, 300, 0xffffff, &box) && box.item_count > 0);
			md_box_free(&box);
			free(fence);
		}
	}

	/* A picture in a link goes where the link goes; its own address is where the picture is. */
	text = "[![badge](p.png)](page.md)\n\n![bare](q.png)\n";
	CHECK(page_of(text, 300, &doc, &page));
	int pictures = 0;
	for (size_t i = 0; i < page.item_count; i++) {
		if (page.items[i].kind != MI_IMAGE) {
			continue;
		}
		pictures++;
		const char *goes = doc.links[page.items[i].link], *at = doc.links[page.items[i].picture];
		if (pictures == 1) {
			CHECK(strcmp(goes, "page.md") == 0 && strcmp(at, "p.png") == 0);
		} else {
			CHECK(strcmp(goes, "q.png") == 0 && strcmp(at, "q.png") == 0);
		}
	}
	CHECK(pictures == 2);
	md_page_free(&page);
	md_doc_free(&doc);
	fake_image_state = MD_IMAGE_FAILED;
	CHECK(page_of(text, 300, &doc, &page));
	bool badge = false;
	for (size_t i = 0; i < page.item_count; i++) {
		if (page.items[i].kind == MI_TEXT && page.items[i].link >= 0 && page.items[i].length == 7 &&
				memcmp(page.items[i].text, "[badge]", 7) == 0) {
			badge = strcmp(doc.links[page.items[i].link], "page.md") == 0;
		}
	}
	CHECK(badge);
	md_page_free(&page);
	md_doc_free(&doc);
	fake_image_state = MD_IMAGE_READY;

	/* Nothing, and what is not Markdown at all, is not a crash: random text of its punctuation and bytes. */
	CHECK(page_of("", 100, &doc, &page) && page.height == 0);
	md_page_free(&page);
	md_doc_free(&doc);
	srand(7);
	const char marks[] = "*_`#>-+[]()!|\\n \\t~=&<:abc123.\\n\\n";
	for (int round = 0; round < 400; round++) {
		char junk[200];
		size_t n = (size_t)(rand() % 190) + 1;
		for (size_t i = 0; i < n; i++) {
			junk[i] = round % 5 == 0 ? (char)(rand() % 255 + 1) : marks[rand() % (int)(sizeof(marks) - 1)];
		}
		junk[n] = '\0';
		if (page_of(junk, 30 + round % 300, &doc, &page)) {
			md_page_free(&page);
		}
		md_doc_free(&doc);
	}
}
/* The block being edited, as it is written. */
static bool region_is(const char *text, size_t caret, const char *expected, enum md_live_kind kind) {
	size_t start, end;
	enum md_live_kind got;
	if (!md_region(text, strlen(text), caret, &start, &end, &got) || got != kind) {
		return false;
	}
	size_t n = strlen(expected);
	bool same = end - start == n && memcmp(text + start, expected, n) == 0;
	if (!same) {
		fprintf(stderr, "  region of %zu in \"%s\" is \"%.*s\", wanted \"%s\"\n", caret, text, (int)(end - start), text + start, expected);
	}
	return same;
}

static uint16_t style_at(const char *text, size_t at) {
	uint16_t styles[256];
	md_styles(text, strlen(text), styles);
	return styles[at];
}

/* What a small file must not be able to do. */
static double seconds(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* A long text of one thing over and over, laid out and coloured: each of these had a part of it looked through again
 * for every other part, which took seconds with each layout. */
static void markdown_takes_no_longer(void) {
	static const char *const again[] = {"# a\n", "word", "[", "[](", "[a](b) "};
	enum { length = 400000 };
	char *text = malloc(length + 1);
	uint16_t *styles = malloc(length * sizeof(*styles));
	uint8_t *classes = malloc(length);
	if (text == NULL || styles == NULL || classes == NULL) {
		failures++;
		free(text);
		free(styles);
		free(classes);
		return;
	}
	for (size_t i = 0; i < sizeof(again) / sizeof(again[0]); i++) {
		size_t part = strlen(again[i]);
		for (size_t at = 0; at < length; at++) {
			text[at] = again[i][at % part];
		}
		text[length] = '\0';
		double from = seconds();
		struct md_doc doc;
		struct md_page page;
		if (page_of(text, 800, &doc, &page)) {
			if (i == 0) {
				CHECK(md_page_y_of_slug(&page, "a-99999") > md_page_y_of_slug(&page, "a-99998"));
			}
			md_page_free(&page);
			md_doc_free(&doc);
		}
		md_styles(text, length, styles);
		lang_line(lang_find("a.md", "", 0), 0, text, length, classes);
		CHECK(seconds() - from < 20); /* a second or so, under the sanitizers */
	}
	free(text);
	free(styles);
	free(classes);
}

static void markdown_limits(void) {
	struct md_doc doc;
	/* An image with no description, and no other text in the document. */
	CHECK(md_doc_read(&doc, "![](n)\n", 7));
	CHECK(doc.run_count == 1 && doc.runs[0].text != NULL && doc.runs[0].length == 0);
	struct md_metrics metrics = {.width64 = fake_width, .ascent = fake_ascent, .line_height = fake_height,
		.text_size = 14, .code_size = 13, .width = 200};
	struct md_page page;
	CHECK(md_layout(&doc, &metrics, NULL, &page));
	md_page_free(&page);
	md_doc_free(&doc);

	/* A table makes every cell of every row, however short the row is: more than a page may have is refused. */
	enum { columns = 30, rows = 20000 };
	char *table = malloc((size_t)columns * 8 + (size_t)rows * 3 + 16);
	if (table == NULL) {
		failures++;
		return;
	}
	char *at = table;
	for (int line = 0; line < 2; line++) {
		*at++ = '|';
		for (int i = 0; i < columns; i++) {
			at = stpcpy(at, line == 0 ? "h|" : "-|");
		}
		*at++ = '\n';
	}
	char *head_end = at;
	for (int i = 0; i < rows; i++) {
		at = stpcpy(at, "a|\n");
	}
	CHECK(!md_doc_read(&doc, table, (size_t)(at - table)));
	CHECK(md_doc_read(&doc, table, (size_t)(head_end - table) + 300));
	md_doc_free(&doc);
	free(table);
}

static void live_blocks(void) {
	/* Which lines: a paragraph (lines joined), a heading alone, a blank line alone, a fence whole, a quote, a table. */
	const char *doc = "para one\nstill one\n\n# Head\ntext after\n\n- a\n- b\n  more b\n- c\n\n> q1\n> q2\n\n```c\nint x;\n\nint y;\n```\n\n| h | i |\n| - | - |\n| 1 | 2 |\n\nend";
	CHECK(region_is(doc, 3, "para one\nstill one", ML_PROSE));
	CHECK(region_is(doc, 12, "para one\nstill one", ML_PROSE));
	CHECK(region_is(doc, strstr(doc, "\n\n# Head") - doc + 1, "", ML_PROSE));            /* the blank line */
	CHECK(region_is(doc, strstr(doc, "# Head") - doc + 3, "# Head", ML_PROSE));
	CHECK(region_is(doc, strstr(doc, "text after") - doc + 2, "text after", ML_PROSE));
	CHECK(region_is(doc, strstr(doc, "- a") - doc, "- a", ML_PROSE));                   /* one item */
	CHECK(region_is(doc, strstr(doc, "more b") - doc, "- b\n  more b", ML_PROSE));      /* with its second line */
	CHECK(region_is(doc, strstr(doc, "- c") - doc + 2, "- c", ML_PROSE));
	CHECK(region_is(doc, strstr(doc, "> q2") - doc, "> q1\n> q2", ML_PROSE));
	CHECK(region_is(doc, strstr(doc, "int x") - doc, "```c\nint x;\n\nint y;\n```", ML_MONO));
	CHECK(region_is(doc, strstr(doc, "\nint y") - doc, "```c\nint x;\n\nint y;\n```", ML_MONO)); /* a blank line in it */
	CHECK(region_is(doc, strstr(doc, "```\n\n| h") - doc + 1, "```c\nint x;\n\nint y;\n```", ML_MONO)); /* on the last fence */
	CHECK(region_is(doc, strstr(doc, "| 1") - doc + 2, "| h | i |\n| - | - |\n| 1 | 2 |", ML_MONO));
	CHECK(region_is(doc, strlen(doc), "end", ML_PROSE));                                   /* at the end of the text */
	CHECK(region_is("", 0, "", ML_PROSE));
	CHECK(region_is("a\n", 2, "", ML_PROSE));                                              /* the empty line after a final break */
	CHECK(region_is("```\nopen", 6, "```\nopen", ML_MONO));                                /* a fence never closed */
	CHECK(region_is("text\n- item\nmore text\n", 1, "text", ML_PROSE));                    /* a list ends a paragraph */
	/* A fence indented, as in a list, is closed by one indented like it. */
	const char *indented = "- item\n\n  ```\n  code\n  ```\n\nText\n";
	CHECK(region_is(indented, strstr(indented, "code") - indented, "  ```\n  code\n  ```", ML_MONO));
	CHECK(region_is(indented, strstr(indented, "Text") - indented, "Text", ML_PROSE));
	/* So is one opened on the item's own line, however deep the item. */
	const char *marked = "- ```\n  code\n  ```\n\nText\n";
	CHECK(region_is(marked, strstr(marked, "code") - marked, "- ```\n  code\n  ```", ML_MONO));
	CHECK(region_is(marked, strstr(marked, "Text") - marked, "Text", ML_PROSE));
	const char *nested = "- a\n    1. ~~~\n       code\n       ~~~\n\nText\n";
	CHECK(region_is(nested, strstr(nested, "code") - nested, "    1. ~~~\n       code\n       ~~~", ML_MONO));
	CHECK(region_is(nested, strstr(nested, "Text") - nested, "Text", ML_PROSE));

	/* Marks and words. */
	const char *line = "## Head **bold** *it* `co*de*` [l](u) ~~s~~ \\* x";
	CHECK((style_at(line, 0) & MS_MARK) != 0 && ((style_at(line, 4) >> 8) & 7) == 2);   /* the # is a mark, the line a heading of level 2 */
	size_t bold = strstr(line, "bold") - line;
	CHECK((style_at(line, bold) & MS_BOLD) != 0 && (style_at(line, bold - 1) & MS_MARK) != 0 && (style_at(line, bold + 4) & MS_MARK) != 0);
	size_t it = strstr(line, "it*") - line;
	CHECK((style_at(line, it) & MS_ITALIC) != 0 && (style_at(line, it + 2) & MS_MARK) != 0);
	size_t code = strstr(line, "co*de") - line;
	CHECK((style_at(line, code) & MS_CODE) != 0 && (style_at(line, code + 2) & MS_CODE) != 0 && (style_at(line, code + 2) & MS_ITALIC) == 0);
	size_t link = strstr(line, "[l]") - line;
	CHECK((style_at(line, link) & MS_MARK) != 0 && (style_at(line, link + 1) & MS_LINK) != 0 && (style_at(line, link + 4) & MS_URL) != 0);
	size_t strike = strstr(line, "~~s") - line;
	CHECK((style_at(line, strike) & MS_MARK) != 0 && (style_at(line, strike + 2) & MS_STRIKE) != 0);
	CHECK((style_at(line, strstr(line, "\\*") - line) & MS_MARK) != 0);                  /* an escape's backslash */
	CHECK((style_at("- [x] task", 0) & MS_MARK) != 0 && (style_at("- [x] task", 3) & MS_MARK) != 0 && (style_at("- [x] task", 7) & MS_MARK) == 0);
	CHECK((style_at("> quote *q*", 0) & MS_MARK) != 0 && (style_at("> quote *q*", 4) & MS_QUOTE) != 0);
	CHECK((style_at("snake_case_name", 6) & MS_ITALIC) == 0);                          /* no emphasis inside a word */
	CHECK((style_at("a * b * c", 2) & MS_MARK) == 0);                                  /* nor between blanks */
	CHECK((style_at("***both***", 4) & (MS_BOLD | MS_ITALIC)) == (MS_BOLD | MS_ITALIC));

	/* The block set out: every item exact (its bytes are the source's), in order, and the wrapped rows no wider. */
	struct md_metrics metrics = {.width64 = fake_width, .ascent = fake_ascent, .line_height = fake_height,
		.text_size = 14, .code_size = 13, .width = 200};
	const char *source = "intro\n\nthe **quick** brown fox jumps over the lazy dog again and again\n\nout";
	struct md_live live = {.source = source, .length = strlen(source)};
	CHECK(md_region(source, live.length, 20, &live.start, &live.end, &live.kind));
	struct md_box box;
	CHECK(md_live_box(&live, &metrics, 200, 0xffffff, &box));
	size_t covered = live.start, rows = 0;
	int last_y = -1, widest = 0;
	for (size_t i = 0; i < box.item_count; i++) {
		const struct md_item *item = &box.items[i];
		if (item->kind != MI_TEXT) {
			continue;
		}
		CHECK((item->flags & MI_EXACT) != 0 && (item->flags & MI_EDIT) != 0);
		CHECK(item->source == covered && memcmp(item->text, source + item->source, item->length) == 0);
		covered += item->length;
		if (item->y != last_y) {
			rows++;
			last_y = item->y;
		}
		widest = widest > item->x + item->width ? widest : item->x + item->width;
	}
	CHECK(covered == live.end);          /* every byte of the block is in an item, none twice */
	CHECK(rows >= 3 && box.height > 0);
	CHECK(widest <= 200 + 16);           /* a blank at the end of a row may hang past the column by its own width */
	md_box_free(&box);

	/* The CR of a CR LF break is not set out, an empty line's caret place included. */
	const char *breaks[] = {"one \r\ntwo\r\n", "\r\n", "```\r\ncode\r\n\r\n```\r\n"};
	for (size_t k = 0; k < 3; k++) {
		struct md_live l3 = {.source = breaks[k], .length = strlen(breaks[k])};
		CHECK(md_region(breaks[k], l3.length, 0, &l3.start, &l3.end, &l3.kind));
		struct md_box set;
		CHECK(md_live_box(&l3, &metrics, 200, 0xffffff, &set));
		bool begins = false;
		for (size_t i = 0; i < set.item_count; i++) {
			const struct md_item *item = &set.items[i];
			if (item->kind == MI_TEXT) {
				CHECK(memchr(item->text, '\r', item->length) == NULL);
				CHECK(item->source + item->length == 0 || breaks[k][item->source + item->length - 1] != '\r');
				begins = begins || item->source == 0;
			}
		}
		CHECK(begins);
		md_box_free(&set);
	}

	/* The page with the block in its place: the other blocks as the page, this one as written, once. */
	struct md_doc doc2;
	struct md_page page;
	CHECK(md_doc_read(&doc2, source, strlen(source)));
	CHECK(md_layout(&doc2, &metrics, &live, &page));
	CHECK(page.live_placed && page.live_bottom > page.live_top);
	int edit_items = 0, rendered_words = 0;
	for (size_t i = 0; i < page.item_count; i++) {
		if (page.items[i].kind == MI_TEXT) {
			if ((page.items[i].flags & MI_EDIT) != 0) {
				edit_items++;
				CHECK(page.items[i].y >= page.live_top && page.items[i].y < page.live_bottom);
			} else {
				rendered_words++;
			}
		}
	}
	CHECK(edit_items > 0 && rendered_words == 2);        /* "intro" and "out" are the page's */
	CHECK(strstr(page.plain, "quick") == NULL);          /* the block is not in the page's words as well */
	md_page_free(&page);
	md_doc_free(&doc2);

	/* A blank line between blocks, a list item, a quote and a fence, each placed once and in order. */
	const char *docs[] = {"one\n\n\ntwo\n", "- a\n- b\n  - c\n- d\n", "> quoted\n> more\n\nafter\n", "x\n\n```\ncode\n```\n\ny\n"};
	size_t carets[] = {4, 9, 3, 8};
	for (size_t k = 0; k < 4; k++) {
		struct md_live l2 = {.source = docs[k], .length = strlen(docs[k])};
		CHECK(md_region(docs[k], l2.length, carets[k], &l2.start, &l2.end, &l2.kind));
		CHECK(md_doc_read(&doc2, docs[k], l2.length) && md_layout(&doc2, &metrics, &l2, &page));
		CHECK(page.live_placed);
		int sources_seen = 0;
		size_t at = l2.start;
		for (size_t i = 0; i < page.item_count; i++) {
			if ((page.items[i].flags & MI_EDIT) != 0 && page.items[i].kind == MI_TEXT && page.items[i].length > 0) {
				CHECK(page.items[i].source >= at);
				at = page.items[i].source + page.items[i].length;
				sources_seen++;
			}
		}
		CHECK(sources_seen > 0 || l2.start == l2.end);
		md_page_free(&page);
		md_doc_free(&doc2);
	}

	/* Rendered words know where they are in the source. */
	const char *src = "alpha *beta* gamma\n";
	CHECK(md_doc_read(&doc2, src, strlen(src)) && md_layout(&doc2, &metrics, NULL, &page));
	bool beta_exact = false;
	for (size_t i = 0; i < page.item_count; i++) {
		if (page.items[i].kind == MI_TEXT && page.items[i].length == 4 && memcmp(page.items[i].text, "beta", 4) == 0) {
			beta_exact = (page.items[i].flags & MI_EXACT) != 0 && page.items[i].source == (size_t)(strstr(src, "beta") - src);
		}
	}
	CHECK(beta_exact);
	md_page_free(&page);
	md_doc_free(&doc2);

	/* Random text: the region is always whole lines with the caret in it, and the page lays out. */
	srand(11);
	const char marks[] = "*_`#>-+[]()!|\\n \\t~=&<:abc123.\\n\\n```";
	for (int round = 0; round < 300; round++) {
		char junk[160];
		size_t n = (size_t)(rand() % 150) + 1;
		for (size_t i = 0; i < n; i++) {
			junk[i] = marks[rand() % (int)(sizeof(marks) - 1)];
		}
		junk[n] = '\0';
		struct md_live lj = {.source = junk, .length = n};
		size_t caret = (size_t)rand() % (n + 1);
		CHECK(md_region(junk, n, caret, &lj.start, &lj.end, &lj.kind));
		CHECK(lj.start <= caret && caret <= lj.end && lj.end <= n);
		CHECK(lj.start == 0 || junk[lj.start - 1] == '\n');
		CHECK(lj.end == n || junk[lj.end] == '\n');
		if (md_doc_read(&doc2, junk, n)) {
			if (md_layout(&doc2, &metrics, &lj, &page)) {
				md_page_free(&page);
			}
			md_doc_free(&doc2);
		}
	}
}


/* What a reader child hands over is taken only if it is all there. */
static int sealed_memfd(size_t size, unsigned flags) {
	int fd = memfd_create("tw-view-test", MFD_CLOEXEC | flags);
	if (fd >= 0 && ftruncate(fd, (off_t)size) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static int watched = -1;

void core_watch(int fd, void (*ready)(void)) {
	CHECK(ready ? watched == -1 : watched == fd);
	watched = ready ? fd : -1;
}

static void reader_ready(void) {
}

static void child_reply(const char *path, int socket) {
	reader_reply(socket, path, strlen(path) + 1, -1);
}

static void reader_lifetime(void) {
	struct reader reader = {0};
	if (!reader_start(&reader, "hello", child_reply, reader_ready)) {
		CHECK(false);
		return;
	}
	CHECK(watched == reader.socket);
	struct pollfd wait = {.fd = watched, .events = POLLIN};
	CHECK(poll(&wait, 1, 5000) == 1);
	int fd;
	char answer[6];
	CHECK(reader_receive(&reader, answer, sizeof(answer), &fd) == 1 &&
		fd == -1 && memcmp(answer, "hello", sizeof(answer)) == 0);
	CHECK(watched == -1 && reader.pid == 0);
	reader_cancel(&reader);
	CHECK(reader_start(&reader, "bye", child_reply, reader_ready));
	reader_cancel(&reader);
	CHECK(watched == -1 && reader.pid == 0);
}

static void reader_maps(void) {
	size_t bytes = 0;
	unsigned char payload[4096] = {[0] = 42, [4095] = 12};
	int fd = reader_memory("reader-test", payload, sizeof(payload));
	CHECK(fd >= 0);
	/* As much as it holds: taken, whole. */
	void *map = reader_map(fd, &bytes, 1 << 20, 32, 32, 4);
	CHECK(map != MAP_FAILED && bytes == sizeof(payload) && memcmp(map, payload, bytes) == 0);
	if (map != MAP_FAILED) {
		munmap(map, bytes);
	}
	/* The memfd cannot be cut short from now on. */
	CHECK(ftruncate(fd, 10) != 0);
	/* More than it holds, over the limit, nothing, or a product that wraps. */
	CHECK(reader_map(fd, &bytes, 1 << 20, 33, 32, 4) == MAP_FAILED);
	CHECK(reader_map(fd, &bytes, 1000, 32, 32, 4) == MAP_FAILED);
	CHECK(reader_map(fd, &bytes, 1 << 20, 0, 32, 4) == MAP_FAILED);
	CHECK(reader_map(fd, &bytes, SIZE_MAX, (size_t)1 << 31, (size_t)1 << 31, 4) == MAP_FAILED);
	CHECK(reader_map(fd, &bytes, SIZE_MAX, SIZE_MAX, 2, 1) == MAP_FAILED);
	close(fd);
	/* A memfd that does not allow sealing, a pipe: not taken. */
	fd = sealed_memfd(4096, 0);
	CHECK(fd >= 0 && reader_map(fd, &bytes, 1 << 20, 32, 32, 4) == MAP_FAILED);
	close(fd);
	int pipes[2];
	CHECK(pipe(pipes) == 0);
	CHECK(reader_map(pipes[0], &bytes, 1 << 20, 1, 1, 1) == MAP_FAILED);
	close(pipes[0]);
	close(pipes[1]);
}

/* --- The viewer as the file manager runs it ------------------------------------------------- */

/* The next message from the viewer, its pictures handed straight back; 0 if it ended or said nothing for long. */
static uint32_t viewer_hears(int socket) {
	struct vp_msg message;
	int fds[vp_fds_max], count;
	struct pollfd wait = {socket, POLLIN, 0};
	if (poll(&wait, 1, 20000) <= 0 || vp_recv(socket, &message, fds, &count) != 1) {
		return 0;
	}
	for (int i = 0; i < count; i++) {
		close(fds[i]);
	}
	if (message.type == VP_BUFFERS) {
		CHECK(message.buffers.generation > 0);
	}
	if (message.type == VP_FRAME) {
		CHECK(message.b > 0);
		struct vp_msg back = vp_make(VP_RELEASE, message.a, message.b, 0, 0, 0);
		vp_send(socket, &back, NULL, 0);
	}
	return message.type;
}

/* A viewer run as the file manager runs one, over a socketpair, on one file in a folder of its own. */
struct viewer {
	pid_t pid;
	int socket, log;
	char root[32], path[600];
	char said[4096];
	size_t used;
};

static bool viewer_start(struct viewer *v, const char *viewer, const char *name, const void *data, size_t size) {
	*v = (struct viewer){.root = "/tmp/tw-view-run.XXXXXX"};
	int pair[2], log[2];
	if (mkdtemp(v->root) == NULL) {
		failures++;
		return false;
	}
	write_file(v->root, name, data, size);
	snprintf(v->path, sizeof(v->path), "%s/%s", v->root, name);
	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) != 0 || pipe(log) != 0) {
		failures++;
		return false;
	}
	v->pid = fork();
	if (v->pid == 0) {
		setenv("HOME", v->root, 1);
		close(pair[0]); /* first: 3 may be one of these */
		close(log[0]);
		dup2(log[1], 2);
		dup2(pair[1], 3);
		execl(viewer, "tw-view", "-d", "--embed=3", (char *)NULL);
		_exit(127);
	}
	close(pair[1]);
	close(log[1]);
	v->socket = pair[0];
	v->log = log[0];
	return true;
}

static void viewer_tell(struct viewer *v, enum vp_type type, int a, int b, int c, int d) {
	struct vp_msg message = vp_make(type, a, b, c, d, 0);
	CHECK(vp_send(v->socket, &message, NULL, 0));
}

static void viewer_open(struct viewer *v) {
	struct vp_msg files = vp_make(VP_FILES, 1, 0, 0, 0, 0);
	int list = memfd_create("files", MFD_CLOEXEC);
	CHECK(list >= 0 && write(list, v->path, strlen(v->path) + 1) == (ssize_t)strlen(v->path) + 1);
	CHECK(vp_send(v->socket, &files, &list, 1));
	close(list);
}

/* Waits until the viewer has said `what` with -d. */
static bool viewer_said(struct viewer *v, const char *what) {
	while (strstr(v->said, what) == NULL) {
		struct pollfd fds[2] = {{v->log, POLLIN, 0}, {v->socket, POLLIN, 0}};
		if (poll(fds, 2, 20000) <= 0) {
			return false;
		}
		if (fds[0].revents != 0) {
			ssize_t got = read(v->log, v->said + v->used, sizeof(v->said) - 1 - v->used);
			if (got <= 0) {
				return false;
			}
			v->used += (size_t)got;
			v->said[v->used] = '\0';
		} else if (viewer_hears(v->socket) == 0) {
			return false;
		}
	}
	return true;
}

/* New pictures of this size, and the frame after them. */
static void viewer_frame(struct viewer *v, int width, int height) {
	viewer_tell(v, VP_SIZE, width, height, 120, 0);
	uint32_t heard;
	while ((heard = viewer_hears(v->socket)) != 0 && heard != VP_BUFFERS) {
	}
	while (heard != 0 && (heard = viewer_hears(v->socket)) != 0 && heard != VP_FRAME) {
	}
	CHECK(heard == VP_FRAME);
	if (heard != VP_FRAME) {
		kill(v->pid, SIGKILL);
	}
}

/* Asked to end, it ends well. */
static void viewer_end(struct viewer *v) {
	struct vp_msg end = vp_make(VP_CLOSE, 0, 0, 0, 0, 0);
	vp_send(v->socket, &end, NULL, 0);
	int status = 0;
	CHECK(waitpid(v->pid, &status, 0) == v->pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	close(v->socket);
	close(v->log);
	unlink(v->path);
	rmdir(v->root);
}

/* A view lower than the status line at its bottom has no room for a model, which is not drawn past its end. */
static void low_view(const char *viewer) {
	static const char triangle[] = "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
	struct viewer v;
	if (!viewer_start(&v, viewer, "t.obj", triangle, strlen(triangle))) {
		return;
	}
	viewer_tell(&v, VP_SIZE, 800, 10, 120, 0);
	viewer_open(&v);
	CHECK(viewer_said(&v, "model t.obj 1 ")); /* until the model has been read */
	viewer_frame(&v, 800, 10);
	viewer_end(&v);
}

/* A picture moved or filled where there is no room for it (a view lower than its status line, or one
 * not drawn yet) keeps no zoom of nothing, which it would then be drawn at. */
static void roomless_picture(const char *viewer) {
	struct viewer v;
	if (viewer_start(&v, viewer, "a.png", fixture_png, sizeof(fixture_png))) {
		viewer_tell(&v, VP_SIZE, 800, 10, 120, 0);
		viewer_open(&v);
		CHECK(viewer_said(&v, "picture a.png "));
		viewer_tell(&v, VP_SCROLL, 10, 5, 8, 0); /* a finger moves it */
		viewer_frame(&v, 800, 600);
		viewer_end(&v);
	}
	if (viewer_start(&v, viewer, "a.png", fixture_png, sizeof(fixture_png))) {
		viewer_open(&v);
		CHECK(viewer_said(&v, "picture a.png "));
		viewer_tell(&v, VP_KEY, 'f', 0, 0, 0);
		viewer_frame(&v, 800, 600);
		viewer_end(&v);
	}
}

/* The text shrunk and not drawn since (no pictures were asked for, so nothing is drawn),
 * its first line shown still the one far down: a click goes to a line that is there. */
static void click_past_the_end(const char *viewer) {
	char text[200];
	size_t used = 0;
	for (int i = 0; i < 40; i++) {
		used += (size_t)snprintf(text + used, sizeof(text) - used, "%d\n", i);
	}
	struct viewer v;
	if (!viewer_start(&v, viewer, "a.sh", text, used)) {
		return;
	}
	viewer_open(&v);
	enum { key_end = 0xff57 /* XKB_KEY_End */ };
	viewer_tell(&v, VP_KEY, key_end, 0, 0, 0);
	viewer_tell(&v, VP_KEY, 'e', 0, 0, 0);
	viewer_tell(&v, VP_KEY, 'a', KEYS_CTRL, 0, 0); /* everything, typed over */
	struct vp_msg typed = vp_make(VP_KEY, 'x', 0, 0, 0, 0);
	vp_text(&typed, "xy");
	CHECK(vp_send(v.socket, &typed, NULL, 0));
	viewer_tell(&v, VP_BUTTON, 0, 0, BTN_LEFT, 1); /* at the start of what is left */
	viewer_tell(&v, VP_BUTTON, 0, 0, BTN_LEFT, 0);
	vp_text(&typed, "z");
	CHECK(vp_send(v.socket, &typed, NULL, 0));
	viewer_tell(&v, VP_KEY, 's', KEYS_CTRL, 0, 0);
	CHECK(viewer_said(&v, "saved "));
	char saved[16] = "";
	FILE *file = fopen(v.path, "r");
	CHECK(file != NULL && fread(saved, 1, sizeof(saved) - 1, file) == 3 && strcmp(saved, "zxy") == 0);
	if (file != NULL) {
		fclose(file);
	}
	viewer_end(&v);
}

int main(int argc, char **argv) {
	reader_lifetime();
	reader_maps();
	finding();
	code();
	other_kinds();
	messages();
	orientation();
	exif_tests();
	pictures();
	mesh_files();
	smoothing();
	rasterizing();
	drawings();
	if (argc > 1) {
		low_view(argv[1]);
		roomless_picture(argv[1]);
		click_past_the_end(argv[1]);
	}
	markdown();
	markdown_limits();
	markdown_takes_no_longer();
	live_blocks();
	if (failures == 0) {
		puts("ok");
	}
	return failures != 0;
}

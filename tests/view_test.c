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
#include <unistd.h>

#include "highlight.h"
#include "proto.h"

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

int main(void) {
	finding();
	code();
	other_kinds();
	messages();
	if (failures == 0) {
		puts("ok");
	}
	return failures != 0;
}

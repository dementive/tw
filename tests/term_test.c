#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "screen.h"
#include "paste.h"

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); return 1; } } while (0)
#define feed(str) term_feed(&t, str, sizeof(str) - 1)

static char title[512], reply[64];
static int titles, repaints;

static void damaged(int first, int end) {
	repaints++;
}

static void responded(const char *bytes, size_t n, void *data) {
	snprintf(reply, sizeof(reply), "%.*s", (int)n, bytes);
}

static void titled(const char *value) {
	titles++;
	snprintf(title, sizeof(title), "%s", value);
}

/* One byte per read forces the ordinary control, SGR and scroll paths.
 * Compare all cells, including the rows that went into history. */
static int check_reads(const char *sample, size_t size) {
	struct terminal t = {0}, split = {0};
	term_open(&t, 5, 16);
	term_open(&split, 5, 16);
	term_feed(&t, sample, size);
	for (size_t i = 0; i < size; i++) {
		term_feed(&split, sample + i, 1);
	}
	CHECK(t.count == split.count && t.pushed == split.pushed && t.alternate == split.alternate);
	CHECK(t.cursor.row == split.cursor.row && t.cursor.col == split.cursor.col);
	for (int i = -t.count; i < t.rows; i++) {
		for (int j = 0; j < t.cols; j++) {
			VTermScreenCell cell = term_cell(&t, i, j);
			VTermScreenCell other = term_cell(&split, i, j);
			CHECK(!memcmp(cell.chars, other.chars, sizeof(cell.chars)) && cell.width == other.width);
			CHECK(!memcmp(&cell.attrs, &other.attrs, sizeof(cell.attrs)));
			CHECK(vterm_color_is_equal(&cell.fg, &other.fg) && vterm_color_is_equal(&cell.bg, &other.bg));
		}
	}
	term_prompt(&t, true);
	term_prompt(&split, true);
	CHECK(t.offset == split.offset);
	term_close(&split);
	term_close(&t);
	return 0;
}

int main(void) {
	struct terminal t = {.title_changed = titled};
	term_open(&t, 3, 12);
	VTermColor blue;
	vterm_state_get_palette_color(vterm_obtain_state(t.vt), 4, &blue);
	CHECK(blue.rgb.red == palette[4] >> 16);
	int len, count;
	const struct text_run *runs;
	feed("ab");
	const char *text = term_ascii(&t, 0, &len, &runs, &count);
	CHECK(text && len == 2 && !memcmp(text, "ab", 2));
	feed("c\033[2D\033[38;2;1;2;3mX\033[0m");
	VTermScreenCell cell = term_cell(&t, 0, 1);
	CHECK(cell.chars[0] == 'X' && cell.fg.rgb.red == 1 && cell.fg.rgb.blue == 3);
	feed("\033]2;hel");
	feed("lo\007");
	CHECK(!strcmp(title, "hello"));
	feed("\033]2;hello\007");
	CHECK(titles == 1);
	feed("\033]2;hell\007");
	CHECK(titles == 2 && !strcmp(title, "hell"));
	feed("\033[?1049haway");
	CHECK(t.alternate);
	feed("\033[?1049l");
	CHECK(!t.alternate && term_cell(&t, 0, 1).chars[0] == 'X');
	feed("\r\n\xe7");
	feed("\x95\x8c" "e\xcc\x81");
	CHECK(term_cell(&t, 1, 0).width == 2);
	t.anchor = 0;
	t.tip = 23;
	char *copy = term_copy(&t);
	CHECK(copy && !strcmp(copy, "aXc\n界é"));
	free(copy);
	feed("\rQ");
	CHECK(term_cell(&t, 1, 0).width == 1 && !term_cell(&t, 1, 1).chars[0]);
	feed("\r界\r\033[Cxy");
	CHECK(!term_cell(&t, 1, 0).chars[0] && term_cell(&t, 1, 1).chars[0] == 'x');
	feed("\r\nthree\r\nfour");
	CHECK(t.count == 1);
	term_scroll(&t, 1);
	CHECK(term_cell(&t, 0, 1).chars[0] == 'X');
	term_resize(&t, 4, 12);
	CHECK(!t.offset && !t.count && term_cell(&t, 0, 1).chars[0] == 'X');
	feed("\033[2J\033[Habcdefghijklmnop");
	term_resize(&t, 4, 8);
	CHECK(term_cell(&t, 1, 0).chars[0] == 'i');
	for (int i = 0; i < history_lines + 20; i++) {
		feed("\r\nline");
	}
	CHECK(t.count == history_lines && t.bytes < 16 * history_lines);
	size_t bytes = t.bytes;
	term_resize(&t, 4, 14);
	CHECK(t.count == history_lines && t.bytes == bytes);
	t.anchor = 0;
	t.tip = history_lines * t.cols - 1;
	copy = term_copy(&t);
	CHECK(copy && strlen(copy) == history_lines * 5 - 1);
	CHECK(!strncmp(copy, "line\nline", 9));
	free(copy);
	term_resize(&t, 4, 8);
	CHECK(term_find(&t, "line", false, false) && t.anchor == 0);
	feed("\r\nline");
	CHECK(t.anchor == -1);
	term_scroll(&t, history_lines);
	feed("\r\nnext");
	CHECK(t.offset == history_lines);
	feed("\033[3J");
	CHECK(!t.count && !t.offset && !t.bytes);
	term_close(&t);
	t = (struct terminal){0};
	term_open(&t, 3, 8);
	feed("abcdefghijk\r\nabc def");
	CHECK(term_find(&t, "GhI", true, false));
	copy = term_copy(&t);
	CHECK(copy && !strcmp(copy, "ghi"));
	free(copy);
	CHECK(!term_find(&t, "kabc", true, false));
	feed("\r\nlast\r\nmore");
	CHECK(t.count == 2 && term_find(&t, "ghij", true, false));
	CHECK(t.offset == 2);
	copy = term_copy(&t);
	CHECK(copy && !strcmp(copy, "ghij"));
	free(copy);
	CHECK(term_find(&t, "abc", true, false) && t.anchor == 16);
	CHECK(term_find(&t, "abc", true, true) && t.anchor == 0);
	CHECK(term_find(&t, "abc", true, true) && t.anchor == 16);
	CHECK(term_find(&t, "abc", false, true) && t.anchor == 0);
	feed("\r\nnew");
	CHECK(t.offset == 3 && term_top(&t) == 0);
	term_select(&t, 21, 2);
	copy = term_copy(&t);
	CHECK(copy && !strcmp(copy, "def"));
	free(copy);
	term_select(&t, 21, 3);
	copy = term_copy(&t);
	CHECK(copy && !strcmp(copy, "abc def"));
	free(copy);
	feed("\r\n界é");
	CHECK(term_find(&t, "界é", true, false));
	copy = term_copy(&t);
	CHECK(copy && !strcmp(copy, "界é"));
	free(copy);
	feed("\033[?1049h");
	CHECK(!term_find(&t, "abc", true, false));
	feed("\033[?1049l");
	term_resize(&t, 4, 10);
	CHECK(term_find(&t, "abc", true, false));
	term_close(&t);
	t = (struct terminal){0};
	term_open(&t, 3, 12);
	feed("plain text\r\n\033[1;31mred\033[0m\r\n界é\r\nend\r\nend\r\nend");
	CHECK(t.count == 3);
	term_scroll(&t, 3);
	CHECK(term_cell(&t, 0, 1).chars[0] == 'l');
	cell = term_cell(&t, 1, 0);
	CHECK(cell.attrs.bold && VTERM_COLOR_IS_INDEXED(&cell.fg) && cell.fg.indexed.idx == 1);
	CHECK(term_cell(&t, 2, 0).width == 2 && term_cell(&t, 2, 2).chars[1] == 0x301);
	term_resize(&t, 6, 12);
	CHECK(!t.count && term_cell(&t, 0, 1).chars[0] == 'l');
	CHECK(term_cell(&t, 1, 0).attrs.bold && term_cell(&t, 2, 0).width == 2);
	term_close(&t);
	t = (struct terminal){.write = responded};
	term_open(&t, 3, 10);
	feed("\033[?20");
	feed("26h");
	CHECK(t.sync);
	feed("\033[?2026$p");
	CHECK(!strcmp(reply, "\033[?2026;1$y"));
	feed("\033[?2026l");
	CHECK(!t.sync);
	feed("\033[>3u\033[=4;2u\033[?u");
	CHECK(!strcmp(reply, "\033[?7u"));
	feed("\033[?1049h\033[?u");
	CHECK(!strcmp(reply, "\033[?0u"));
	feed("\033[?1049l\033[<u\033[?u");
	CHECK(!strcmp(reply, "\033[?0u"));
	feed("\033]133;A\007https://example.org/path\r\n");
	feed("second\r\n\033]133;A\007third\r\nlast\r\n");
	term_prompt(&t, true);
	CHECK(t.offset > 0);
	term_prompt(&t, true);
	CHECK(term_top(&t) == 0);
	char *url = term_url(&t, 12);
	CHECK(url && !strcmp(url, "https://example.org/path"));
	free(url);
	term_resize(&t, 3, 6);
	CHECK(term_find(&t, "https://example.org/path", true, false));
	copy = term_copy(&t);
	CHECK(copy && !strcmp(copy, "https://example.org/path"));
	free(copy);
	term_resize(&t, 6, 24);
	CHECK(term_find(&t, "second", true, false));
	CHECK(term_find(&t, "example.org/path", true, false));
	CHECK(!term_find(&t, "pathsecond", true, false));
	term_close(&t);

	t = (struct terminal){0};
	term_open(&t, 4, 12);
	feed("👩");
	feed("‍💻");
	feed("🇬");
	feed("🇧");
	feed("👍🏽é❤️");
	CHECK(t.cursor.col == 9);
	CHECK(term_cell(&t, 0, 0).chars[2] == 0x1f4bb);
	CHECK(term_cell(&t, 0, 2).chars[1] == 0x1f1e7);
	CHECK(term_cell(&t, 0, 4).chars[1] == 0x1f3fd);
	term_resize(&t, 4, 5);
	CHECK(term_find(&t, "👩‍💻🇬🇧👍🏽é❤️", true, false));
	copy = term_copy(&t);
	CHECK(copy && !strcmp(copy, "👩‍💻🇬🇧👍🏽é❤️"));
	free(copy);
	term_resize(&t, 4, 16);
	feed("!");
	CHECK(term_cell(&t, 0, 9).chars[0] == '!');
	term_close(&t);
	/* A resize before first use of the alternate grid, and rows that
	 * look alike until a style, the last cell or a combining mark differs. */
	t = (struct terminal){0};
	term_open(&t, 2, 5);
	term_resize(&t, 5, 10);
	feed("\033[?1049hfoo\r\nfoo\r\n\033[1mfoo\033[0m\r\nfoó\r\nfoo      !");
	CHECK(t.alternate && term_same_rows(&t, 0, 1));
	for (int row = 2; row < 5; row++) {
		CHECK(!term_same_rows(&t, 0, row));
	}
	feed("\033[?1049l");
	CHECK(!t.alternate && !term_cell(&t, 0, 0).chars[0]);
	/* Selective erase keeps protected cells. A normal erase uses the
	 * background but drops the previous text attributes. */
	feed("\033[1\"qA\033[0\"qB\033[?2J");
	CHECK(term_cell(&t, 0, 0).chars[0] == 'A' && !term_cell(&t, 0, 1).chars[0]);
	feed("\033[1;44m\033[2J");
	cell = term_cell(&t, 0, 0);
	CHECK(!cell.chars[0] && !cell.attrs.bold && VTERM_COLOR_IS_INDEXED(&cell.bg) && cell.bg.indexed.idx == 4);
	feed("\033#6\033[2K");
	CHECK(term_cell(&t, 0, 0).attrs.dwl);
	term_close(&t);
	/* Repetition needs a preceding glyph, respects its width and leaves
	 * the last column available until it has actually been filled. */
	t = (struct terminal){0};
	term_open(&t, 3, 6);
	feed("\033[3ba\033[4bZ!");
	CHECK(term_cell(&t, 0, 4).chars[0] == 'a' && term_cell(&t, 0, 5).chars[0] == 'Z');
	CHECK(term_cell(&t, 1, 0).chars[0] == '!');
	feed("界\033[3b");
	CHECK(term_cell(&t, 1, 3).width == 2 && !term_cell(&t, 1, 5).chars[0]);
	feed("\033c\033[2b");
	CHECK(!term_cell(&t, 0, 0).chars[0]);
	term_close(&t);
	/* Split writes, overwrites and a gap. A hidden cursor moving
	 * alone changes no pixels. */
	t = (struct terminal){0};
	term_open(&t, 3, 12);
	feed("\033[?25l");
	t.damage = damaged;
	feed("\033[2;1H");
	CHECK(!repaints);
	feed("ab");
	feed("cd\rXY");
	text = term_ascii(&t, 1, &len, &runs, &count);
	CHECK(repaints && text && len == 4 && !memcmp(text, "XYcd", 4));
	feed("\033[7Gz");
	CHECK(!term_cell(&t, 1, 5).chars[0] && term_cell(&t, 1, 6).chars[0] == 'z');
	feed("\r\nabc");
	feed("\xcc");
	feed("\x81\033(0qq\033(B");
	CHECK(term_cell(&t, 2, 2).chars[1] == 0x301 && term_cell(&t, 2, 3).chars[0] == 0x2500);
	feed("\033[0m\033[2J\033[Hfirst\r\nsecond\r\nthird\r\nfourth");
	feed("\033[?1049halt");
	term_resize(&t, 4, 14);
	feed("\033[?1049l");
	CHECK(term_cell(&t, 0, 0).chars[0] == 'f' && term_cell(&t, 3, 1).chars[0] == 'o');
	term_close(&t);
	/* Tabs leave unwritten cells. Reading or searching them does not
	 * expand the row. A later edit across a style boundary keeps its neighbours. */
	t = (struct terminal){0};
	term_open(&t, 4, 16);
	feed("a\tb\r\n\033[31mred\033[m plain\033[32mgreen\033[m");
	CHECK(term_find(&t, "a       b", true, false));
	text = term_ascii(&t, 0, &len, &runs, &count);
	CHECK(text && len == 9 && !text[7] && text[8] == 'b' && !count);
	text = term_ascii(&t, 1, &len, &runs, &count);
	CHECK(text && count == 2 && runs[0].end == 3 && runs[1].start == 9 && runs[1].end == 14);
	feed("\033[2;3HXY");
	CHECK(term_cell(&t, 1, 1).fg.indexed.idx == 1 && term_cell(&t, 1, 10).fg.indexed.idx == 2);
	cell = term_cell(&t, 1, 2);
	CHECK(cell.chars[0] == 'X' && VTERM_COLOR_IS_DEFAULT_FG(&cell.fg));
	feed("\033[?5h");
	CHECK(!term_ascii(&t, 0, &len, &runs, &count) && term_cell(&t, 0, 0).attrs.reverse);
	feed("\033[?5l\033[3;1H界語字");
	feed("\xcc\x81");
	CHECK(term_cell(&t, 2, 4).chars[1] == 0x301);
	feed("\033[3;4H!");
	CHECK(term_cell(&t, 2, 0).width == 2 && !term_cell(&t, 2, 2).chars[0]);
	CHECK(term_cell(&t, 2, 3).chars[0] == '!' && term_cell(&t, 2, 4).width == 2);
	feed("\033[3;4H\033[@");
	CHECK(!term_cell(&t, 2, 3).chars[0] && term_cell(&t, 2, 4).chars[0] == '!');
	CHECK(term_cell(&t, 2, 5).chars[1] == 0x301);
	feed("\033[P");
	CHECK(term_cell(&t, 2, 4).chars[1] == 0x301);
	term_close(&t);

	/* Scroll both ways inside a region, then through a wrapped ring.
	 * Shrinking the alternate screen must leave the primary intact. */
	t = (struct terminal){0};
	term_open(&t, 5, 6);
	feed("A\r\nB\r\nC\r\nD\r\nE\033[2;4r\033[4;1H\r\nF");
	CHECK(!t.count && term_cell(&t, 0, 0).chars[0] == 'A' && term_cell(&t, 1, 0).chars[0] == 'C');
	CHECK(term_cell(&t, 3, 0).chars[0] == 'F' && term_cell(&t, 4, 0).chars[0] == 'E');
	feed("\033[2;1H\033M");
	CHECK(!term_cell(&t, 1, 0).chars[0] && term_cell(&t, 2, 0).chars[0] == 'C');
	feed("\033[r\033[5;1H\r\nG\033[?1049h\033[H1\r\n2\r\n3\r\n4\r\n5\r\n6");
	CHECK(t.count == 1 && term_cell(&t, 0, 0).chars[0] == '2');
	term_resize(&t, 2, 6);
	CHECK(term_cell(&t, 0, 0).chars[0] == '5' && term_cell(&t, 1, 0).chars[0] == '6');
	feed("\033[?1049l");
	CHECK(term_cell(&t, 0, 0).chars[0] == 'E' && term_cell(&t, 1, 0).chars[0] == 'G');
	term_close(&t);

	/* An alternate-screen resize preserves a pending primary wrap. */
	t = (struct terminal){0};
	term_open(&t, 3, 6);
	feed("123456\033[?1049h\033[Halt");
	term_resize(&t, 3, 8);
	feed("\033[?1049l!");
	CHECK(term_cell(&t, 0, 6).chars[0] == '!');
	feed("x\033[?1049h\033[Halt");
	term_resize(&t, 4, 8);
	feed("\033[?1049l!");
	CHECK(term_cell(&t, 1, 0).chars[0] == '!');
	term_close(&t);

	/* Plain shifts overlap, extend through unwritten columns and clip at
	 * the margin. A coloured erase must survive later writes and cuts. */
	t = (struct terminal){0};
	term_open(&t, 4, 40);
	feed("abcdef\033[1;3H\033[3@XYZ");
	text = term_ascii(&t, 0, &len, &runs, &count);
	CHECK(text && len >= 9 && !memcmp(text, "abXYZcdef", 9) && !term_cell(&t, 0, 39).chars[0]);
	feed("\033[1;3H\033[3P");
	text = term_ascii(&t, 0, &len, &runs, &count);
	CHECK(text && len >= 6 && !memcmp(text, "abcdef", 6) && !term_cell(&t, 0, 6).chars[0]);
	feed("\033[1;37Habcd\033[1;37H\033[2@");
	CHECK(!term_cell(&t, 0, 37).chars[0] && term_cell(&t, 0, 39).chars[0] == 'b');
	feed("\033[99P");
	CHECK(!term_cell(&t, 0, 36).chars[0] && !term_cell(&t, 0, 39).chars[0]);
	feed("\033[44m\033[2J\033[2;6H\033[mX\033[41m\033[4X");
	CHECK(term_cell(&t, 1, 4).bg.indexed.idx == 4 && term_cell(&t, 1, 5).chars[0] == 'X');
	CHECK(term_cell(&t, 1, 6).bg.indexed.idx == 1 && term_cell(&t, 1, 9).bg.indexed.idx == 1);
	CHECK(term_cell(&t, 1, 10).bg.indexed.idx == 4 && term_cell(&t, 3, 39).bg.indexed.idx == 4);
	feed("\033[m\033[2J\033[H");
	for (int i = 0; i < 17; i++) {
		feed("\033[31mx\033[32my");
	}
	CHECK(term_cell(&t, 0, 30).fg.indexed.idx == 1 && term_cell(&t, 0, 33).fg.indexed.idx == 2);
	feed("\033[m\033[2;1He\u0301\u0302\u0303\u0304\033[2;1H\033[@");
	CHECK(term_cell(&t, 1, 1).chars[4] == 0x304);
	feed("\033[P\033[2;1H!\033[2K");
	CHECK(!term_cell(&t, 1, 0).chars[1]);
	term_close(&t);

	t = (struct terminal){0};
	term_open(&t, 2, 600);
	feed("A\033[999b\u0301!");
	CHECK(term_cell(&t, 0, 256).chars[0] == 'A' && term_cell(&t, 0, 599).chars[1] == 0x301);
	CHECK(term_cell(&t, 1, 0).chars[0] == '!');
	char mixed[600];
	for (int i = 0; i < (int)sizeof(mixed); i += 4) {
		memcpy(mixed + i, "界a", 4);
	}
	term_feed(&t, mixed, sizeof(mixed));
	CHECK(t.cursor.col == 451 && term_cell(&t, 1, 448).width == 2);
	CHECK(term_cell(&t, 1, 450).chars[0] == 'a');
	term_close(&t);

	const char edits[] = "a\033[3;4Habcd\b\bXY\033[1;31mA\033[3;32mB\033[4;34mC\033[m"
		"\033[1;1H界a界b✔ e\u0301👩‍💻🇬🇧👍🏽\r\n"
		"界界abc\u0301界界\033[3b\033[2;2Hz\033[99b!\033[0;0HQ\033[99;99HW"
		"\033[2;3r\033[?6hZ\033[1;1HQ\033[?6l";
	CHECK(!check_reads(edits, sizeof(edits) - 1));
	const char margin[] = "\033[?7lL\033[99b✔\u0301";
	CHECK(!check_reads(margin, sizeof(margin) - 1));
	const char blanks[] = "\r\n\r\n\r\n\r\n\r\n\r\n\r\nA\r\n\r\nB";
	CHECK(!check_reads(blanks, sizeof(blanks) - 1));

	const char sample[] = "1234567890123456\r\nab1234567890123456\r\n\033[32m界語字\u0301\033[m\ta\r\nπΩë\r\nend"
		"\033[31mred\033[1mB\033[m!\033[42mG\033[0m\tZ\r\n\033[32m+\033[m\033[32mtext\033[m\r\n"
		"a\033[1;34mb\033[38;2;30;50;60mc\033[38md\033[48me\033[m\r\n"
		"1234567\1778\033[90mA\033[100mB\033[39mC\033[49mD\033[m\r\n"
		"1234567890123456\033[33mW\033[m\r\n\033]133;A\007prompt\r\n"
		"one\r\ntwo\r\n\r\nfour\r\nfive\r\nsix\r\nseven\r\neight\r\n\033[2b!";
	CHECK(!check_reads(sample, sizeof(sample) - 1));
	const char modes[] = "\033[?1049hA\r\nB\r\nC\r\nD\r\nE\r\nF\r\nG\r\nH\r\nI\r\nJ\r\n"
		"\033[2;4r\033[4;1Ha\r\nb\r\nc\r\nd\r\n\033[r\033[44m"
		"a\r\nb\r\nc\r\nd\r\ne\r\nf\r\ng\r\n\033[mend";
	CHECK(!check_reads(modes, sizeof(modes) - 1));
	char many[4 * (history_lines + 200)];
	for (size_t i = 0; i < sizeof(many); i += 4) {
		many[i] = 'A' + i / 4 % 26;
		memcpy(many + i + 1, "!\r\n", 3);
	}
	CHECK(!check_reads(many, sizeof(many)));
	char paste[] = "a\r\nb\t\033[201~\003!";
	size_t n = term_clean(paste, sizeof(paste) - 1);
	paste[n] = 0;
	CHECK(!strcmp(paste, "a\rb\t[201~!"));
	char controls[] = "a\xc2\x9b界";
	CHECK(term_clean(controls, sizeof(controls) - 1) == 4 && !memcmp(controls, "a界", 4));
	char bad[] = "no\xff";
	CHECK(!term_clean(bad, sizeof(bad) - 1));
	return 0;
}

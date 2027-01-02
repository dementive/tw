/*
 * tw-view's settings. Compile-time, like tw's own (src/config.h): change
 * one, build, install.
 */
#ifndef TW_VIEW_CONFIG_H
#define TW_VIEW_CONFIG_H

#include <stdint.h>

#include "highlight.h"

/* The window's first size, in logical pixels, when it has a window of its own. */
enum {
	first_width = 1000,
	first_height = 720,
};

static const double zoom_step = 1.25;
static const double zoom_wheel = 1.2;

/* Sizes, in logical pixels. */
enum {
	font_size = 13,      /* of text and of the panels */
	code_size = 13,      /* of source text and the hex dump */
	tab_width = 4,
	padding = 12,
	wheel_lines = 3,     /* lines a notch of the wheel moves */
	gutter_gap = 12,     /* between the line numbers and the text */
	scrollbar_width = 8,
	status_height = 24,
};

/* Text longer than this is shown without colours, and the end of a line
 * longer than line_max bytes is not coloured. Bigger files are read from the
 * start as they are scrolled to. */
enum {
	highlight_max = 16 << 20,
	line_max = 1 << 16,
	index_eager = 64 << 20, /* how much of a file is split into lines at once */
	edit_max = 16 << 20,    /* the biggest file that can be edited (it is held in memory) */
};

/* The editor for what this one is too small for: `E` runs it on the file shown. A
 * terminal editor in the terminal, so that nothing heavy is started. */
static const char *const editor_command[] = {"tw-term", "-e", "micro", NULL};

/* Pictures: how much decoded pictures may take of memory, and the biggest
 * file that is decoded ahead of being looked at (the ones either side of the
 * one shown, so that the arrow key finds the next one ready). */
enum {
	image_cache_bytes = 384 << 20,
	image_preload_file_max = 96 << 20,
};

/* Video: how mpv decodes ("no" in software, "auto-copy" by the graphics chip
 * with the frames copied back, which is what drawing into a picture needs),
 * and where its sound goes ("" for its own choice). */
static const char video_hwdec[] = "auto-copy";
static const char video_audio_output[] = "";

/* 3D: the colour of a model that has none of its own, how many triangles are
 * drawn at once while it is being turned (the rest when it stops), above how
 * many it is not drawn smoothed (twice the size), and how long after the
 * last move it is drawn carefully. */
static const uint32_t model_surface = 0xa9b4c8;
enum {
	model_moving_triangles = 250000,
	model_smooth_triangles = 1500000,
	model_settle_ms = 180,
};

/* The font, as fontconfig names one: monospace, as the text is set on a grid
 * (the program draws with one font). */
static const char font[] = "monospace";

/* Markdown, shown as a page: the font of the prose (the code is in `font`), its size and the widest
 * column of text, in logical pixels, and the colours that go with Monokai. */
static const char prose_font[] = "sans-serif";
enum {
	prose_size = 15,
	md_column = 820,
	md_max = 2 << 20,    /* the biggest file shown set out as a page */
	md_split_min = 1000, /* a window this wide (logical pixels) or wider shows the page beside the text being edited */
};

/* Colours, 0xRRGGBB: VS Code's Monokai (its editor and token colours). */
static const uint32_t colour_background = 0x272822;
static const uint32_t colour_panel = 0x1e1f1c;
static const uint32_t colour_line = 0x3e3d32;
static const uint32_t colour_text = 0xf8f8f2;
static const uint32_t colour_dim = 0x90908a;       /* line numbers, the status line */
static const uint32_t colour_accent = 0x66d9ef;
static const uint32_t colour_match = 0x5a5230;     /* behind a search match */
static const uint32_t colour_match_now = 0x8f7f2a; /* the one n goes to */
static const uint32_t colour_current_line = 0x2f302a;
static const uint32_t colour_selection = 0x49483e;  /* behind the selected text of the editor */
static const uint32_t colour_caret = 0xf8f8f0;

/* And the page's. */
static const uint32_t md_colour_heading = 0xa6e22e;
static const uint32_t md_colour_link = 0x66d9ef;
static const uint32_t md_colour_quote = 0xb3b3a6;
static const uint32_t md_colour_quote_bar = 0x75715e;
static const uint32_t md_colour_code_back = 0x1e1f1c;
static const uint32_t md_colour_code_text = 0xe6db74;
static const uint32_t md_colour_rule = 0x49483e;
static const uint32_t md_colour_table_head = 0x2f302a;
static const uint32_t md_colour_dim = 0x90908a;

static const uint32_t token_colour[C_CLASS_COUNT] = {
	[C_NORMAL] = 0xf8f8f2,
	[C_KEYWORD] = 0xf92672,    /* control flow and storage: pink */
	[C_TYPE] = 0x66d9ef,       /* types and built-ins: cyan */
	[C_STRING] = 0xe6db74,
	[C_COMMENT] = 0x88846f,
	[C_NUMBER] = 0xae81ff,
	[C_PREPROC] = 0xf92672,
	[C_FUNCTION] = 0xa6e22e,   /* names that are called: green */
	[C_CONSTANT] = 0xae81ff,
	[C_KEY] = 0xf92672,        /* JSON and settings keys, CSS properties */
	[C_HEADING] = 0xa6e22e,
	[C_ADDED] = 0xa6e22e,
	[C_REMOVED] = 0xf92672,
	[C_EMPHASIS] = 0x66d9ef,
	[C_OPERATOR] = 0xf92672,
};

#endif

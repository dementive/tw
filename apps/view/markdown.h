/*
 * Markdown, read and set out as a page: md4c turns the text into blocks and
 * spans, and this lays them out (paragraphs wrapped in a column, headings,
 * lists, quotes, code that is coloured by highlight.c, tables, rules) as a list
 * of things to draw at places on a page of the width given: pieces of text in
 * a font and size and colour, and rectangles. How wide text is comes from the
 * caller, so tests can run it with a font that is the same width everywhere and
 * the viewer with the real ones. No Wayland and no drawing: tests/view_test.c
 * runs it alone.
 */
#ifndef TW_VIEW_MARKDOWN_H
#define TW_VIEW_MARKDOWN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- The document --------------------------------------------------------------------------- */

enum md_kind {
	MK_DOC,
	MK_QUOTE,
	MK_UL,
	MK_OL,
	MK_ITEM,
	MK_HR,
	MK_HEADING,
	MK_CODE,
	MK_HTML,
	MK_PARA,
	MK_TABLE,
	MK_ROW,
	MK_CELL,
};

/* What a piece of text in a leaf block is, as bits. */
enum md_run_flags {
	MR_BOLD = 1,
	MR_ITALIC = 2,
	MR_CODE = 4,
	MR_STRIKE = 8,
	MR_LINK = 16,       /* `link` is the address in the document's list */
	MR_SOFTBREAK = 32,  /* a line break in the source: a space unless the line is full */
	MR_HARDBREAK = 64,
	MR_IMAGE = 128,     /* the text is the description; `link` is where the picture is */
	MR_HTML = 256,      /* markup shown as it was written */
	MR_MARK = 512,
	MR_HEAD = 1024,     /* a cell of the table's head */
};

struct md_run {
	const char *text;   /* in the document's own memory */
	size_t length;
	unsigned flags;
	int link;           /* an index into md_doc.links, or -1 */
	int href;           /* of a picture: the link it is in, or -1 */
	size_t source;      /* where the text is in the source, if it is there as it is (exact), else where it comes from */
	bool exact;         /* the bytes of `text` are the bytes of the source from `source` on */
};

struct md_node {
	enum md_kind kind;
	int level;          /* of a heading; where an ordered list starts; a cell's alignment (0 default, 1 left, 2 centre, 3 right) */
	bool tight;         /* of a list */
	bool head;          /* of a cell: it is in the head of its table */
	bool implicit;      /* of a paragraph: text of a tight list's item, with no paragraph of its own in the source */
	int task;           /* of an item: 0 is not one, 1 an open box, 2 a ticked one */
	size_t task_offset; /* of an item that is one: where the character in the box is in the source */
	int parent, first, last, next;   /* the tree, by place in md_doc.nodes; -1 for none */
	size_t run_first, run_count;     /* the text of a block that has text (code: one run) */
	char *info;         /* of a code block: what follows its fence */
	size_t source;      /* where its text begins in the source */
	int columns;        /* of a table */
};

struct md_doc {
	struct md_node *nodes;
	size_t node_count, node_room;
	struct md_run *runs;
	size_t run_count, run_room;
	char **links;
	size_t link_count, link_room;
	char *arena;        /* the texts of the runs */
	size_t arena_used, arena_room;
	size_t source_length;
};

/* Reads text. False if there is not enough memory (the document is then empty). */
bool md_doc_read(struct md_doc *doc, const char *text, size_t length);
void md_doc_free(struct md_doc *doc);

/* --- The page ------------------------------------------------------------------------------- */

/* The faces a piece of text may be set in; the caller decides which fonts they are. */
enum md_face {
	MF_TEXT,
	MF_BOLD,
	MF_ITALIC,
	MF_BOLD_ITALIC,
	MF_CODE,
};

/* What the layout knows of a picture: where it is is not known yet, it is, or it cannot be shown. */
enum md_image_state {
	MD_IMAGE_UNKNOWN,
	MD_IMAGE_READY,
	MD_IMAGE_FAILED,
};

/* What the layout needs from outside: the widths of text in 64ths of a pixel, and the
 * height of a line and how far above its baseline the tallest letter goes, in pixels. */
struct md_metrics {
	void *context;
	int (*width64)(void *context, enum md_face face, int size, const char *text, size_t length);
	int (*ascent)(void *context, enum md_face face, int size);
	int (*line_height)(void *context, enum md_face face, int size);
	/* Optional: what is known of the picture at `url` (as the document gives it), and its size in pixels if it is
	 * ready. Without it a picture is its description in the text. */
	enum md_image_state (*image)(void *context, const char *url, int *width, int *height);
	int text_size;      /* of the prose, in pixels; the rest goes by it */
	int code_size;      /* of code */
	int width;          /* of the page, in pixels */
};

enum md_item_kind {
	MI_TEXT,
	MI_RECT,
	MI_IMAGE,           /* a picture to be drawn in the box (link is where it is) */
};

enum md_item_flags {
	MI_UNDERLINE = 1,
	MI_STRIKE = 2,
	MI_ROUND = 4,       /* a rectangle with rounded corners */
	MI_MARK = 8,
	MI_TASK = 16,       /* the box of a task: `source` is where the character in its brackets is */
	MI_EXACT = 32,      /* a text: its bytes are those of the source from `source` on */
	MI_LABEL = 128,     /* a text that is not of the page's words, a list's mark: `plain` is where those after it begin */
	MI_EDIT = 64,       /* part of the block being edited, shown as it is written */
};

struct md_item {
	enum md_item_kind kind;
	int x, y, width, height;   /* in pixels, from the top left of the page; a text's y is the top of its line box */
	const char *text;          /* of a text: in the document's memory or static */
	size_t length;
	enum md_face face;
	int size;
	uint32_t colour;           /* of a text, or the fill of a rectangle */
	unsigned flags;
	int link;                  /* the address a text or a picture goes to, or -1: of a picture in a link, the link's */
	int picture;               /* of a picture: where it is (an index into md_doc.links) */
	size_t plain;              /* where its text is in md_page.plain, for finding */
	size_t source;             /* where it comes from in the source */
};

/* Where each block is, for going from a place in the source to a place on the page and back. */
struct md_block {
	size_t source;
	int y;
	int height;
	char *slug;                /* of a heading: what a link to it says, after the # */
};

struct md_page {
	struct md_item *items;
	size_t item_count, item_room;
	struct md_block *blocks;
	size_t block_count, block_room;
	char *plain;               /* the words on the page, in order, for finding */
	size_t plain_length, plain_room;
	char **owned;              /* strings the items point to that the document does not have */
	size_t owned_count, owned_room;
	int height;                /* of the whole page */
	bool live_placed;          /* the block being edited is on the page */
	int live_top, live_bottom; /* where, if it is */
};

/* --- The block being edited, shown as it is written ---------------------------------------------- */

enum md_live_kind {
	ML_PROSE,   /* a paragraph, heading, list item or quote: in the prose font, its marks dim */
	ML_MONO,    /* a fenced code block or a table: as it is, in the code font */
};

/*
 * A page in which one block, the one the caret is in, is not set out as the page but as the source text it is,
 * between `start` and `end` (a range of whole lines, the caret in it, `end` before the line break).
 */
struct md_live {
	const char *source;      /* the whole text */
	size_t length;
	size_t start, end;
	enum md_live_kind kind;
};

struct lang;
/* The language a code fence's first word names (c, python, sh...), or NULL. */
const struct lang *md_lang_for_info(const char *info);

/* Finds the block the caret is in: a run of whole lines (a blank line is one). False for no text. */
bool md_region(const char *text, size_t length, size_t caret, size_t *start, size_t *end, enum md_live_kind *kind);

/* The text of the block, set out in a column of `width` pixels, as items placed from its top left (every item is
 * exact, with `source` the place in the whole text) and its height. For the page's layout; separate for tests. */
struct md_box {
	struct md_item *items;
	size_t item_count, item_room;
	int height;
};
bool md_live_box(const struct md_live *live, const struct md_metrics *metrics, int width, uint32_t colour,
	struct md_box *box);
void md_box_free(struct md_box *box);

/* How the marks in a block's text are told from its words, for showing it: a style for each byte of `text`
 * (flags, the heading level in bits 8 to 10), as md_live_box() uses. */
enum md_style_flags {
	MS_BOLD = 1,
	MS_ITALIC = 2,
	MS_CODE = 4,
	MS_STRIKE = 8,
	MS_LINK = 16,
	MS_MARK = 32,       /* a mark: the # or * or [ ] ( ) that is not part of the words */
	MS_URL = 64,
	MS_QUOTE = 128,
};
void md_styles(const char *text, size_t length, uint16_t *styles);

/* Sets the document out, with the block being edited, if there is one, in its place. */
bool md_layout(const struct md_doc *doc, const struct md_metrics *metrics, const struct md_live *live,
	struct md_page *page);
void md_page_free(struct md_page *page);
/* The y of the block a place in the source is in (the last that begins at or before it). */
int md_page_y_of_source(const struct md_page *page, size_t source);
/* The place in the source of what is at height y. */
size_t md_page_source_at(const struct md_page *page, int y);
/* The y of the heading that `slug` names, or -1. */
int md_page_y_of_slug(const struct md_page *page, const char *slug);
/* The words of [from, to) of the page's plain text that are the item at `index`, to tell
 * which items a match covers. */
bool md_item_in(const struct md_page *page, size_t index, size_t from, size_t to);

/* Fenced code, both on the page and in the block being edited. */
size_t md_row_end(const char *line, size_t length, size_t at, int columns);
void md_run_place(struct md_item *item, int *x64, int y, int line_height, int cell64, size_t chars);
size_t md_colour_run(const char *line, const uint8_t *classes, size_t at, size_t end,
	uint8_t *class, size_t *chars);

#endif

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
	int link;                  /* the address a text goes to, or -1 */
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
};

/* Sets the document out. */
bool md_layout(const struct md_doc *doc, const struct md_metrics *metrics, struct md_page *page);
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

#endif

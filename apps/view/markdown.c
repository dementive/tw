#define _GNU_SOURCE
#include <ctype.h>
#include <md4c.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "highlight.h"
#include "markdown.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

/* --- Reading ---------------------------------------------------------------------------------- */

struct reader {
	struct md_doc *doc;
	const char *source;
	size_t length;
	int current;                 /* the node being read */
	int implicit;                /* the paragraph made for text that has none of its own, while it is open */
	int bold, italic, strike, code, mark;
	int link;                    /* of the span of a link being read, or -1 */
	bool in_image;
	int image_link;
	char *alt;
	size_t alt_length, alt_room;
	bool in_head;
	int containers;              /* quotes, lists and items open now */
	bool failed;
};

/* How deep quotes and lists may nest: md4c has no limit, and the layout recurses once per level. */
enum { container_depth_max = 100 };
/* How many blocks a page may have. md4c makes every cell of every row of a table, however short the row
 * is in the file, so a small file can ask for any number of them. */
enum { nodes_max = 1 << 19 };

#define NO_SOURCE ((size_t)-1)

static bool grow(void **array, size_t *room, size_t count, size_t size) {
	if (count < *room) {
		return true;
	}
	size_t more = *room == 0 ? 64 : *room * 2;
	void *bigger = realloc(*array, more * size);
	if (bigger == NULL) {
		return false;
	}
	*array = bigger;
	*room = more;
	return true;
}

static int node_new(struct reader *r, enum md_kind kind) {
	struct md_doc *doc = r->doc;
	if (doc->node_count >= nodes_max ||
			!grow((void **)&doc->nodes, &doc->node_room, doc->node_count, sizeof(*doc->nodes))) {
		r->failed = true;
		return -1;
	}
	int index = (int)doc->node_count++;
	doc->nodes[index] = (struct md_node){.kind = kind, .parent = r->current, .first = -1, .last = -1, .next = -1,
		.source = NO_SOURCE};
	if (r->current >= 0) {
		struct md_node *parent = &doc->nodes[r->current];
		if (parent->last >= 0) {
			doc->nodes[parent->last].next = index;
		} else {
			parent->first = index;
		}
		parent->last = index;
	}
	return index;
}

/* Puts text in the document's memory and says where (as an offset: the memory may move until the end). */
static bool arena_put(struct md_doc *doc, const char *text, size_t length, size_t *offset) {
	if (doc->arena_used + length + 1 > doc->arena_room) {
		size_t room = MAX(doc->arena_room * 2, doc->arena_used + length + 4096);
		char *bigger = realloc(doc->arena, room);
		if (bigger == NULL) {
			return false;
		}
		doc->arena = bigger;
		doc->arena_room = room;
	}
	memcpy(doc->arena + doc->arena_used, text, length);
	*offset = doc->arena_used;
	doc->arena_used += length;
	return true;
}

static size_t entity_decode(const char *entity, size_t length, char *out);

static int link_new(struct reader *r, const MD_ATTRIBUTE *attribute) {
	struct md_doc *doc = r->doc;
	if (!grow((void **)&doc->links, &doc->link_room, doc->link_count, sizeof(*doc->links))) {
		r->failed = true;
		return -1;
	}
	/* What an entity stands for is never longer than it is. */
	char *url = malloc((size_t)attribute->size + 4);
	if (url == NULL) {
		r->failed = true;
		return -1;
	}
	size_t used = 0;
	for (size_t i = 0; attribute->text != NULL && attribute->substr_offsets[i] < attribute->size; i++) {
		const char *part = attribute->text + attribute->substr_offsets[i];
		size_t length = attribute->substr_offsets[i + 1] - attribute->substr_offsets[i];
		char decoded[8];
		size_t n = attribute->substr_types[i] == MD_TEXT_ENTITY ? entity_decode(part, length, decoded) : 0;
		memcpy(url + used, n > 0 ? decoded : part, n > 0 ? n : length);
		used += n > 0 ? n : length;
	}
	url[used] = '\0';
	doc->links[doc->link_count] = url;
	return (int)doc->link_count++;
}

static bool is_leaf(enum md_kind kind) {
	return kind == MK_PARA || kind == MK_HEADING || kind == MK_CODE || kind == MK_HTML || kind == MK_CELL;
}

/* The node that text goes in: the block being read, or, in a tight list's item and the like where there is no
 * paragraph in the source, one made for it. */
static int leaf_get(struct reader *r) {
	if (r->current >= 0 && is_leaf(r->doc->nodes[r->current].kind)) {
		return r->current;
	}
	if (r->implicit >= 0) {
		return r->implicit;
	}
	int node = node_new(r, MK_PARA);
	if (node >= 0) {
		r->doc->nodes[node].implicit = true;
		r->doc->nodes[node].tight = true;
		r->implicit = node;
	}
	return node;
}

static unsigned style_flags(const struct reader *r) {
	return (r->bold > 0 ? MR_BOLD : 0) | (r->italic > 0 ? MR_ITALIC : 0) | (r->strike > 0 ? MR_STRIKE : 0) |
		(r->code > 0 ? MR_CODE : 0) | (r->mark > 0 ? MR_MARK : 0) | (r->link >= 0 ? MR_LINK : 0) |
		(r->in_head ? MR_HEAD : 0);
}

/* Adds a piece of text to a leaf, joined to the one before it if it goes with it. */
static void run_add(struct reader *r, int node_index, const char *text, size_t length, unsigned flags, int link,
		const char *at, bool exact) {
	struct md_doc *doc = r->doc;
	struct md_node *node = &doc->nodes[node_index];
	size_t where = at != NULL && at >= r->source && at < r->source + r->length ? (size_t)(at - r->source) : NO_SOURCE;
	int href = (flags & MR_IMAGE) != 0 ? r->link : -1;
	if (where != NO_SOURCE && node->source == NO_SOURCE) {
		node->source = where;
	}
	exact = exact && where != NO_SOURCE;
	size_t offset = 0;
	if (length > 0 && !arena_put(doc, text, length, &offset)) {
		r->failed = true;
		return;
	}
	if (node->run_count > 0 && length > 0) {
		struct md_run *last = &doc->runs[node->run_first + node->run_count - 1];
		/* The last run ends where this one begins in the memory, and is the same kind of text. */
		bool verbatim_block = node->kind == MK_CODE || node->kind == MK_HTML;
		/* A line break in a code block is not a place in the source (md4c has its own): it goes where it was. */
		bool newline_piece = verbatim_block && where == NO_SOURCE && length == 1 && text[0] == '\n' && last->exact &&
			last->source + last->length < r->length && r->source[last->source + last->length] == '\n';
		bool contiguous = (exact && last->exact && last->source + last->length == where) || newline_piece;
		if (flags == last->flags && last->link == link && last->href == href && (size_t)(uintptr_t)last->text + last->length == offset &&
				node->run_first + node->run_count == doc->run_count &&
				(verbatim_block || (exact == last->exact && (!exact || contiguous)))) {
			/* Code is one run, exact as long as every piece followed the one before in the source. */
			last->exact = last->exact && (contiguous || !verbatim_block);
			last->length += length;
			return;
		}
	}
	if (!grow((void **)&doc->runs, &doc->run_room, doc->run_count, sizeof(*doc->runs))) {
		r->failed = true;
		return;
	}
	if (node->run_count == 0) {
		node->run_first = doc->run_count;
	} else if (node->run_first + node->run_count != doc->run_count) {
		/* Something else's runs came between (a nested block's): this leaf's are no longer in a row. */
		r->failed = true;
		return;
	}
	doc->runs[doc->run_count++] = (struct md_run){(const char *)(uintptr_t)offset, length, flags, link, href, where, exact};
	node->run_count++;
}

static size_t entity_decode(const char *entity, size_t length, char *out) {
	static const struct {
		const char *name;
		const char *text;
	} named[] = {{"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"}, {"nbsp", "\xc2\xa0"},
		{"copy", "\xc2\xa9"}, {"reg", "\xc2\xae"}, {"mdash", "\xe2\x80\x94"}, {"ndash", "\xe2\x80\x93"},
		{"hellip", "\xe2\x80\xa6"}, {"laquo", "\xc2\xab"}, {"raquo", "\xc2\xbb"}, {"middot", "\xc2\xb7"},
		{"times", "\xc3\x97"}, {"rarr", "\xe2\x86\x92"}, {"larr", "\xe2\x86\x90"}, {"bull", "\xe2\x80\xa2"}};
	if (length < 3 || entity[0] != '&' || entity[length - 1] != ';') {
		return 0;
	}
	if (entity[1] == '#') {
		unsigned long code = entity[2] == 'x' || entity[2] == 'X' ? strtoul(entity + 3, NULL, 16) : strtoul(entity + 2, NULL, 10);
		if (code == 0 || code > 0x10ffff || (code >= 0xd800 && code < 0xe000)) {
			code = 0xfffd;
		}
		if (code < 0x80) {
			out[0] = (char)code;
			return 1;
		}
		if (code < 0x800) {
			out[0] = (char)(0xc0 | code >> 6);
			out[1] = (char)(0x80 | (code & 0x3f));
			return 2;
		}
		if (code < 0x10000) {
			out[0] = (char)(0xe0 | code >> 12);
			out[1] = (char)(0x80 | ((code >> 6) & 0x3f));
			out[2] = (char)(0x80 | (code & 0x3f));
			return 3;
		}
		out[0] = (char)(0xf0 | code >> 18);
		out[1] = (char)(0x80 | ((code >> 12) & 0x3f));
		out[2] = (char)(0x80 | ((code >> 6) & 0x3f));
		out[3] = (char)(0x80 | (code & 0x3f));
		return 4;
	}
	for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
		if (strlen(named[i].name) == length - 2 && strncmp(entity + 1, named[i].name, length - 2) == 0) {
			size_t n = strlen(named[i].text);
			memcpy(out, named[i].text, n);
			return n;
		}
	}
	return 0;
}

static void alt_add(struct reader *r, const char *text, size_t length) {
	if (r->alt_length + length + 1 > r->alt_room) {
		size_t room = MAX(r->alt_room * 2, r->alt_length + length + 64);
		char *bigger = realloc(r->alt, room);
		if (bigger == NULL) {
			r->failed = true;
			return;
		}
		r->alt = bigger;
		r->alt_room = room;
	}
	memcpy(r->alt + r->alt_length, text, length);
	r->alt_length += length;
}

static int on_enter_block(MD_BLOCKTYPE type, void *detail, void *user) {
	struct reader *r = user;
	r->implicit = -1;
	enum md_kind kind;
	switch (type) {
	case MD_BLOCK_QUOTE:
		kind = MK_QUOTE;
		break;
	case MD_BLOCK_UL:
		kind = MK_UL;
		break;
	case MD_BLOCK_OL:
		kind = MK_OL;
		break;
	case MD_BLOCK_LI:
		kind = MK_ITEM;
		break;
	case MD_BLOCK_HR:
		kind = MK_HR;
		break;
	case MD_BLOCK_H:
		kind = MK_HEADING;
		break;
	case MD_BLOCK_CODE:
		kind = MK_CODE;
		break;
	case MD_BLOCK_HTML:
		kind = MK_HTML;
		break;
	case MD_BLOCK_P:
		kind = MK_PARA;
		break;
	case MD_BLOCK_TABLE:
		kind = MK_TABLE;
		break;
	case MD_BLOCK_THEAD:
		r->in_head = true;
		return 0;
	case MD_BLOCK_TBODY:
		r->in_head = false;
		return 0;
	case MD_BLOCK_TR:
		kind = MK_ROW;
		break;
	case MD_BLOCK_TH:
	case MD_BLOCK_TD:
		kind = MK_CELL;
		break;
	case MD_BLOCK_DOC:
		return 0;
	default:
		return 0;
	}
	if ((kind == MK_QUOTE || kind == MK_UL || kind == MK_OL || kind == MK_ITEM) && ++r->containers > container_depth_max) {
		r->failed = true;
		return 1;
	}
	int node = node_new(r, kind);
	if (node < 0) {
		return 1;
	}
	struct md_node *n = &r->doc->nodes[node];
	switch (type) {
	case MD_BLOCK_UL:
		n->tight = ((MD_BLOCK_UL_DETAIL *)detail)->is_tight != 0;
		break;
	case MD_BLOCK_OL:
		n->tight = ((MD_BLOCK_OL_DETAIL *)detail)->is_tight != 0;
		n->level = (int)((MD_BLOCK_OL_DETAIL *)detail)->start;
		break;
	case MD_BLOCK_LI: {
		const MD_BLOCK_LI_DETAIL *li = detail;
		if (li->is_task) {
			n->task = li->task_mark == ' ' ? 1 : 2;
			n->task_offset = li->task_mark_offset;
		}
		break;
	}
	case MD_BLOCK_H:
		n->level = (int)((MD_BLOCK_H_DETAIL *)detail)->level;
		break;
	case MD_BLOCK_CODE: {
		const MD_BLOCK_CODE_DETAIL *code = detail;
		const MD_ATTRIBUTE *info = code->lang.size > 0 ? &code->lang : &code->info;
		n->info = strndup(info->text != NULL ? info->text : "", info->size);
		break;
	}
	case MD_BLOCK_TABLE:
		n->columns = (int)((MD_BLOCK_TABLE_DETAIL *)detail)->col_count;
		break;
	case MD_BLOCK_TH:
	case MD_BLOCK_TD:
		n->head = type == MD_BLOCK_TH;
		n->level = (int)((MD_BLOCK_TD_DETAIL *)detail)->align;
		break;
	default:
		break;
	}
	r->current = node;
	return 0;
}

static int on_leave_block(MD_BLOCKTYPE type, void *detail, void *user) {
	(void)detail;
	struct reader *r = user;
	r->implicit = -1;
	if (type == MD_BLOCK_THEAD || type == MD_BLOCK_TBODY || type == MD_BLOCK_DOC) {
		return 0;
	}
	if (type == MD_BLOCK_QUOTE || type == MD_BLOCK_UL || type == MD_BLOCK_OL || type == MD_BLOCK_LI) {
		r->containers--;
	}
	if (r->current >= 0) {
		r->current = r->doc->nodes[r->current].parent;
	}
	return 0;
}

static int on_enter_span(MD_SPANTYPE type, void *detail, void *user) {
	struct reader *r = user;
	switch (type) {
	case MD_SPAN_EM:
		r->italic++;
		break;
	case MD_SPAN_STRONG:
		r->bold++;
		break;
	case MD_SPAN_DEL:
		r->strike++;
		break;
	case MD_SPAN_CODE:
		r->code++;
		break;
	case MD_SPAN_MARK:
		r->mark++;
		break;
	case MD_SPAN_A:
		r->link = link_new(r, &((MD_SPAN_A_DETAIL *)detail)->href);
		break;
	case MD_SPAN_IMG:
		r->in_image = true;
		r->image_link = link_new(r, &((MD_SPAN_IMG_DETAIL *)detail)->src);
		r->alt_length = 0;
		break;
	default:
		break;
	}
	return r->failed ? 1 : 0;
}

static int on_leave_span(MD_SPANTYPE type, void *detail, void *user) {
	(void)detail;
	struct reader *r = user;
	switch (type) {
	case MD_SPAN_EM:
		r->italic--;
		break;
	case MD_SPAN_STRONG:
		r->bold--;
		break;
	case MD_SPAN_DEL:
		r->strike--;
		break;
	case MD_SPAN_CODE:
		r->code--;
		break;
	case MD_SPAN_MARK:
		r->mark--;
		break;
	case MD_SPAN_A:
		r->link = -1;
		break;
	case MD_SPAN_IMG: {
		r->in_image = false;
		int leaf = leaf_get(r);
		if (leaf >= 0) {
			run_add(r, leaf, r->alt != NULL ? r->alt : "", r->alt_length, MR_IMAGE, r->image_link, NULL, false);
		}
		break;
	}
	default:
		break;
	}
	return r->failed ? 1 : 0;
}

static int on_text(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *user) {
	struct reader *r = user;
	if (r->in_image) {
		if (type == MD_TEXT_SOFTBR || type == MD_TEXT_BR) {
			alt_add(r, " ", 1);
		} else if (type == MD_TEXT_NULLCHAR) {
			alt_add(r, "\xef\xbf\xbd", 3);
		} else if (type == MD_TEXT_ENTITY) {
			char decoded[8];
			size_t n = entity_decode(text, size, decoded);
			alt_add(r, n > 0 ? decoded : text, n > 0 ? n : size);
		} else {
			alt_add(r, text, size);
		}
		return r->failed ? 1 : 0;
	}
	int leaf = leaf_get(r);
	if (leaf < 0) {
		return 1;
	}
	unsigned flags = style_flags(r);
	switch (type) {
	case MD_TEXT_BR:
		run_add(r, leaf, "", 0, flags | MR_HARDBREAK, -1, NULL, false);
		break;
	case MD_TEXT_SOFTBR:
		run_add(r, leaf, "", 0, flags | MR_SOFTBREAK, -1, NULL, false);
		break;
	case MD_TEXT_NULLCHAR:
		run_add(r, leaf, "\xef\xbf\xbd", 3, flags, r->link, NULL, false);
		break;
	case MD_TEXT_ENTITY: {
		char decoded[8];
		size_t n = entity_decode(text, size, decoded);
		if (n > 0) {
			run_add(r, leaf, decoded, n, flags, r->link, text, false);
		} else {
			run_add(r, leaf, text, size, flags, r->link, text, true);
		}
		break;
	}
	case MD_TEXT_CODE:
		run_add(r, leaf, text, size, r->doc->nodes[leaf].kind == MK_CODE ? 0 : (flags | MR_CODE), r->link, text, true);
		break;
	case MD_TEXT_HTML:
		run_add(r, leaf, text, size, r->doc->nodes[leaf].kind == MK_HTML ? 0 : (flags | MR_HTML), r->link, text, true);
		break;
	default:
		run_add(r, leaf, text, size, flags, r->link, text, true);
		break;
	}
	return r->failed ? 1 : 0;
}

/* Where each block begins in the source: from the first text in it; those with none (a rule, a quote's
 * frame) from what is next to them. */
static void sources_fill(struct md_doc *doc) {
	for (size_t i = doc->node_count; i-- > 0;) {
		struct md_node *n = &doc->nodes[i];
		if (n->source == NO_SOURCE && n->first >= 0) {
			n->source = doc->nodes[n->first].source;
		}
	}
	size_t last = 0;
	for (size_t i = 0; i < doc->node_count; i++) {
		struct md_node *n = &doc->nodes[i];
		if (n->source == NO_SOURCE) {
			n->source = last;
		} else {
			last = n->source;
		}
	}
}

bool md_doc_read(struct md_doc *doc, const char *text, size_t length) {
	memset(doc, 0, sizeof(*doc));
	doc->source_length = length;
	struct reader reader = {.doc = doc, .source = text, .length = length, .current = -1, .implicit = -1, .link = -1};
	/* The root, so that every block has a parent. */
	int root = node_new(&reader, MK_DOC);
	reader.current = root;
	MD_PARSER parser = {
		.abi_version = 0,
		.flags = MD_FLAG_PERMISSIVEAUTOLINKS | MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH | MD_FLAG_TASKLISTS,
		.enter_block = on_enter_block,
		.leave_block = on_leave_block,
		.enter_span = on_enter_span,
		.leave_span = on_leave_span,
		.text = on_text,
	};
	int status = root >= 0 ? md_parse(text, (MD_SIZE)MIN(length, (size_t)0xffffffffu), &parser, &reader) : -1;
	free(reader.alt);
	if (status != 0 || reader.failed) {
		md_doc_free(doc);
		return false;
	}
	/* The runs' texts now that the memory they are in has stopped moving. */
	for (size_t i = 0; i < doc->run_count; i++) {
		/* With no text in the document (an image with no description) there is no memory either. */
		doc->runs[i].text = doc->arena != NULL ? doc->arena + (size_t)(uintptr_t)doc->runs[i].text : "";
	}
	sources_fill(doc);
	return true;
}

void md_doc_free(struct md_doc *doc) {
	for (size_t i = 0; i < doc->node_count; i++) {
		free(doc->nodes[i].info);
	}
	for (size_t i = 0; i < doc->link_count; i++) {
		free(doc->links[i]);
	}
	free(doc->nodes);
	free(doc->runs);
	free(doc->links);
	free(doc->arena);
	memset(doc, 0, sizeof(*doc));
}

/* --- Setting out the page ----------------------------------------------------------------------- */

/* A piece of a line: a word, the space after one, or a line break, in the style it is set in. */
struct atom {
	const char *text;
	size_t length;
	enum md_face face;
	int size;
	uint32_t colour;
	unsigned flags;     /* md_item_flags */
	int link;
	int width64;
	bool space, hard, glue, code, exact;
	size_t source;
};

struct placed {
	struct atom atom;
	int x64;
};

struct style {
	enum md_face face;  /* of the prose: text, bold, italic or both */
	int size;
	uint32_t colour;
};

struct ctx {
	uint32_t colour;    /* of the text in the block */
	bool tight;         /* inside a tight list: no space between paragraphs */
	int depth;          /* of lists */
};

struct lay {
	const struct md_doc *doc;
	const struct md_metrics *m;
	struct md_page *page;
	int y;
	bool failed;
	struct atom *atoms;
	size_t atom_count, atom_room;
	struct placed *line;
	size_t line_count, line_room;
	int em;
	const struct md_live *live;   /* the block being edited, if there is one */
	int natural;        /* the width the last inline layout wanted, in pixels */
	int longest;        /* the longest word in it */
	struct slug *slugs; /* the headings' names so far, by their hash: `slug_room` places, a power of two */
	size_t slug_count, slug_room;
};

struct slug {
	const char *name; /* its block's; NULL: free */
	size_t number;    /* the last one put after it, for another heading of that name */
};

static int percent(int value, int per) {
	return (int)((long)value * per / 100);
}

static int item_push(struct lay *l, const struct md_item *item) {
	struct md_page *page = l->page;
	if (!grow((void **)&page->items, &page->item_room, page->item_count, sizeof(*page->items))) {
		l->failed = true;
		return -1;
	}
	page->items[page->item_count] = *item;
	return (int)page->item_count++;
}

static void rect_push(struct lay *l, int x, int y, int width, int height, uint32_t colour, unsigned flags) {
	item_push(l, &(struct md_item){.kind = MI_RECT, .x = x, .y = y, .width = width, .height = height, .colour = colour,
		.flags = flags, .link = -1});
}

static const char *owned(struct lay *l, char *text) {
	struct md_page *page = l->page;
	if (text == NULL || !grow((void **)&page->owned, &page->owned_room, page->owned_count, sizeof(*page->owned))) {
		free(text);
		l->failed = true;
		return "";
	}
	page->owned[page->owned_count++] = text;
	return text;
}

static void plain_put(struct lay *l, const char *text, size_t length) {
	struct md_page *page = l->page;
	if (page->plain_length + length + 2 > page->plain_room) {
		size_t room = MAX(page->plain_room * 2, page->plain_length + length + 4096);
		char *bigger = realloc(page->plain, room);
		if (bigger == NULL) {
			l->failed = true;
			return;
		}
		page->plain = bigger;
		page->plain_room = room;
	}
	memcpy(page->plain + page->plain_length, text, length);
	page->plain_length += length;
	page->plain[page->plain_length] = '\0';
}

/* A word on the page's plain text: after a space unless it goes with the one before. Returns where it is. */
static size_t plain_word(struct lay *l, const char *text, size_t length, bool glue) {
	struct md_page *page = l->page;
	if (page->plain_length > 0 && !glue && page->plain[page->plain_length - 1] != '\n' &&
			page->plain[page->plain_length - 1] != ' ') {
		plain_put(l, " ", 1);
	}
	size_t at = page->plain_length;
	plain_put(l, text, length);
	return at;
}

static void plain_break(struct lay *l) {
	struct md_page *page = l->page;
	if (page->plain_length > 0 && page->plain[page->plain_length - 1] != '\n') {
		plain_put(l, "\n", 1);
	}
}

static enum md_face face_of(bool bold, bool italic) {
	return bold ? (italic ? MF_BOLD_ITALIC : MF_BOLD) : (italic ? MF_ITALIC : MF_TEXT);
}

static int ascent_of(const struct lay *l, enum md_face face, int size) {
	return l->m->ascent(l->m->context, face, size);
}

static int height_of(const struct lay *l, enum md_face face, int size) {
	return l->m->line_height(l->m->context, face, size);
}

static int width_of(const struct lay *l, enum md_face face, int size, const char *text, size_t length) {
	return l->m->width64(l->m->context, face, size, text, length);
}

static void atom_push(struct lay *l, const struct atom *atom) {
	if (!grow((void **)&l->atoms, &l->atom_room, l->atom_count, sizeof(*l->atoms))) {
		l->failed = true;
		return;
	}
	l->atoms[l->atom_count++] = *atom;
}

/* The words and spaces of a leaf block's text, with the style of each. */
static void atoms_build(struct lay *l, const struct md_node *node, struct style base) {
	l->atom_count = 0;
	bool base_bold = base.face == MF_BOLD || base.face == MF_BOLD_ITALIC;
	bool base_italic = base.face == MF_ITALIC || base.face == MF_BOLD_ITALIC;
	for (size_t i = 0; i < node->run_count; i++) {
		const struct md_run *run = &l->doc->runs[node->run_first + i];
		struct atom style = {.face = base.face, .size = base.size, .colour = base.colour, .link = -1, .source = node->source};
		bool verbatim = run->exact && (run->flags & (MR_IMAGE | MR_HTML)) != MR_IMAGE;
		if ((run->flags & MR_SOFTBREAK) != 0) {
			style.space = true;
			style.text = " ";
			style.length = 1;
			style.width64 = width_of(l, style.face, style.size, " ", 1);
			atom_push(l, &style);
			continue;
		}
		if ((run->flags & MR_HARDBREAK) != 0) {
			style.hard = true;
			atom_push(l, &style);
			continue;
		}
		bool bold = base_bold || (run->flags & MR_BOLD) != 0, italic = base_italic || (run->flags & MR_ITALIC) != 0;
		style.face = face_of(bold, italic);
		if ((run->flags & MR_LINK) != 0) {
			style.colour = md_colour_link;
			style.flags |= MI_UNDERLINE;
			style.link = run->link;
		}
		if ((run->flags & MR_STRIKE) != 0) {
			style.flags |= MI_STRIKE;
		}
		const char *text = run->text;
		size_t length = run->length;
		if ((run->flags & MR_CODE) != 0) {
			style.face = MF_CODE;
			style.size = MAX(6, l->m->code_size * base.size / MAX(1, l->m->text_size));
			style.colour = md_colour_code_text;
			style.code = true;
		} else if ((run->flags & MR_HTML) != 0) {
			style.face = MF_CODE;
			style.size = MAX(6, l->m->code_size * base.size / MAX(1, l->m->text_size));
			style.colour = md_colour_dim;
		} else if ((run->flags & MR_IMAGE) != 0) {
			/* A picture is only said to be there: its description, where it was. */
			char *described = NULL;
			if (asprintf(&described, "[%.*s]", (int)(length > 0 ? length : 5), length > 0 ? text : "image") < 0) {
				described = NULL;
			}
			text = owned(l, described);
			length = strlen(text);
			style.face = MF_ITALIC;
			style.colour = md_colour_dim;
			style.link = run->href >= 0 ? run->href : run->link;
			style.flags |= MI_UNDERLINE;
		}
		for (size_t at = 0; at < length;) {
			bool blank = text[at] == ' ' || text[at] == '\t' || text[at] == '\n';
			size_t end = at;
			while (end < length && (text[end] == ' ' || text[end] == '\t' || text[end] == '\n') == blank) {
				end++;
			}
			struct atom atom = style;
			if (verbatim && text == run->text && !blank) {
				atom.source = run->source + at;
				atom.exact = true;
			}
			atom.text = blank ? " " : text + at;
			atom.length = blank ? 1 : end - at;
			atom.space = blank;
			atom.width64 = width_of(l, atom.face, atom.size, atom.text, atom.length);
			atom_push(l, &atom);
			at = end;
		}
	}
}

static void line_push(struct lay *l, const struct atom *atom, int x64) {
	if (!grow((void **)&l->line, &l->line_room, l->line_count, sizeof(*l->line))) {
		l->failed = true;
		return;
	}
	l->line[l->line_count++] = (struct placed){*atom, x64};
}

/* Puts the line made so far on the page, `align` 0 left, 1 centred, 2 right, and ends it. `base_*` are the
 * metrics of the block's own text, for a line with nothing in it. */
static void line_flush(struct lay *l, int x0, int width, int align, bool emit, struct style base, int pen64) {
	int max_height = 0, max_ascent = 0;
	if (l->line_count == 0) {
		max_height = height_of(l, base.face, base.size);
		max_ascent = ascent_of(l, base.face, base.size);
	}
	for (size_t i = 0; i < l->line_count; i++) {
		const struct atom *a = &l->line[i].atom;
		max_height = MAX(max_height, height_of(l, a->face, a->size));
		max_ascent = MAX(max_ascent, ascent_of(l, a->face, a->size));
	}
	int line_h = max_height + percent(max_height, 18);
	int baseline = l->y + (line_h - max_height) / 2 + max_ascent;
	int natural = (pen64 + 32) >> 6;
	l->natural = MAX(l->natural, natural);
	int shift = align == 1 ? MAX(0, (width - natural) / 2) : align == 2 ? MAX(0, width - natural) : 0;
	if (emit) {
		/* The background of code in a line first, so that the words are over it. */
		for (size_t i = 0; i < l->line_count;) {
			if (!l->line[i].atom.code) {
				i++;
				continue;
			}
			size_t j = i;
			while (j + 1 < l->line_count && l->line[j + 1].atom.code) {
				j++;
			}
			const struct atom *first = &l->line[i].atom, *last = &l->line[j].atom;
			int left = x0 + shift + ((l->line[i].x64 + 32) >> 6) - 3;
			int right = x0 + shift + ((l->line[j].x64 + last->width64 + 32) >> 6) + 3;
			int top = baseline - ascent_of(l, first->face, first->size) - 2;
			rect_push(l, left, top, right - left, height_of(l, first->face, first->size) + 4, md_colour_code_back, MI_ROUND);
			i = j + 1;
		}
		for (size_t i = 0; i < l->line_count; i++) {
			const struct atom *a = &l->line[i].atom;
			int x = x0 + shift + ((l->line[i].x64 + 32) >> 6);
			int width_px = (a->width64 + 32) >> 6;
			/* A link goes on under the space between two words of it. */
			if (a->link >= 0 && i + 1 < l->line_count && l->line[i + 1].atom.link == a->link && !l->line[i + 1].atom.glue) {
				width_px = x0 + shift + ((l->line[i + 1].x64 + 32) >> 6) - x;
			}
			struct md_item item = {.kind = MI_TEXT, .x = x, .y = baseline - ascent_of(l, a->face, a->size),
				.width = width_px, .height = height_of(l, a->face, a->size), .text = a->text, .length = a->length,
				.face = a->face, .size = a->size, .colour = a->colour, .flags = a->flags | (a->exact ? MI_EXACT : 0),
				.link = a->link, .source = a->source};
			item.plain = plain_word(l, a->text, a->length, a->glue);
			item_push(l, &item);
		}
	}
	l->y += line_h;
	l->line_count = 0;
}

/* Lays out the text of a leaf block in [x0, x0 + width), starting at l->y, and moves l->y down past it. */
static void inline_layout(struct lay *l, const struct md_node *node, int x0, int width, struct style base, int align,
		bool emit) {
	atoms_build(l, node, base);
	l->natural = 0;
	l->longest = 0;
	int avail64 = MAX(1, width) * 64, pen64 = 0;
	bool pending_space = false;
	int space64 = 0;
	l->line_count = 0;
	for (size_t i = 0; i < l->atom_count && !l->failed; i++) {
		struct atom atom = l->atoms[i];
		if (atom.hard) {
			if (emit && l->page->plain_length > 0) {
				plain_put(l, "\n", 1);
			}
			line_flush(l, x0, width, align, emit, base, pen64);
			pen64 = 0;
			pending_space = false;
			continue;
		}
		if (atom.space) {
			if (l->line_count > 0) {
				pending_space = true;
				space64 = atom.width64;
			}
			continue;
		}
		l->longest = MAX(l->longest, (atom.width64 + 32) >> 6);
		int need = pen64 + (pending_space ? space64 : 0) + atom.width64;
		if (need > avail64 && l->line_count > 0) {
			line_flush(l, x0, width, align, emit, base, pen64);
			pen64 = 0;
			pending_space = false;
		}
		/* A word longer than a line is cut where the line ends. */
		while (atom.width64 > avail64 - pen64 - (pending_space ? space64 : 0)) {
			int room = avail64 - pen64 - (pending_space ? space64 : 0), used = 0;
			size_t cut = 0;
			for (size_t at = 0; at < atom.length;) {
				size_t next = at + 1;
				while (next < atom.length && ((unsigned char)atom.text[next] & 0xc0) == 0x80) {
					next++;
				}
				int w = width_of(l, atom.face, atom.size, atom.text, next);
				if (w > room && cut > 0) {
					break;
				}
				cut = next;
				used = w;
				at = next;
				if (w > room) {
					break;
				}
			}
			if (cut >= atom.length) {
				break;
			}
			struct atom piece = atom;
			piece.length = cut;
			piece.width64 = used;
			if (pending_space) {
				pen64 += space64;
				pending_space = false;
			}
			line_push(l, &piece, pen64);
			pen64 += used;
			line_flush(l, x0, width, align, emit, base, pen64);
			pen64 = 0;
			atom.text += cut;
			atom.length -= cut;
			if (atom.exact) {
				atom.source += cut;
			}
			atom.width64 = MAX(1, atom.width64 - used); /* not measured again: it may be a megabyte */
			atom.glue = true;
		}
		if (pending_space) {
			pen64 += space64;
			pending_space = false;
		}
		line_push(l, &atom, pen64);
		pen64 += atom.width64;
	}
	if (l->line_count > 0 || l->atom_count == 0) {
		line_flush(l, x0, width, align, emit, base, pen64);
	}
	if (emit) {
		plain_break(l);
	}
}

/* --- Blocks ------------------------------------------------------------------------------------- */

static void block_record(struct lay *l, size_t source, int y0, int y1, char *slug) {
	struct md_page *page = l->page;
	if (!grow((void **)&page->blocks, &page->block_room, page->block_count, sizeof(*page->blocks))) {
		l->failed = true;
		free(slug);
		return;
	}
	page->blocks[page->block_count++] = (struct md_block){source, y0, y1 - y0, slug};
}

/* The place of a name in the table: its own, or the free one it would have. */
static struct slug *slug_place(const struct lay *l, const char *name) {
	uint32_t hash = 2166136261u;
	for (const char *c = name; *c != '\0'; c++) {
		hash = (hash ^ (unsigned char)*c) * 16777619u;
	}
	size_t at = hash & (l->slug_room - 1);
	while (l->slugs[at].name != NULL && strcmp(l->slugs[at].name, name) != 0) {
		at = (at + 1) & (l->slug_room - 1);
	}
	return &l->slugs[at];
}

/* Room for one more, half of the table staying free. */
static bool slug_grow(struct lay *l) {
	if (l->slug_count * 2 < l->slug_room) {
		return true;
	}
	struct slug *old = l->slugs;
	size_t old_room = l->slug_room, room = old_room == 0 ? 64 : old_room * 2;
	struct slug *slugs = calloc(room, sizeof(*slugs));
	if (slugs == NULL) {
		return false;
	}
	l->slugs = slugs;
	l->slug_room = room;
	for (size_t i = 0; i < old_room; i++) {
		if (old[i].name != NULL) {
			*slug_place(l, old[i].name) = old[i];
		}
	}
	free(old);
	return true;
}

/* What a link to a heading says: lower case, words joined with hyphens, marks left out (as GitHub does), and a
 * number after a name already used. */
static char *slug_make(struct lay *l, const struct md_node *node) {
	/* After a failure a name in the table may be freed. */
	if (l->failed || !slug_grow(l)) {
		return NULL;
	}
	char *slug = calloc(1, 1);
	size_t used = 0;
	for (size_t i = 0; slug != NULL && i < node->run_count; i++) {
		const struct md_run *run = &l->doc->runs[node->run_first + i];
		char *bigger = realloc(slug, used + run->length * 2 + 2);
		if (bigger == NULL) {
			free(slug);
			return NULL;
		}
		slug = bigger;
		for (size_t k = 0; k < run->length; k++) {
			unsigned char c = (unsigned char)run->text[k];
			if (isalnum(c)) {
				slug[used++] = (char)tolower(c);
			} else if (c == ' ' || c == '-') {
				slug[used++] = '-';
			} else if (c == '_' || c >= 0x80) {
				slug[used++] = (char)c;
			}
		}
		slug[used] = '\0';
	}
	if (slug == NULL) {
		return NULL;
	}
	struct slug *place = slug_place(l, slug), *first = place;
	while (place->name != NULL) {
		char *numbered = NULL;
		if (asprintf(&numbered, "%s-%zu", first->name, ++first->number) < 0) {
			free(slug);
			return NULL;
		}
		free(slug);
		slug = numbered;
		place = slug_place(l, slug);
	}
	*place = (struct slug){.name = slug};
	l->slug_count++;
	return slug;
}

const struct lang *md_lang_for_info(const char *info) {
	static const struct {
		const char *name, *file;
	} known[] = {{"c", "x.c"}, {"h", "x.h"}, {"cpp", "x.cpp"}, {"c++", "x.cpp"}, {"cc", "x.cc"}, {"python", "x.py"},
		{"py", "x.py"}, {"python3", "x.py"}, {"js", "x.js"}, {"javascript", "x.js"}, {"jsx", "x.js"}, {"ts", "x.ts"},
		{"typescript", "x.ts"}, {"json", "x.json"}, {"jsonc", "x.json"}, {"sh", "x.sh"}, {"bash", "x.sh"},
		{"shell", "x.sh"}, {"zsh", "x.sh"}, {"rust", "x.rs"}, {"rs", "x.rs"}, {"go", "x.go"}, {"lua", "x.lua"},
		{"gd", "x.gd"}, {"gdscript", "x.gd"}, {"glsl", "x.glsl"}, {"css", "x.css"}, {"html", "x.html"},
		{"xml", "x.xml"}, {"yaml", "x.yaml"}, {"yml", "x.yml"}, {"toml", "x.toml"}, {"ini", "x.ini"}, {"diff", "x.diff"},
		{"patch", "x.diff"}, {"md", "x.md"}, {"markdown", "x.md"}, {"make", "Makefile"}, {"makefile", "Makefile"},
		{"cmake", "CMakeLists.txt"}, {"meson", "meson.build"}};
	if (info == NULL || info[0] == '\0') {
		return NULL;
	}
	char word[32];
	size_t n = 0;
	for (; info[n] != '\0' && info[n] != ' ' && info[n] != '{' && n + 1 < sizeof(word); n++) {
		word[n] = (char)tolower((unsigned char)info[n]);
	}
	word[n] = '\0';
	for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		if (strcmp(known[i].name, word) == 0) {
			return lang_find(known[i].file, "", 0);
		}
	}
	return NULL;
}

static void block_one(struct lay *l, int index, int x0, int x1, struct ctx ctx);

/* Is this block the one being edited (its first words are in the lines of it)? */
static bool live_owns(const struct lay *l, const struct md_node *node) {
	return l->live != NULL && node->source != NO_SOURCE && node->source >= l->live->start &&
		node->source <= l->live->end;
}

/* The block being edited, as it is written, here: from the left x0 in a column of the width to x1. */
static void live_place(struct lay *l, int x0, int x1, uint32_t colour) {
	struct md_page *page = l->page;
	if (l->live == NULL || page->live_placed) {
		return;
	}
	struct md_box box;
	if (!md_live_box(l->live, l->m, x1 - x0, colour, &box)) {
		l->failed = true;
		return;
	}
	page->live_placed = true;
	page->live_top = l->y;
	if (l->live->kind == ML_PROSE) {
		/* A thin bar in the margin says which block it is. */
		rect_push(l, x0 - 10, l->y, 3, MAX(box.height, 1), md_colour_rule, MI_ROUND | MI_EDIT);
	}
	for (size_t i = 0; i < box.item_count && !l->failed; i++) {
		struct md_item item = box.items[i];
		item.x += x0;
		item.y += l->y;
		item_push(l, &item);
	}
	block_record(l, l->live->start, l->y, l->y + box.height, NULL);
	l->y += box.height;
	page->live_bottom = l->y;
	l->y += percent(l->em, l->live->kind == ML_MONO ? 80 : 50);
	md_box_free(&box);
}

/* A paragraph of nothing but pictures (and the breaks between them), whose pictures can be shown. */
static bool images_only(const struct lay *l, const struct md_node *node) {
	if (l->m->image == NULL || node->run_count == 0) {
		return false;
	}
	bool any = false;
	for (size_t i = 0; i < node->run_count; i++) {
		const struct md_run *run = &l->doc->runs[node->run_first + i];
		if ((run->flags & MR_IMAGE) != 0) {
			int w, h;
			if (run->link < 0 || l->m->image(l->m->context, l->doc->links[run->link], &w, &h) == MD_IMAGE_FAILED) {
				return false;
			}
			any = true;
		} else if ((run->flags & (MR_SOFTBREAK | MR_HARDBREAK)) == 0) {
			return false;
		}
	}
	return any;
}

/* The pictures of such a paragraph, one under another, as wide as they are or the column allows. */
static void images_block(struct lay *l, const struct md_node *node, int x0, int x1) {
	for (size_t i = 0; i < node->run_count && !l->failed; i++) {
		const struct md_run *run = &l->doc->runs[node->run_first + i];
		if ((run->flags & MR_IMAGE) == 0) {
			continue;
		}
		int w = 0, h = 0, room = x1 - x0;
		enum md_image_state state = l->m->image(l->m->context, l->doc->links[run->link], &w, &h);
		if (state == MD_IMAGE_READY && w > 0 && h > 0) {
			/* Not bigger than it is, nor than the column, nor taller than a screen's worth of the text. */
			int shown_w = MIN(w, room);
			int shown_h = (int)((long)h * shown_w / w);
			int most_h = l->em * 40;
			if (shown_h > most_h) {
				shown_w = (int)((long)shown_w * most_h / shown_h);
				shown_h = most_h;
			}
			w = MAX(1, shown_w);
			h = MAX(1, shown_h);
		} else {
			w = room;
			h = l->em * 6;
		}
		item_push(l, &(struct md_item){.kind = MI_IMAGE, .x = x0, .y = l->y, .width = w, .height = h, .text = run->text,
			.length = run->length, .link = run->href >= 0 ? run->href : run->link, .picture = run->link,
			.source = node->source});
		plain_word(l, run->text, run->length, false);
		l->y += h + percent(l->em, 30);
	}
	plain_break(l);
}

static void block_children(struct lay *l, int index, int x0, int x1, struct ctx ctx) {
	for (int child = l->doc->nodes[index].first; child >= 0 && !l->failed; child = l->doc->nodes[child].next) {
		block_one(l, child, x0, x1, ctx);
	}
}

size_t md_row_end(const char *line, size_t length, size_t at, int columns) {
	while (at < length && columns-- > 0) {
		at++;
		while (at < length && ((unsigned char)line[at] & 0xc0) == 0x80) {
			at++;
		}
	}
	return at;
}

size_t md_colour_run(const char *line, const uint8_t *classes, size_t at, size_t end,
		uint8_t *class, size_t *chars) {
	*class = classes != NULL ? classes[at] : C_NORMAL;
	*chars = 0;
	while (at < end && (classes == NULL || classes[at] == *class)) {
		*chars += ((unsigned char)line[at++] & 0xc0) != 0x80;
	}
	return at;
}

static void code_block(struct lay *l, const struct md_node *node, int x0, int x1, bool plain_dim) {
	int pad = percent(l->em, 70);
	int slot = item_push(l, &(struct md_item){.kind = MI_RECT, .x = x0, .y = l->y, .width = x1 - x0, .height = 0,
		.colour = md_colour_code_back, .flags = MI_ROUND, .link = -1});
	int y0 = l->y;
	l->y += pad;
	const struct lang *lang = node->kind == MK_CODE ? md_lang_for_info(node->info) : NULL;
	enum md_face face = MF_CODE;
	int size = l->m->code_size;
	int cell64 = MAX(1, width_of(l, face, size, "0", 1));
	int columns = MAX(1, ((x1 - x0 - 2 * pad) * 64) / cell64);
	int line_h = height_of(l, face, size);
	line_h += percent(line_h, 12);
	const char *text = node->run_count > 0 ? l->doc->runs[node->run_first].text : "";
	size_t length = node->run_count > 0 ? l->doc->runs[node->run_first].length : 0;
	bool run_exact = node->run_count > 0 && l->doc->runs[node->run_first].exact;
	size_t run_source = node->run_count > 0 ? l->doc->runs[node->run_first].source : 0;
	/* A last line break does not begin another line. */
	if (length > 0 && text[length - 1] == '\n') {
		length--;
	}
	uint8_t state = 0;
	size_t at = 0;
	while (at <= length && !l->failed) {
		const char *end = memchr(text + at, '\n', length - at);
		size_t line_length = end != NULL ? (size_t)(end - (text + at)) : length - at;
		const char *line = text + at;
		/* Tabs as spaces to the next stop of four. */
		char *expanded = NULL;
		bool verbatim = run_exact;
		if (memchr(line, '\t', line_length) != NULL) {
			verbatim = false;
			expanded = malloc(line_length * 4 + 1);
			size_t used = 0;
			for (size_t i = 0; expanded != NULL && i < line_length; i++) {
				if (line[i] == '\t') {
					size_t stop = 4 - used % 4;
					memset(expanded + used, ' ', stop);
					used += stop;
				} else {
					expanded[used++] = line[i];
				}
			}
			if (expanded != NULL) {
				expanded[used] = '\0';
				line = owned(l, expanded);
				line_length = used;
			}
		}
		/* Zeroed: C_NORMAL is 0, and past line_max nothing is coloured. */
		uint8_t *classes = lang != NULL && line_length > 0 ? calloc(line_length, 1) : NULL;
		if (classes != NULL) {
			state = lang_line(lang, state, line, MIN(line_length, (size_t)line_max), classes);
		}
		/* The line in rows as wide as the box, cut at a character, in runs of one colour. */
		size_t done = 0;
		do {
			size_t row_end = md_row_end(line, line_length, done, columns);
			int x64 = (x0 + pad) * 64;
			for (size_t i = done; i < row_end;) {
				uint8_t class;
				size_t chars;
				size_t j = md_colour_run(line, classes, i, row_end, &class, &chars);
				struct md_item item = {.kind = MI_TEXT, .x = (x64 + 32) >> 6, .y = l->y + (line_h - height_of(l, face, size)) / 2,
					.width = (int)(chars * (size_t)cell64 + 32) >> 6, .height = height_of(l, face, size), .text = line + i,
					.length = j - i, .face = face, .size = size,
					.colour = plain_dim ? md_colour_dim : token_colour[class], .link = -1,
					.source = verbatim ? run_source + (size_t)(line - text) + i : node->source,
					.flags = verbatim ? MI_EXACT : 0};
				item.plain = plain_word(l, line + i, j - i, true);
				item_push(l, &item);
				x64 += (int)chars * cell64;
				i = j;
			}
			l->y += line_h;
			done = row_end;
		} while (done < line_length);
		free(classes);
		if (end == NULL) {
			break;
		}
		plain_put(l, "\n", 1);
		at = (size_t)(end - text) + 1;
		if (at > length) {
			break;
		}
	}
	l->y += pad;
	plain_break(l);
	if (slot >= 0) {
		l->page->items[slot].height = l->y - y0;
	}
}

static void table_block(struct lay *l, int index, int x0, int x1, struct ctx ctx) {
	const struct md_node *table = &l->doc->nodes[index];
	int columns = MAX(1, table->columns);
	int pad_x = percent(l->em, 60), pad_y = percent(l->em, 30);
	int *natural = calloc((size_t)columns, sizeof(int)), *longest = calloc((size_t)columns, sizeof(int));
	int *widths = calloc((size_t)columns, sizeof(int));
	if (natural == NULL || longest == NULL || widths == NULL) {
		free(natural);
		free(longest);
		free(widths);
		l->failed = true;
		return;
	}
	struct style body = {MF_TEXT, l->m->text_size, ctx.colour}, head = {MF_BOLD, l->m->text_size, ctx.colour};
	/* How wide each column would like to be, and the least it can be. */
	for (int row = table->first; row >= 0; row = l->doc->nodes[row].next) {
		int c = 0;
		for (int cell = l->doc->nodes[row].first; cell >= 0 && c < columns; cell = l->doc->nodes[cell].next, c++) {
			const struct md_node *node = &l->doc->nodes[cell];
			int saved = l->y;
			inline_layout(l, node, 0, 1 << 20, node->head ? head : body, 0, false);
			l->y = saved;
			natural[c] = MAX(natural[c], l->natural);
			longest[c] = MAX(longest[c], l->longest);
		}
	}
	int avail = (x1 - x0) - (columns + 1);
	int sum_natural = 0, sum_least = 0, spread = 0;
	for (int c = 0; c < columns; c++) {
		sum_natural += natural[c] + 2 * pad_x;
		sum_least += longest[c] + 2 * pad_x;
		spread += MAX(0, natural[c] - longest[c]);
	}
	for (int c = 0; c < columns; c++) {
		if (sum_natural <= avail) {
			widths[c] = natural[c] + 2 * pad_x;
		} else if (sum_least >= avail || spread == 0) {
			widths[c] = longest[c] + 2 * pad_x;
		} else {
			widths[c] = longest[c] + 2 * pad_x + (int)((long)(avail - sum_least) * MAX(0, natural[c] - longest[c]) / spread);
		}
	}
	int total = columns + 1;
	for (int c = 0; c < columns; c++) {
		total += widths[c];
	}
	int y_top = l->y;
	bool first_row = true;
	for (int row = table->first; row >= 0 && !l->failed; row = l->doc->nodes[row].next) {
		/* The height of the row: its tallest cell. */
		int height = 0, c = 0;
		for (int cell = l->doc->nodes[row].first; cell >= 0 && c < columns; cell = l->doc->nodes[cell].next, c++) {
			const struct md_node *node = &l->doc->nodes[cell];
			int saved = l->y;
			inline_layout(l, node, 0, widths[c] - 2 * pad_x, node->head ? head : body, 0, false);
			height = MAX(height, l->y - saved);
			l->y = saved;
		}
		height += 2 * pad_y;
		bool is_head = l->doc->nodes[row].first >= 0 && l->doc->nodes[l->doc->nodes[row].first].head;
		if (is_head) {
			rect_push(l, x0, l->y, total, height + 1, md_colour_table_head, 0);
		}
		int x = x0 + 1;
		c = 0;
		for (int cell = l->doc->nodes[row].first; cell >= 0 && c < columns; cell = l->doc->nodes[cell].next, c++) {
			const struct md_node *node = &l->doc->nodes[cell];
			int saved = l->y;
			l->y += pad_y;
			inline_layout(l, node, x + pad_x, widths[c] - 2 * pad_x, node->head ? head : body,
				node->level == 2 ? 1 : node->level == 3 ? 2 : 0, true);
			l->y = saved;
			x += widths[c] + 1;
		}
		if (first_row) {
			block_record(l, table->source, l->y, l->y + height, NULL);
		}
		first_row = false;
		l->y += height;
		rect_push(l, x0, l->y, total, 1, md_colour_rule, 0);
		l->y += 1;
	}
	rect_push(l, x0, y_top, total, 1, md_colour_rule, 0);
	int x = x0;
	for (int c = 0; c <= columns; c++) {
		rect_push(l, x, y_top, 1, l->y - y_top, md_colour_rule, 0);
		if (c < columns) {
			x += widths[c] + 1;
		}
	}
	free(natural);
	free(longest);
	free(widths);
	l->y += percent(l->em, 80);
}

static void list_block(struct lay *l, int index, int x0, int x1, struct ctx ctx) {
	const struct md_node *list = &l->doc->nodes[index];
	bool ordered = list->kind == MK_OL;
	int number = ordered ? list->level : 0;
	/* The room for a marker: as wide as the biggest number in the list. */
	int marker_room = percent(l->em, 150);
	if (ordered) {
		int count = 0;
		for (int item = list->first; item >= 0; item = l->doc->nodes[item].next) {
			count++;
		}
		char sample[32];
		int n = snprintf(sample, sizeof(sample), "%d.", number + count);
		marker_room = MAX(marker_room, (width_of(l, MF_TEXT, l->m->text_size, sample, (size_t)n) + 32) / 64 + percent(l->em, 60));
	}
	struct ctx inner = ctx;
	inner.tight = list->tight;
	inner.depth = ctx.depth + 1;
	for (int item = list->first; item >= 0 && !l->failed; item = l->doc->nodes[item].next, number++) {
		const struct md_node *node = &l->doc->nodes[item];
		int y0 = l->y;
		int text_h = height_of(l, MF_TEXT, l->m->text_size);
		int line_h = text_h + percent(text_h, 18);
		int marker_y = y0 + (line_h - text_h) / 2;
		if (node->first >= 0 && live_owns(l, &l->doc->nodes[node->first])) {
			/* The item being edited: its line as it is written, mark and all, where the bullet would be; what is
			 * under it (a list inside it) as usual. */
			live_place(l, x0, x1, ctx.colour);
			struct ctx rest = inner;
			for (int child = l->doc->nodes[node->first].next; child >= 0 && !l->failed; child = l->doc->nodes[child].next) {
				block_one(l, child, x0 + marker_room, x1, rest);
			}
			continue;
		}
		if (node->task != 0) {
			int box = percent(l->em, 100);
			int bx = x0 + marker_room - box - percent(l->em, 40), by = y0 + (line_h - box) / 2;
			item_push(l, &(struct md_item){.kind = MI_RECT, .x = bx, .y = by, .width = box, .height = box,
				.colour = node->task == 2 ? md_colour_link : md_colour_rule, .flags = MI_ROUND | MI_TASK, .link = -1,
				.source = node->task_offset});
			if (node->task == 1) {
				rect_push(l, bx + 2, by + 2, box - 4, box - 4, md_colour_code_back, MI_ROUND);
			} else {
				item_push(l, &(struct md_item){.kind = MI_TEXT, .x = bx + box / 6, .y = by + (box - height_of(l, MF_BOLD, box)) / 2,
					.width = box, .height = height_of(l, MF_BOLD, box), .text = "\xe2\x9c\x93", .length = 3, .face = MF_BOLD,
					.size = MAX(6, box * 85 / 100), .colour = md_colour_code_back, .flags = MI_LABEL, .link = -1,
					.plain = l->page->plain_length, .source = node->source});
			}
		} else {
			const char *bullet = ctx.depth == 0 ? "\xe2\x80\xa2" : ctx.depth == 1 ? "\xe2\x97\xa6" : "\xe2\x96\xaa";
			char *numbered = NULL;
			if (ordered && asprintf(&numbered, "%d.", number) < 0) {
				numbered = NULL;
			}
			const char *marker = ordered ? owned(l, numbered) : bullet;
			int w = (width_of(l, MF_TEXT, l->m->text_size, marker, strlen(marker)) + 32) / 64;
			item_push(l, &(struct md_item){.kind = MI_TEXT, .x = x0 + marker_room - w - percent(l->em, 40), .y = marker_y,
				.width = w, .height = text_h, .text = marker, .length = strlen(marker), .face = MF_TEXT,
				.size = l->m->text_size, .colour = ordered ? ctx.colour : md_colour_dim, .flags = MI_LABEL, .link = -1,
				.plain = l->page->plain_length, .source = node->source});
		}
		struct ctx item_ctx = inner;
		block_children(l, item, x0 + marker_room, x1, item_ctx);
		if (l->y < y0 + line_h) {
			l->y = y0 + line_h;
		}
		if (!list->tight) {
			/* a loose list has its paragraphs' own space */
		}
	}
	if (ctx.depth == 0) {
		l->y += percent(l->em, 40);
	}
}

static void block_one(struct lay *l, int index, int x0, int x1, struct ctx ctx) {
	const struct md_node *node = &l->doc->nodes[index];
	int em = l->em;
	if ((node->kind == MK_PARA || node->kind == MK_HEADING || node->kind == MK_CODE || node->kind == MK_HTML ||
			node->kind == MK_TABLE) && live_owns(l, node)) {
		live_place(l, x0, x1, ctx.colour);
		return;
	}
	switch (node->kind) {
	case MK_DOC:
		for (int child = node->first; child >= 0 && !l->failed; child = l->doc->nodes[child].next) {
			/* A blank line being edited between two blocks, or a block the reading did not agree with: before the
			 * first block that begins after it. */
			if (l->live != NULL && !l->page->live_placed && l->doc->nodes[child].source != NO_SOURCE &&
					l->doc->nodes[child].source > l->live->end) {
				live_place(l, x0, x1, ctx.colour);
			}
			block_one(l, child, x0, x1, ctx);
		}
		if (l->live != NULL && !l->page->live_placed) {
			live_place(l, x0, x1, ctx.colour);
		}
		break;
	case MK_PARA: {
		int y0 = l->y;
		struct style base = {MF_TEXT, l->m->text_size, ctx.colour};
		if (images_only(l, node)) {
			images_block(l, node, x0, x1);
			block_record(l, node->source, y0, l->y, NULL);
			l->y += percent(em, 80);
			break;
		}
		inline_layout(l, node, x0, x1 - x0, base, 0, true);
		block_record(l, node->source, y0, l->y, NULL);
		l->y += ctx.tight || node->tight ? percent(em, 12) : percent(em, 80);
		break;
	}
	case MK_HEADING: {
		static const int factor[] = {190, 155, 130, 115, 105, 100};
		int level = MIN(MAX(node->level, 1), 6);
		if (l->y > 0) {
			l->y += percent(em, 60);
		}
		int y0 = l->y;
		struct style base = {MF_BOLD, percent(l->m->text_size, factor[level - 1]), md_colour_heading};
		inline_layout(l, node, x0, x1 - x0, base, 0, true);
		if (level <= 2) {
			l->y += percent(em, 20);
			rect_push(l, x0, l->y, x1 - x0, 1, md_colour_rule, 0);
			l->y += 1;
		}
		block_record(l, node->source, y0, l->y, slug_make(l, node));
		l->y += percent(em, level <= 2 ? 70 : 50);
		break;
	}
	case MK_QUOTE: {
		if (live_owns(l, node)) {
			size_t at = l->live->start;
			while (at < l->live->end && l->live->source[at] == ' ') {
				at++;
			}
			if (at < l->live->end && l->live->source[at] == '>') {
				live_place(l, x0, x1, ctx.colour); /* the whole quote, marks and all */
				break;
			}
		}
		int slot = item_push(l, &(struct md_item){.kind = MI_RECT, .x = x0, .y = l->y, .width = 4, .height = 0,
			.colour = md_colour_quote_bar, .flags = MI_ROUND, .link = -1});
		int y0 = l->y;
		struct ctx inner = ctx;
		inner.colour = md_colour_quote;
		block_children(l, index, x0 + percent(em, 110), x1, inner);
		if (slot >= 0) {
			l->page->items[slot].height = MAX(0, l->y - y0 - percent(em, 60));
		}
		break;
	}
	case MK_UL:
	case MK_OL:
		list_block(l, index, x0, x1, ctx);
		break;
	case MK_ITEM:
		block_children(l, index, x0, x1, ctx);
		break;
	case MK_HR: {
		l->y += percent(em, 40);
		block_record(l, node->source, l->y, l->y + 2, NULL);
		rect_push(l, x0, l->y, x1 - x0, 2, md_colour_rule, 0);
		l->y += 2 + percent(em, 90);
		break;
	}
	case MK_CODE:
	case MK_HTML: {
		int y0 = l->y;
		code_block(l, node, x0, x1, node->kind == MK_HTML);
		block_record(l, node->source, y0, l->y, NULL);
		l->y += percent(em, 80);
		break;
	}
	case MK_TABLE: {
		int y0 = l->y;
		table_block(l, index, x0, x1, ctx);
		(void)y0;
		break;
	}
	case MK_ROW:
	case MK_CELL:
		break;
	}
}

bool md_layout(const struct md_doc *doc, const struct md_metrics *metrics, const struct md_live *live, struct md_page *page) {
	memset(page, 0, sizeof(*page));
	struct lay lay = {.doc = doc, .m = metrics, .page = page, .em = metrics->text_size, .live = live};
	if (doc->node_count > 0) {
		block_one(&lay, 0, 0, metrics->width, (struct ctx){.colour = colour_text});
	}
	page->height = lay.y;
	free(lay.atoms);
	free(lay.line);
	free(lay.slugs);
	if (lay.failed) {
		md_page_free(page);
		return false;
	}
	return true;
}

void md_page_free(struct md_page *page) {
	for (size_t i = 0; i < page->block_count; i++) {
		free(page->blocks[i].slug);
	}
	for (size_t i = 0; i < page->owned_count; i++) {
		free(page->owned[i]);
	}
	free(page->items);
	free(page->blocks);
	free(page->plain);
	free(page->owned);
	memset(page, 0, sizeof(*page));
}

int md_page_y_of_source(const struct md_page *page, size_t source) {
	int y = 0;
	for (size_t i = 0; i < page->block_count; i++) {
		if (page->blocks[i].source <= source) {
			y = page->blocks[i].y;
		} else {
			break;
		}
	}
	return y;
}

size_t md_page_source_at(const struct md_page *page, int py) {
	size_t source = 0;
	for (size_t i = 0; i < page->block_count; i++) {
		if (page->blocks[i].y <= py) {
			source = page->blocks[i].source;
		} else {
			break;
		}
	}
	return source;
}

int md_page_y_of_slug(const struct md_page *page, const char *slug) {
	for (size_t i = 0; i < page->block_count; i++) {
		if (page->blocks[i].slug != NULL && strcmp(page->blocks[i].slug, slug) == 0) {
			return page->blocks[i].y;
		}
	}
	return -1;
}

bool md_item_in(const struct md_page *page, size_t index, size_t from, size_t to) {
	const struct md_item *item = &page->items[index];
	return item->kind == MI_TEXT && (item->flags & MI_LABEL) == 0 && item->plain < to && item->plain + item->length > from;
}

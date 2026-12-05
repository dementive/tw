#include <string.h>

#include "fuzz.h"
#include "markdown.h"

static int width64(void *context, enum md_face face, int size, const char *text, size_t length) {
	return (int)length * size * 32;
}

static int ascent(void *context, enum md_face face, int size) {
	return size;
}

static int line_height(void *context, enum md_face face, int size) {
	return size + 4;
}

static enum md_image_state image(void *context, const char *url, int *width, int *height) {
	*width = 100;
	*height = 50;
	return strlen(url) % 3;
}

/* The first two bytes say how wide the page is and where the caret is. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	if (size < 2) {
		return 0;
	}
	int width = 1 + data[0] * 6;
	size_t length = size - 2;
	size_t caret = length > 0 ? data[1] % (length + 1) : 0;
	/* A copy of just the text's size, so that reading past it is seen. */
	char *text = malloc(length > 0 ? length : 1);
	memcpy(text, data + 2, length);
	struct md_metrics metrics = {.width64 = width64, .ascent = ascent, .line_height = line_height,
		.image = image, .text_size = 14, .code_size = 13, .width = width};
	struct md_doc doc;
	if (md_doc_read(&doc, text, length)) {
		struct md_live live = {.source = text, .length = length};
		bool editing = md_region(text, length, caret, &live.start, &live.end, &live.kind);
		for (int pass = 0; pass < (editing ? 2 : 1); pass++) {
			struct md_page page;
			if (md_layout(&doc, &metrics, pass == 1 ? &live : NULL, &page)) {
				md_page_y_of_source(&page, caret);
				md_page_source_at(&page, page.height / 2);
				md_page_y_of_slug(&page, "a");
				for (size_t i = 0; i < page.item_count; i++) {
					md_item_in(&page, i, 0, page.plain_length);
				}
				md_page_free(&page);
			}
		}
		md_doc_free(&doc);
	}
	uint16_t *styles = malloc((length > 0 ? length : 1) * sizeof(*styles));
	md_styles(text, length, styles);
	free(styles);
	free(text);
	return 0;
}

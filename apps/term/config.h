/* One shell per window. History is allocated as lines leave the screen. */
#define TERM_FONT "monospace"
enum {
	font_pixels = 15,
	padding = 4,
	history_lines = 4096,
	history_bytes = 8 * 1024 * 1024,
	foreground = 0xd8dee9,
	background = 0x171a20,
};

/* ANSI colours on the dark background, then their bright counterparts. */
static const uint32_t palette[16] = {
	0x222831, 0xe77f89, 0x9acb92, 0xe6c477, 0x80afe5, 0xc79bdc, 0x80c8cd, 0xd8dee9,
	0x818b9c, 0xff99a3, 0xb2e6a8, 0xffdc91, 0x9ecbff, 0xdeb5f5, 0x9ce4ea, 0xf7f9fc,
};

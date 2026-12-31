#ifndef TW_APP_INPUT_H
#define TW_APP_INPUT_H

/* Held down with a key. */
enum {
	KEYS_CTRL = 1,
	KEYS_ALT = 2,
	KEYS_SHIFT = 4,
};

/* A cursor by name, which the compositor's theme draws, or none at all. */
enum seat_cursor {
	SEAT_CURSOR_DEFAULT,
	SEAT_CURSOR_POINTER, /* a hand */
	SEAT_CURSOR_TEXT,
	SEAT_CURSOR_RESIZE_COLUMN, /* between two columns */
	SEAT_CURSOR_CROSSHAIR,
	SEAT_CURSOR_NONE,
	SEAT_CURSOR_MOVE,
	SEAT_CURSOR_RESIZE_ROW,     /* between two rows */
	SEAT_CURSOR_RESIZE_FALLING, /* a corner: the upper left, the lower right */
	SEAT_CURSOR_RESIZE_RISING,  /* the other two */
};

#endif

#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "popup.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))

/* --- Menus --------------------------------------------------------------------- */

struct menu *menu_new(void) {
	return calloc(1, sizeof(struct menu));
}

static struct menu_item *menu_next(struct menu *menu) {
	struct menu_item *grown = realloc(menu->items, (menu->count + 1) * sizeof(*grown));
	if (grown == NULL) {
		return NULL;
	}
	menu->items = grown;
	memset(&grown[menu->count], 0, sizeof(*grown));
	return &grown[menu->count++];
}

void menu_add(struct menu *menu, const char *label, const char *hint, int id, bool enabled) {
	struct menu_item *item = menu_next(menu);
	if (item != NULL) {
		item->label = strdup(label);
		item->hint = hint != NULL ? strdup(hint) : NULL;
		item->id = id;
		item->enabled = enabled;
	}
}

void menu_separator(struct menu *menu) {
	/* Not at the start, nor twice in a row. */
	if (menu->count == 0 || menu->items[menu->count - 1].separator) {
		return;
	}
	struct menu_item *item = menu_next(menu);
	if (item != NULL) {
		item->separator = true;
		item->id = -1;
	}
}

void menu_submenu(struct menu *menu, const char *label, struct menu *sub) {
	struct menu_item *item = menu_next(menu);
	if (item != NULL) {
		item->label = strdup(label);
		item->enabled = sub != NULL && sub->count > 0;
		item->sub = sub;
		item->id = -1;
	} else {
		menu_free(sub);
	}
}

void menu_free(struct menu *menu) {
	if (menu == NULL) {
		return;
	}
	for (size_t i = 0; i < menu->count; i++) {
		free(menu->items[i].label);
		free(menu->items[i].hint);
		menu_free(menu->items[i].sub);
	}
	free(menu->items);
	free(menu);
}

enum {
	menu_pad = 4,
	menu_row = 28,
	menu_separator_height = 9,
	menu_side = 14,
};

/* Menus that are open: the first, and the submenu of its entry that is open,
 * and so on. */
struct level {
	struct menu *menu;
	int x, y, width, height;
	long hover;       /* the entry under the pointer or the keyboard, or -1 */
};

static struct level levels[3];
static size_t level_count;
static struct menu *root_menu;
static int window_w, window_h;

static void level_measure(struct level *level, int x, int y) {
	ui_font(font_size);
	int widest = 0;
	int height = 2 * menu_pad;
	for (size_t i = 0; i < level->menu->count; i++) {
		const struct menu_item *item = &level->menu->items[i];
		if (item->separator) {
			height += menu_separator_height;
			continue;
		}
		int w = ui_text_width(item->label, strlen(item->label));
		if (item->hint != NULL) {
			w += 32 + ui_text_width(item->hint, strlen(item->hint));
		} else if (item->sub != NULL) {
			w += 28;
		}
		widest = MAX(widest, w);
		height += menu_row;
	}
	level->width = widest + 2 * menu_side;
	level->height = height;
	/* Kept inside the window. */
	level->x = MAX(0, MIN(x, window_w - level->width));
	level->y = MAX(0, MIN(y, window_h - level->height));
}

void menu_open(struct menu *menu, int x, int y, int window_width, int window_height) {
	menu_close();
	if (menu == NULL || menu->count == 0) {
		menu_free(menu);
		return;
	}
	root_menu = menu;
	window_w = window_width;
	window_h = window_height;
	levels[0] = (struct level){.menu = menu, .hover = -1};
	level_measure(&levels[0], x, y);
	level_count = 1;
}

bool menu_is_open(void) {
	return level_count > 0;
}

void menu_close(void) {
	level_count = 0;
	menu_free(root_menu);
	root_menu = NULL;
}

/* Where entry `index` of a level is, in the window. */
static int entry_y(const struct level *level, size_t index) {
	int y = level->y + menu_pad;
	for (size_t i = 0; i < index; i++) {
		y += level->menu->items[i].separator ? menu_separator_height : menu_row;
	}
	return y;
}

void menu_draw(void) {
	ui_font(font_size);
	int line = ui_line_height();
	for (size_t l = 0; l < level_count; l++) {
		const struct level *level = &levels[l];
		ui_round(level->x - 1, level->y - 1, level->width + 2, level->height + 2, 7, colour_line, 255);
		ui_round(level->x, level->y, level->width, level->height, 6, colour_toolbar, 255);
		for (size_t i = 0; i < level->menu->count; i++) {
			const struct menu_item *item = &level->menu->items[i];
			int y = entry_y(level, i);
			if (item->separator) {
				ui_fill(level->x + 6, y + menu_separator_height / 2, level->width - 12, 1, colour_line);
				continue;
			}
			uint32_t colour = item->enabled ? colour_text : colour_dim;
			if ((long)i == level->hover && item->enabled) {
				ui_round(level->x + 3, y, level->width - 6, menu_row, 5, colour_accent, 255);
				colour = 0xffffff;
			}
			ui_text(level->x + menu_side, y + (menu_row - line) / 2, item->label, level->width, colour);
			if (item->hint != NULL) {
				int w = ui_text_width(item->hint, strlen(item->hint));
				ui_text(level->x + level->width - menu_side - w, y + (menu_row - line) / 2, item->hint,
					w + 2, (long)i == level->hover && item->enabled ? 0xffffff : colour_dim);
			} else if (item->sub != NULL) {
				ui_text(level->x + level->width - menu_side - 8, y + (menu_row - line) / 2, "\xe2\x80\xba",
					16, colour);
			}
		}
	}
}

/* The entry of a level at the point, or -1. */
static long entry_at(const struct level *level, int x, int y) {
	if (x < level->x || x >= level->x + level->width || y < level->y || y >= level->y + level->height) {
		return -1;
	}
	for (size_t i = 0; i < level->menu->count; i++) {
		int top = entry_y(level, i);
		int height = level->menu->items[i].separator ? menu_separator_height : menu_row;
		if (y >= top && y < top + height) {
			return level->menu->items[i].separator ? -1 : (long)i;
		}
	}
	return -1;
}

/* Opens the submenu of an entry beside it. */
static void submenu_open(size_t level_index, long entry) {
	struct level *level = &levels[level_index];
	level_count = level_index + 1;
	const struct menu_item *item = &level->menu->items[entry];
	if (item->sub != NULL && item->enabled && level_index + 1 < sizeof(levels) / sizeof(levels[0])) {
		levels[level_index + 1] = (struct level){.menu = item->sub, .hover = -1};
		level_measure(&levels[level_index + 1], level->x + level->width - 4, entry_y(level, (size_t)entry) - menu_pad);
		level_count = level_index + 2;
	}
}

bool menu_motion(int x, int y) {
	bool changed = false;
	/* The deepest level the pointer is in wins. */
	for (size_t l = level_count; l-- > 0;) {
		long entry = entry_at(&levels[l], x, y);
		if (entry < 0 && !(x >= levels[l].x && x < levels[l].x + levels[l].width)) {
			continue;
		}
		if (entry != levels[l].hover) {
			levels[l].hover = entry;
			changed = true;
			if (entry >= 0 && levels[l].menu->items[entry].sub != NULL) {
				submenu_open(l, entry);
			} else if (level_count > l + 1) {
				level_count = l + 1;
			}
		}
		return changed;
	}
	return changed;
}

int menu_click(int x, int y, bool *outside) {
	*outside = false;
	for (size_t l = level_count; l-- > 0;) {
		long entry = entry_at(&levels[l], x, y);
		if (entry < 0) {
			if (x >= levels[l].x && x < levels[l].x + levels[l].width && y >= levels[l].y &&
					y < levels[l].y + levels[l].height) {
				return -1; /* the edge or a line: nothing happens */
			}
			continue;
		}
		const struct menu_item *item = &levels[l].menu->items[entry];
		if (!item->enabled) {
			return -1;
		}
		if (item->sub != NULL) {
			submenu_open(l, entry);
			levels[l].hover = entry;
			return -1;
		}
		int id = item->id;
		menu_close();
		return id;
	}
	*outside = true;
	menu_close();
	return -1;
}

int menu_key(xkb_keysym_t sym, bool *used) {
	*used = true;
	struct level *level = &levels[level_count - 1];
	long count = (long)level->menu->count;
	long step = 0;
	switch (sym) {
	case XKB_KEY_Escape:
		if (level_count > 1) {
			level_count--;
		} else {
			menu_close();
		}
		return -1;
	case XKB_KEY_Up:
		step = -1;
		break;
	case XKB_KEY_Down:
		step = 1;
		break;
	case XKB_KEY_Right:
		if (level->hover >= 0 && level->menu->items[level->hover].sub != NULL) {
			submenu_open(level_count - 1, level->hover);
			if (level_count > 1) {
				levels[level_count - 1].hover = -1;
			}
		}
		return -1;
	case XKB_KEY_Left:
		if (level_count > 1) {
			level_count--;
		}
		return -1;
	case XKB_KEY_Return:
	case XKB_KEY_KP_Enter:
	case XKB_KEY_space:
		if (level->hover >= 0) {
			const struct menu_item *item = &level->menu->items[level->hover];
			if (item->enabled && item->sub != NULL) {
				submenu_open(level_count - 1, level->hover);
			} else if (item->enabled) {
				int id = item->id;
				menu_close();
				return id;
			}
		}
		return -1;
	default:
		return -1; /* taken, and nothing done: a menu is modal */
	}
	/* Up and down skip lines and entries that are off. */
	long at = level->hover;
	for (long tries = 0; tries < count; tries++) {
		at = at < 0 ? (step > 0 ? 0 : count - 1) : (at + step + count) % count;
		if (!level->menu->items[at].separator && level->menu->items[at].enabled) {
			level->hover = at;
			if (level->menu->items[at].sub != NULL && false) {
				submenu_open(level_count - 1, at);
			}
			break;
		}
	}
	return -1;
}

/* --- Dialogs ------------------------------------------------------------------- */

static struct dialog current;
static bool dialog_open_now;

static void dialog_release(struct dialog *dialog) {
	free(dialog->title);
	free(dialog->text);
	for (int i = 0; i < 6; i++) {
		free(dialog->buttons[i]);
	}
}

void dialog_open(const struct dialog *dialog) {
	dialog_close();
	current = *dialog;
	current.edit = dialog->edit;
	dialog_open_now = true;
}

bool dialog_is_open(void) {
	return dialog_open_now;
}

void dialog_close(void) {
	if (dialog_open_now) {
		dialog_release(&current);
		current = (struct dialog){0};
		dialog_open_now = false;
	}
}

void dialog_set_text(const char *text) {
	if (dialog_open_now) {
		free(current.text);
		current.text = strdup(text);
	}
}

enum {
	dialog_width_max = 480,
	dialog_pad = 20,
	button_height_px = 32,
	button_gap = 8,
};

void dialog_draw(int window_width, int window_height) {
	if (!dialog_open_now) {
		return;
	}
	struct dialog *d = &current;
	ui_blend(0, 0, window_width, window_height, 0x000000, 130);
	ui_font(font_size);
	int line = ui_line_height();
	int width = MIN(dialog_width_max, window_width - 40);
	int inner = width - 2 * dialog_pad;
	/* How tall the text is, wrapped. */
	int text_lines = d->text != NULL ? ui_text_lines(d->text, inner, 12) : 0;
	/* Lines broken by the text itself count too. */
	int breaks = 0;
	for (const char *at = d->text != NULL ? d->text : ""; *at != '\0'; at++) {
		breaks += *at == '\n';
	}
	text_lines = MAX(text_lines, breaks + 1);
	if (d->text == NULL) {
		text_lines = 0;
	}
	int height = dialog_pad + (line + 6) + 10 + text_lines * line + (d->field ? 14 + line + 12 : 0) +
		20 + button_height_px + dialog_pad;
	d->width = width;
	d->height = height;
	d->x = (window_width - width) / 2;
	d->y = MAX(20, (window_height - height) / 3);
	ui_round(d->x - 1, d->y - 1, width + 2, height + 2, 9, colour_line, 255);
	ui_round(d->x, d->y, width, height, 8, colour_toolbar, 255);
	int y = d->y + dialog_pad;
	ui_font(font_size + 2);
	ui_text(d->x + dialog_pad, y, d->title, inner, colour_text);
	ui_font(font_size);
	y += line + 16;
	if (d->text != NULL) {
		/* One paragraph per line of the text, each wrapped. */
		const char *at = d->text;
		while (*at != '\0') {
			const char *end = strchr(at, '\n');
			size_t length = end != NULL ? (size_t)(end - at) : strlen(at);
			char *part = strndup(at, length);
			if (part != NULL) {
				int drawn = 0;
				const char *rest = part;
				while (*rest != '\0' && drawn < 6) {
					size_t fit = text_fit(rest, ui_px(inner) * 64, true);
					if (fit == 0) {
						break;
					}
					char *row = strndup(rest, fit);
					if (row != NULL) {
						ui_text(d->x + dialog_pad, y, row, inner, colour_dim);
						free(row);
					}
					y += line;
					drawn++;
					rest += fit;
					while (*rest == ' ') {
						rest++;
					}
				}
				if (drawn == 0) {
					y += line; /* an empty line */
				}
				free(part);
			}
			at += length + (end != NULL ? 1 : 0);
		}
	}
	if (d->field) {
		y += 14;
		field_draw(&d->edit, d->x + dialog_pad, y, inner, line + 12, colour_field, colour_text,
			colour_accent);
		ui_frame(d->x + dialog_pad, y, inner, line + 12, colour_line);
	}
	/* The buttons, right aligned. */
	int count = 0;
	while (count < 6 && d->buttons[count] != NULL) {
		count++;
	}
	int widths[6], total = 0;
	for (int i = 0; i < count; i++) {
		widths[i] = ui_text_width(d->buttons[i], strlen(d->buttons[i])) + 28;
		total += widths[i] + (i > 0 ? button_gap : 0);
	}
	int x = d->x + width - dialog_pad - total;
	d->button_y = d->y + height - dialog_pad - button_height_px;
	d->button_height = button_height_px;
	for (int i = 0; i < count; i++) {
		d->button_x[i] = x;
		d->button_width[i] = widths[i];
		bool focused = i == d->focus;
		ui_round(x, d->button_y, widths[i], button_height_px, 6, focused ? colour_accent : colour_field, 255);
		if (!focused) {
			ui_frame(x, d->button_y, widths[i], button_height_px, colour_line);
		}
		ui_text(x + 14, d->button_y + (button_height_px - line) / 2, d->buttons[i], widths[i],
			focused ? 0xffffff : colour_text);
		x += widths[i] + button_gap;
	}
}

/* Closes the dialog and calls back with the button picked. */
static void dialog_finish(int button) {
	struct dialog finished = current;
	char *text = strdup(finished.edit.text);
	current = (struct dialog){0};
	dialog_open_now = false;
	if (finished.done != NULL) {
		finished.done(button, text != NULL ? text : "", finished.data);
	}
	free(text);
	dialog_release(&finished);
}

static int button_count(void) {
	int count = 0;
	while (count < 6 && current.buttons[count] != NULL) {
		count++;
	}
	return count;
}

bool dialog_key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (!dialog_open_now) {
		return false;
	}
	int count = button_count();
	if (sym == XKB_KEY_Escape) {
		if (current.cancel >= 0) {
			dialog_finish(current.cancel);
		}
	} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
		dialog_finish(current.focus);
	} else if (sym == XKB_KEY_Tab || (!current.field && (sym == XKB_KEY_Right || sym == XKB_KEY_Left))) {
		bool back = (mods & WIN_SHIFT) != 0 || sym == XKB_KEY_Left;
		current.focus = (current.focus + (back ? count - 1 : 1)) % count;
	} else if (current.field) {
		if (!field_key(&current.edit, sym, mods) && text[0] != '\0' && (mods & (WIN_CTRL | WIN_ALT)) == 0) {
			field_insert(&current.edit, text);
		}
	}
	return true;
}

bool dialog_click(int x, int y) {
	if (!dialog_open_now) {
		return false;
	}
	int count = button_count();
	for (int i = 0; i < count; i++) {
		if (x >= current.button_x[i] && x < current.button_x[i] + current.button_width[i] &&
				y >= current.button_y && y < current.button_y + current.button_height) {
			dialog_finish(i);
			return true;
		}
	}
	return true;
}

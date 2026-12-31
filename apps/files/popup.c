#include <stdlib.h>
#include <string.h>

#include "../common/fuzzy.h"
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

/* --- Fields -------------------------------------------------------------------- */

bool field_edit_key(struct field *field, xkb_keysym_t sym, unsigned mods) {
	if ((mods & (KEYS_CTRL | KEYS_ALT)) == KEYS_CTRL && (sym == XKB_KEY_c || sym == XKB_KEY_x)) {
		char *text = field_selection(field);
		if (text != NULL) {
			const struct win_mime types[] = {{"text/plain;charset=utf-8", text}, {"text/plain", text}};
			if (win_clipboard_set(types, 2) && sym == XKB_KEY_x) {
				field_key(field, XKB_KEY_BackSpace, 0);
			}
			free(text);
		}
		return true;
	}
	if ((mods & (KEYS_CTRL | KEYS_ALT)) == KEYS_CTRL && sym == XKB_KEY_v) {
		size_t length;
		char *text = win_clipboard_get("text/plain;charset=utf-8", &length);
		if (text == NULL) {
			text = win_clipboard_get("text/plain", &length);
		}
		if (text != NULL) {
			field_paste(field, text);
			free(text);
		}
		return true;
	}
	return field_key(field, sym, mods);
}

/* --- Dialogs ------------------------------------------------------------------- */

static struct dialog current;
static bool dialog_open_now;
/* Those a later question came over, to be back when it is answered. */
static struct dialog behind[4];
static size_t behind_count;

static void dialog_release(struct dialog *dialog) {
	free(dialog->title);
	free(dialog->text);
	for (int i = 0; i < 6; i++) {
		free(dialog->buttons[i]);
	}
}

/* What was under the dialog that has gone is the dialog again. */
static void dialog_back(void) {
	dialog_open_now = behind_count > 0;
	current = dialog_open_now ? behind[--behind_count] : (struct dialog){0};
}

void dialog_open(const struct dialog *dialog) {
	if (dialog_open_now) {
		if (behind_count == sizeof(behind) / sizeof(behind[0])) {
			dialog_release(&current);
		} else {
			behind[behind_count++] = current;
		}
	}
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
		dialog_back();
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
	dialog_back();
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
	} else if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab || (!current.field && (sym == XKB_KEY_Right || sym == XKB_KEY_Left))) {
		bool back = (mods & KEYS_SHIFT) != 0 || sym == XKB_KEY_ISO_Left_Tab || sym == XKB_KEY_Left;
		current.focus = (current.focus + (back ? count - 1 : 1)) % count;
	} else if (current.field) {
		if (!field_edit_key(&current.edit, sym, mods) && text[0] != '\0' && (mods & (KEYS_CTRL | KEYS_ALT)) == 0) {
			field_insert(&current.edit, text);
		}
	}
	return true;
}

bool dialog_click(int x, int y) {
	if (!dialog_open_now) {
		return false;
	}
	if (current.field && field_click(&current.edit, x, y, false)) {
		return true;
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

/* --- A list to pick from ----------------------------------------------------------------- */

static struct {
	bool open;
	char *title;
	char **labels;
	size_t count;
	struct field field;
	long *shown;           /* the items that match, best first */
	size_t shown_count;
	size_t selected;       /* a place in `shown` */
	void (*done)(long index, bool checked, void *data);
	void *data;
	char *check_label;     /* a box under the list, or NULL */
	bool checked;
	int x, y, width, row_height, first;
	int check_y;           /* where the box is, as last drawn */
} picker;

enum {
	picker_rows = 10,
	picker_width = 460,
};

static void picker_filter(void) {
	int *scores = malloc(picker.count * sizeof(*scores) + 1);
	long *order = malloc(picker.count * sizeof(*order) + 1);
	size_t used = 0;
	for (size_t i = 0; scores != NULL && order != NULL && i < picker.count; i++) {
		int score = fuzzy_score(picker.field.text, picker.labels[i]);
		if (score > FUZZY_NO_MATCH) {
			/* Insertion by score: the list is short. */
			size_t at = used++;
			while (at > 0 && scores[at - 1] < score) {
				scores[at] = scores[at - 1];
				order[at] = order[at - 1];
				at--;
			}
			scores[at] = score;
			order[at] = (long)i;
		}
	}
	free(scores);
	free(picker.shown);
	picker.shown = order;
	picker.shown_count = order != NULL ? used : 0;
	picker.selected = 0;
	picker.first = 0;
}

void picker_open(const char *title, char *const *labels, size_t count,
		void (*done)(long index, bool checked, void *data), void *data) {
	picker_close();
	picker.title = strdup(title);
	picker.labels = calloc(count + 1, sizeof(char *));
	for (size_t i = 0; picker.labels != NULL && i < count; i++) {
		picker.labels[i] = strdup(labels[i]);
	}
	picker.count = count;
	field_set(&picker.field, "");
	picker.done = done;
	picker.data = data;
	picker.open = true;
	picker_filter();
}

void picker_checkbox(const char *label) {
	if (picker.open) {
		free(picker.check_label);
		picker.check_label = strdup(label);
		picker.checked = false;
	}
}

bool picker_is_open(void) {
	return picker.open;
}

void picker_close(void) {
	if (!picker.open) {
		return;
	}
	free(picker.title);
	free(picker.check_label);
	for (size_t i = 0; i < picker.count; i++) {
		free(picker.labels[i]);
	}
	free(picker.labels);
	free(picker.shown);
	memset(&picker, 0, sizeof(picker));
}

void picker_draw(int window_width, int window_height) {
	if (!picker.open) {
		return;
	}
	ui_blend(0, 0, window_width, window_height, 0x000000, 130);
	ui_font(font_size);
	int line = ui_line_height(), row = line + 10;
	int width = MIN(picker_width, window_width - 40);
	size_t rows = MIN(picker.shown_count, (size_t)picker_rows);
	int height = 16 + line + 10 + line + 12 + 8 + (int)MAX(rows, 1) * row + 12 + (picker.check_label != NULL ? row + 4 : 0);
	int x = (window_width - width) / 2, y = MAX(20, (window_height - height) / 4);
	picker.x = x;
	picker.y = y;
	picker.width = width;
	picker.row_height = row;
	ui_round(x - 1, y - 1, width + 2, height + 2, 9, colour_line, 255);
	ui_round(x, y, width, height, 8, colour_toolbar, 255);
	ui_text(x + 16, y + 14, picker.title, width - 32, colour_dim);
	int field_y = y + 14 + line + 8;
	field_draw(&picker.field, x + 12, field_y, width - 24, line + 12, colour_field, colour_text, colour_accent);
	ui_frame(x + 12, field_y, width - 24, line + 12, colour_line);
	int list_y = field_y + line + 12 + 8;
	/* The window of the list follows the selection. */
	if (picker.selected < (size_t)picker.first) {
		picker.first = (int)picker.selected;
	} else if (picker.selected >= (size_t)picker.first + picker_rows) {
		picker.first = (int)picker.selected - picker_rows + 1;
	}
	if (picker.shown_count == 0) {
		ui_text(x + 16, list_y + 5, "Nothing matches", width - 32, colour_dim);
	}
	for (size_t i = 0; i < rows; i++) {
		size_t at = (size_t)picker.first + i;
		if (at >= picker.shown_count) {
			break;
		}
		int ry = list_y + (int)i * row;
		bool selected = at == picker.selected;
		if (selected) {
			ui_round(x + 8, ry, width - 16, row, 5, colour_accent, 255);
		}
		ui_text(x + 18, ry + 5, picker.labels[picker.shown[at]], width - 36, selected ? 0xffffff : colour_text);
	}
	if (picker.check_label != NULL) {
		/* The box under the list: ticked with Tab or a click. */
		int cy = list_y + (int)MAX(rows, 1) * row + 8;
		picker.check_y = cy;
		ui_fill(x + 12, cy - 6, width - 24, 1, colour_line);
		ui_round(x + 16, cy + (row - 16) / 2, 16, 16, 4, picker.checked ? colour_accent : colour_field, 255);
		ui_frame(x + 16, cy + (row - 16) / 2, 16, 16, colour_line);
		if (picker.checked) {
			ui_text(x + 19, cy + (row - line) / 2, "\xe2\x9c\x93", 14, 0xffffff);
		}
		ui_text(x + 40, cy + (row - line) / 2, picker.check_label, width - 56, colour_text);
	}
}

/* Leaves without picking: the one that asked is told, with -1, so that it can let go of what it kept. */
static void picker_cancel(void) {
	void (*done)(long, bool, void *) = picker.done;
	void *data = picker.data;
	picker_close();
	if (done != NULL) {
		done(-1, false, data);
	}
}

void picker_scroll(int delta, bool wheel) {
	static int pixels; /* of a finger's, short of a row */
	int rows = delta * 3;
	if (!wheel) {
		pixels += delta;
		rows = picker.row_height > 0 ? pixels / picker.row_height : 0;
		pixels -= rows * picker.row_height;
	}
	int last = MAX(0, (int)picker.shown_count - picker_rows);
	picker.first = MAX(0, MIN(picker.first + rows, last));
	/* The one selected goes with it, so that Return takes what is on show. */
	if (picker.selected < (size_t)picker.first) {
		picker.selected = (size_t)picker.first;
	} else if (picker.selected >= (size_t)picker.first + picker_rows) {
		picker.selected = (size_t)picker.first + picker_rows - 1;
	}
}

/* Picks the one selected, closing the panel first. */
static void picker_pick(void) {
	long index = picker.shown_count > 0 ? picker.shown[picker.selected] : -1;
	bool checked = picker.checked;
	void (*done)(long, bool, void *) = picker.done;
	void *data = picker.data;
	picker_close();
	if (done != NULL) {
		done(index, checked, data);
	}
}

bool picker_key(xkb_keysym_t sym, const char *text, unsigned mods) {
	if (!picker.open) {
		return false;
	}
	if (sym == XKB_KEY_Escape) {
		picker_cancel();
	} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
		picker_pick();
	} else if (sym == XKB_KEY_Tab && picker.check_label != NULL) {
		picker.checked = !picker.checked;
	} else if (sym == XKB_KEY_Down || (sym == XKB_KEY_n && (mods & KEYS_CTRL) != 0)) {
		picker.selected = picker.shown_count > 0 ? (picker.selected + 1) % picker.shown_count : 0;
	} else if (sym == XKB_KEY_Up || (sym == XKB_KEY_p && (mods & KEYS_CTRL) != 0)) {
		picker.selected = picker.shown_count > 0 ? (picker.selected + picker.shown_count - 1) % picker.shown_count : 0;
	} else if (sym == XKB_KEY_Page_Down) {
		picker.selected = MIN(picker.selected + picker_rows, picker.shown_count > 0 ? picker.shown_count - 1 : 0);
	} else if (sym == XKB_KEY_Page_Up) {
		picker.selected = picker.selected > picker_rows ? picker.selected - picker_rows : 0;
	} else if (field_edit_key(&picker.field, sym, mods)) {
		picker_filter();
	} else if (text[0] != '\0' && (mods & (KEYS_CTRL | KEYS_ALT)) == 0) {
		field_insert(&picker.field, text);
		picker_filter();
	}
	return true;
}

bool picker_click(int x, int y) {
	if (!picker.open) {
		return false;
	}
	if (field_click(&picker.field, x, y, false)) {
		return true;
	}
	int list_y = picker.y + 14 + ui_line_height() + 8 + ui_line_height() + 12 + 8;
	if (picker.check_label != NULL && x >= picker.x && x < picker.x + picker.width && y >= picker.check_y &&
			y < picker.check_y + picker.row_height) {
		picker.checked = !picker.checked;
		return true;
	}
	if (x >= picker.x && x < picker.x + picker.width && y >= list_y && picker.row_height > 0) {
		size_t at = (size_t)picker.first + (size_t)((y - list_y) / picker.row_height);
		if (at < picker.shown_count && (y - list_y) / picker.row_height < picker_rows) {
			picker.selected = at;
			picker_pick();
			return true;
		}
	}
	if (x < picker.x || x >= picker.x + picker.width || y < picker.y) {
		picker_cancel(); /* a click away from it leaves it */
	}
	return true;
}

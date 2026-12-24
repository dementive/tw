#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "stitch.h"

/*
 * A picture is looked at in cells, a few pixels wide and one high, each known
 * by a hash. Where the page went is what most of the rows that are there only
 * once say, looked for in strips of `strip` cells, so that what does not move
 * with the page (a bar at the side, a video) spoils its own strips and no
 * other. That vote is then checked against all that changed.
 *
 * What stands still over the page is found cell by cell: it is where it was,
 * and is not what the page would have there. Such a cell is a stain, on the
 * page only until a picture shows what is under it.
 */
enum {
	cell = 8,
	strip = 8,          /* cells */
	least_votes = 6,
	least_overlap = 8,  /* rows of the page in both pictures */
	still_most = 30,    /* thousandths that may change with the page at rest */
	near_rows = 24,     /* a stain's shadow reaches this far */
	near_cells = 2,
	bar_cells = 5,      /* at the right edge, where a scrollbar is */
};

enum stain {
	CLEAN,
	NEAR,    /* close to one, and may have its shadow on it */
	STAINED,
	DOUBTED, /* only while a mask is made */
};

static int cells_of(int width) {
	return (width + cell - 1) / cell;
}

/* --- What a picture looks like ----------------------------------------------- */

/* The top bit says whether all of a cell's pixels are one colour. */
#define PLAIN 0x80000000u

static uint32_t cell_hash(const uint32_t *pixels, int count) {
	uint32_t hash = 0x9e3779b9u, differ = 0;
	for (int i = 0; i < count; i++) {
		hash = (hash ^ (pixels[i] & 0xffffff)) * 0x01000193u;
		hash ^= hash >> 15;
		differ |= pixels[i] ^ pixels[0];
	}
	return (hash & ~PLAIN) | ((differ & 0xffffff) == 0 ? PLAIN : 0);
}

bool sight_take(struct sight *sight, const uint32_t *pixels, int width, int height) {
	int cells = cells_of(width);
	if (sight->cells == NULL) {
		sight->cells = malloc((size_t)cells * (size_t)height * sizeof(*sight->cells));
		if (sight->cells == NULL) {
			return false;
		}
	}
	uint32_t *out = sight->cells;
	for (int y = 0; y < height; y++, pixels += width) {
		for (int x = 0; x < width; x += cell) {
			*out++ = cell_hash(pixels + x, width - x < cell ? width - x : cell);
		}
	}
	return true;
}

int sight_changed(const struct sight *a, const struct sight *b, int width, int height) {
	size_t count = (size_t)cells_of(width) * (size_t)height, changed = 0;
	for (size_t i = 0; i < count; i++) {
		changed += a->cells[i] != b->cells[i];
	}
	/* Rounded up: one that differs is not none. */
	return (int)((changed * 1000 + count - 1) / count);
}

void sight_free(struct sight *sight) {
	free(sight->cells);
	sight->cells = NULL;
}

/* --- The page ---------------------------------------------------------------- */

/* Which picture a row of the page came from as it was laid. */
struct laid {
	int row;    /* the first */
	int offset; /* where that picture's top is on the page */
};

struct stitch {
	int width, height, cells;
	int rows_most, rows;
	int offset;          /* of the last picture on the page */
	int own;             /* the first of its rows that the page has from it */
	uint32_t *page;
	size_t mapped;
	int fd;
	uint8_t *stains;     /* a cell of the page */
	uint8_t *mask;       /* a cell of the picture: what stands still in it */
	int8_t *known;       /* a cell of the picture: > 0 has shown the page so far, < 0 not */
	struct sight last, next;
	struct laid *laid;
	size_t laid_count, laid_room;
	int steps;
	int *sides;          /* a column of cells: > 0 for one of a bar at the side */
	int bar[bar_cells];  /* in how many steps something moved there by itself */
	/* For the vote: rows of a strip by their hash. */
	uint32_t *keys;
	int *places;
	size_t table;
	int *votes;          /* by distance */
};

static void stitch_free(struct stitch *stitch) {
	if (stitch->page != NULL) {
		munmap(stitch->page, stitch->mapped);
	}
	if (stitch->fd >= 0) {
		close(stitch->fd);
	}
	free(stitch->stains);
	free(stitch->mask);
	free(stitch->known);
	free(stitch->sides);
	sight_free(&stitch->last);
	sight_free(&stitch->next);
	free(stitch->laid);
	free(stitch->keys);
	free(stitch->places);
	free(stitch->votes);
	free(stitch);
}

struct stitch *stitch_new(int width, int height, int rows) {
	struct stitch *stitch = calloc(1, sizeof(*stitch));
	if (stitch == NULL) {
		return NULL;
	}
	stitch->width = width;
	stitch->height = height;
	stitch->cells = cells_of(width);
	stitch->rows_most = rows > height ? rows : height;
	stitch->mapped = (size_t)width * (size_t)stitch->rows_most * sizeof(*stitch->page);
	stitch->fd = memfd_create("tw-shot", MFD_CLOEXEC);
	/* A file with holes: a row takes memory once something is laid there. */
	void *page = stitch->fd >= 0 && ftruncate(stitch->fd, (off_t)stitch->mapped) == 0 ?
		mmap(NULL, stitch->mapped, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE,
			stitch->fd, 0) : MAP_FAILED;
	stitch->page = page != MAP_FAILED ? page : NULL;
	stitch->table = 64;
	while (stitch->table < (size_t)height * 2) {
		stitch->table *= 2;
	}
	stitch->stains = calloc((size_t)stitch->rows_most, (size_t)stitch->cells);
	stitch->mask = malloc((size_t)height * (size_t)stitch->cells);
	stitch->known = calloc((size_t)height, (size_t)stitch->cells);
	stitch->sides = calloc((size_t)stitch->cells, sizeof(*stitch->sides));
	stitch->keys = malloc(stitch->table * 2 * sizeof(*stitch->keys));
	stitch->places = malloc(stitch->table * 2 * sizeof(*stitch->places));
	stitch->votes = malloc((size_t)height * sizeof(*stitch->votes));
	if (stitch->page == NULL || stitch->stains == NULL || stitch->mask == NULL ||
			stitch->known == NULL || stitch->sides == NULL ||
			stitch->keys == NULL || stitch->places == NULL || stitch->votes == NULL) {
		stitch_free(stitch);
		return NULL;
	}
	return stitch;
}

int stitch_rows(const struct stitch *stitch) {
	return stitch->rows;
}

/* --- Where it goes ----------------------------------------------------------- */

enum { nowhere = -1, twice = -2 };

static uint32_t row_hash(const uint32_t *cells, int count, bool *plain) {
	uint32_t hash = 0;
	*plain = true;
	for (int i = 0; i < count; i++) {
		hash = (hash ^ cells[i]) * 0x85ebca6bu;
		hash ^= hash >> 13;
		*plain = *plain && (cells[i] & PLAIN) != 0 && cells[i] == cells[0];
	}
	return hash;
}

/* Notes where in a strip each row is, together with the two below it, since a
 * picture drawn at twice its size has every row twice; `twice` for one that is
 * there more than once, and those of one colour not at all. */
static void rows_note(const uint32_t *cells, int across, int count, int height,
		uint32_t *keys, int *places, size_t table) {
	for (size_t i = 0; i < table; i++) {
		places[i] = nowhere;
	}
	uint32_t hashes[3] = {0};
	bool plain[3];
	for (int y = 0; y < height; y++, cells += across) {
		hashes[y % 3] = row_hash(cells, count, &plain[y % 3]);
		uint32_t above = hashes[(y + 1) % 3], middle = hashes[(y + 2) % 3], here = hashes[y % 3];
		if (y < 2 || (plain[0] && plain[1] && plain[2] && above == here && middle == here)) {
			continue;
		}
		uint32_t hash = ((above * 31 ^ middle) * 0x85ebca6bu ^ here) * 0xc2b2ae35u;
		hash ^= hash >> 16;
		size_t at = hash & (table - 1);
		while (places[at] != nowhere && keys[at] != hash) {
			at = (at + 1) & (table - 1);
		}
		places[at] = places[at] == nowhere ? y : twice;
		keys[at] = hash;
	}
}

static void vote(struct stitch *stitch) {
	const int height = stitch->height;
	memset(stitch->votes, 0, (size_t)height * sizeof(*stitch->votes));
	uint32_t *keys[2] = {stitch->keys, stitch->keys + stitch->table};
	int *places[2] = {stitch->places, stitch->places + stitch->table};
	for (int first = 0; first < stitch->cells; first += strip) {
		int count = stitch->cells - first < strip ? stitch->cells - first : strip;
		rows_note(stitch->last.cells + first, stitch->cells, count, height, keys[0], places[0],
			stitch->table);
		rows_note(stitch->next.cells + first, stitch->cells, count, height, keys[1], places[1],
			stitch->table);
		for (size_t i = 0; i < stitch->table; i++) {
			if (places[1][i] < 0) {
				continue;
			}
			size_t at = keys[1][i] & (stitch->table - 1);
			while (places[0][at] != nowhere && keys[0][at] != keys[1][i]) {
				at = (at + 1) & (stitch->table - 1);
			}
			int moved = places[0][at] >= 0 ? places[0][at] - places[1][i] : 0;
			if (moved > 0) {
				stitch->votes[moved]++;
			}
		}
	}
}

/* How well a distance accounts for what changed. */
struct fit {
	long agree;  /* cells with something in them that are where they would be */
	long differ; /* changed, and not to what would be there */
};

static struct fit fit_of(const struct stitch *stitch, int moved, int step) {
	struct fit fit = {0};
	const int cells = stitch->cells;
	for (int y = 0; y + moved < stitch->height; y += step) {
		const uint32_t *now = stitch->next.cells + (size_t)y * (size_t)cells;
		const uint32_t *was = stitch->last.cells + (size_t)y * (size_t)cells;
		const uint32_t *from = was + (size_t)moved * (size_t)cells;
		for (int i = 0; i < cells; i++) {
			if (now[i] == was[i]) {
				continue; /* at rest, or as good as */
			}
			if (now[i] == from[i]) {
				fit.agree += (now[i] & PLAIN) == 0;
			} else {
				fit.differ++;
			}
		}
	}
	return fit;
}

static bool fits(struct fit fit) {
	return fit.agree >= 16 && fit.agree * 3 >= fit.differ;
}

/* The distance the page went, or 0 if none accounts for the picture. `hard`:
 * enough changed for a page that repeats itself to be worth the search. */
static int distance(struct stitch *stitch, int expected, bool hard) {
	const int most = stitch->height - least_overlap;
	vote(stitch);
	int best = 0, second = 0;
	for (int i = 1; i < most; i++) {
		if (best == 0 || stitch->votes[i] > stitch->votes[best]) {
			second = best;
			best = i;
		} else if (second == 0 || stitch->votes[i] > stitch->votes[second]) {
			second = i;
		}
	}
	if (best > 0 && stitch->votes[best] >= least_votes &&
			(second == 0 || stitch->votes[best] >= stitch->votes[second] * 2) &&
			fits(fit_of(stitch, best, 1))) {
		return best;
	}
	if (!hard) {
		return 0;
	}
	/* No row is there only once: a page of lines all alike. Every distance is
	 * tried, on some of the rows. Several will do, and only what was expected
	 * says which; with nothing expected it is anyone's guess. */
	int found = 0, others = 0;
	for (int i = 1; i < most; i++) {
		struct fit fit = fit_of(stitch, i, 7);
		if (fit.agree * 7 < 16 || fit.differ * 5 > fit.agree) {
			continue;
		}
		others += found != 0;
		if (found == 0 || abs(i - expected) < abs(found - expected)) {
			found = i;
		}
	}
	bool known = expected > 0 ? abs(found - expected) <= 2 + expected / 20 : others == 0;
	return found != 0 && known && fits(fit_of(stitch, found, 1)) ? found : 0;
}

/* --- What stands still ------------------------------------------------------- */

/* One is at this cell, or beside it: at its edge a cell is a part of each. */
static bool stained_about(const uint8_t *mask, int cells, int y, int i) {
	const uint8_t *row = mask + (size_t)y * (size_t)cells;
	return row[i] >= STAINED || (i > 0 && row[i - 1] >= STAINED) ||
		(i + 1 < cells && row[i + 1] >= STAINED);
}

/* A row most of which stands still: of a bar across the window. */
static bool across(const uint8_t *row, int cells) {
	int still = 0;
	for (int i = 0; i < cells; i++) {
		still += row[i] == STAINED;
	}
	return still * 5 >= cells * 2;
}

/*
 * Finds the columns of a bar at the side: between what bars there are across
 * the window, most of what is in them stands still. A cell of such a bar can
 * look like the page by chance, or have the same blank behind it; the column as
 * a whole cannot.
 */
static void sides_find(struct stitch *stitch) {
	const int cells = stitch->cells, height = stitch->height;
	int top = 0, bottom = height;
	for (int y = 0; y < height / 2; y++) {
		top = across(stitch->mask + (size_t)y * (size_t)cells, cells) ? y + 1 : top;
	}
	for (int y = height - 1; y > height / 2; y--) {
		bottom = across(stitch->mask + (size_t)y * (size_t)cells, cells) ? y : bottom;
	}
	for (int i = 0; i < cells; i++) {
		int still = 0, all = 0;
		for (int y = top; y < bottom; y++) {
			size_t at = (size_t)y * (size_t)cells + (size_t)i;
			if ((stitch->next.cells[at] & PLAIN) == 0) {
				all++;
				still += stitch->mask[at] == STAINED;
			}
		}
		if (all >= 4) {
			stitch->sides[i] += still * 10 >= all * 7 ? 1 : -1;
		}
	}
}

static void mask_make(struct stitch *stitch, int moved) {
	const int cells = stitch->cells, height = stitch->height;
	const uint32_t *last = stitch->last.cells, *next = stitch->next.cells;
	uint8_t *mask = stitch->mask;
	for (int y = 0; y < height; y++) {
		for (int i = 0; i < cells; i++) {
			size_t at = (size_t)y * (size_t)cells + (size_t)i;
			size_t far = (size_t)moved * (size_t)cells;
			bool below = y + moved < height, above = y >= moved;
			bool as_page = (below && next[at] == last[at + far]) ||
				(above && last[at] == next[at - far]);
			mask[at] = next[at] != last[at] || as_page ? CLEAN : below || above ? STAINED : NEAR;
		}
	}
	sides_find(stitch);
	/* A bit of the page that happens to look as the one before it did there
	 * (a blank, most of all) is taken for one too, if a real one lies where the page would have shown what it is.
	 * What the same place has been so far decides. */
	for (int y = 0; y < height; y++) {
		for (int i = 0; i < cells; i++) {
			size_t at = (size_t)y * (size_t)cells + (size_t)i;
			if (mask[at] == STAINED &&
					(y + moved >= height || stained_about(mask, cells, y + moved, i)) &&
					(y < moved || stained_about(mask, cells, y - moved, i))) {
				mask[at] = DOUBTED;
			}
		}
	}
	for (size_t at = 0; at < (size_t)height * (size_t)cells; at++) {
		int8_t *known = &stitch->known[at];
		if (mask[at] == DOUBTED) {
			mask[at] = *known > 0 ? CLEAN : STAINED;
		} else if (mask[at] == CLEAN) {
			*known += *known < 3;
		} else if (mask[at] == STAINED) {
			/* Once is no proof of a place that has shown the page. */
			mask[at] = *known > 0 ? NEAR : STAINED;
			*known -= *known > -8;
		}
	}
	/* Its shadow: up and down, then to the sides. */
	for (int i = 0; i < cells; i++) {
		for (int pass = 0; pass < 2; pass++) {
			int since = near_rows + 1;
			for (int step = 0; step < height; step++) {
				uint8_t *at = &mask[(size_t)(pass == 0 ? step : height - 1 - step) *
					(size_t)cells + (size_t)i];
				since = *at == STAINED ? 0 : since + 1;
				*at = *at == CLEAN && since <= near_rows ? NEAR : *at;
			}
		}
	}
	for (int y = 0; y < height; y++) {
		uint8_t *row = mask + (size_t)y * (size_t)cells;
		for (int i = 0; i < cells; i++) {
			for (int j = i - near_cells; j <= i + near_cells && row[i] == CLEAN; j++) {
				if (j >= 0 && j < cells && row[j] == STAINED) {
					row[i] = NEAR;
				}
			}
		}
	}
}

/* What moved near the right edge, but not with the page: a scrollbar. */
static void bar_look(struct stitch *stitch, int moved) {
	const int cells = stitch->cells;
	for (int i = 0; i < bar_cells && i < cells; i++) {
		int rows = 0;
		for (int y = 0; y + moved < stitch->height; y++) {
			size_t at = (size_t)y * (size_t)cells + (size_t)(cells - 1 - i);
			uint32_t now = stitch->next.cells[at];
			rows += now != stitch->last.cells[at] &&
				now != stitch->last.cells[at + (size_t)moved * (size_t)cells];
		}
		stitch->bar[i] += rows > 1;
	}
}

/* --- Laying it ---------------------------------------------------------------- */

static bool laid_note(struct stitch *stitch, int row, int offset) {
	if (stitch->laid_count == stitch->laid_room) {
		size_t room = stitch->laid_room == 0 ? 64 : stitch->laid_room * 2;
		struct laid *grown = realloc(stitch->laid, room * sizeof(*grown));
		if (grown == NULL) {
			return false;
		}
		stitch->laid = grown;
		stitch->laid_room = room;
	}
	stitch->laid[stitch->laid_count++] = (struct laid){row, offset};
	return true;
}

static void cell_lay(struct stitch *stitch, const uint32_t *pixels, int row, int y, int i) {
	int count = stitch->width - i * cell < cell ? stitch->width - i * cell : cell;
	memcpy(stitch->page + (size_t)row * (size_t)stitch->width + i * cell,
		pixels + (size_t)y * (size_t)stitch->width + i * cell, (size_t)count * sizeof(*pixels));
}

/* Where the top of the picture is that a row of the page was first laid from. */
static int offset_of(const struct stitch *stitch, int row) {
	size_t first = 0, end = stitch->laid_count;
	while (end - first > 1) {
		size_t middle = (first + end) / 2;
		if (stitch->laid[middle].row > row) {
			end = middle;
		} else {
			first = middle;
		}
	}
	return stitch->laid[first].offset;
}

static uint32_t page_cell(const struct stitch *stitch, int row, int i) {
	int count = stitch->width - i * cell < cell ? stitch->width - i * cell : cell;
	return cell_hash(stitch->page + (size_t)row * (size_t)stitch->width + i * cell, count);
}

static void lay(struct stitch *stitch, const uint32_t *pixels, int moved) {
	const int cells = stitch->cells, height = stitch->height;
	const uint8_t *mask = stitch->mask;
	/* The rows the page has from the last picture were laid before it was
	 * known what stands still in it. */
	for (int y = stitch->own; y < height; y++) {
		uint8_t *stains = stitch->stains + (size_t)(stitch->offset + y) * (size_t)cells;
		memcpy(stains, mask + (size_t)y * (size_t)cells, (size_t)cells);
	}
	int offset = stitch->offset + moved;
	for (int y = 0; y + moved < height; y++) {
		int row = offset + y;
		uint8_t *stains = stitch->stains + (size_t)row * (size_t)cells;
		/* A bar that lets the page through is where it was, but does not
		 * look as it did. One at the foot of the window is told by what is
		 * further up being different: that is the page. */
		int from = row - offset_of(stitch, row);
		bool foot = from >= height * 3 / 4 && y >= height / 10 && y < height * 3 / 4;
		for (int i = 0; i < cells; i++) {
			size_t at = (size_t)y * (size_t)cells + (size_t)i;
			if (stitch->sides[i] > 0) {
				continue; /* there is nothing under it to be seen */
			}
			if (mask[at] < stains[i] || (foot && mask[at] == CLEAN &&
					page_cell(stitch, row, i) != stitch->next.cells[at])) {
				cell_lay(stitch, pixels, row, y, i);
				stains[i] = mask[at];
			}
		}
	}
	int first = height - moved;
	memcpy(stitch->page + (size_t)stitch->rows * (size_t)stitch->width,
		pixels + (size_t)first * (size_t)stitch->width,
		(size_t)moved * (size_t)stitch->width * sizeof(*pixels));
	memcpy(stitch->stains + (size_t)stitch->rows * (size_t)cells,
		mask + (size_t)first * (size_t)cells, (size_t)moved * (size_t)cells);
	stitch->own = first;
	stitch->offset = offset;
	stitch->rows += moved;
}

enum stitch_result stitch_add(struct stitch *stitch, const uint32_t *pixels, int expected,
		int *moved) {
	*moved = 0;
	bool first = stitch->rows == 0;
	if (!sight_take(first ? &stitch->last : &stitch->next, pixels, stitch->width,
			stitch->height)) {
		return STITCH_LOST;
	}
	if (first) {
		memcpy(stitch->page, pixels, (size_t)stitch->width * (size_t)stitch->height *
			sizeof(*pixels));
		stitch->rows = stitch->height;
		return laid_note(stitch, 0, 0) ? STITCH_MOVED : STITCH_LOST;
	}
	int changed = sight_changed(&stitch->last, &stitch->next, stitch->width, stitch->height);
	if (changed == 0) {
		return STITCH_SAME;
	}
	int went = distance(stitch, expected, changed > still_most);
	if (went == 0) {
		return changed <= still_most ? STITCH_SAME : STITCH_LOST;
	}
	if (stitch->rows + went > stitch->rows_most ||
			!laid_note(stitch, stitch->rows, stitch->offset + went)) {
		return STITCH_FULL;
	}
	mask_make(stitch, went);
	bar_look(stitch, went);
	lay(stitch, pixels, went);
	stitch->steps++;
	struct sight kept = stitch->last;
	stitch->last = stitch->next;
	stitch->next = kept;
	*moved = went;
	return STITCH_MOVED;
}

/* --- The whole ----------------------------------------------------------------- */

/* The colour that most of a strip one cell wide has where it is of one, by the
 * rows of the first picture: what a bar at the side has behind it. */
static uint32_t behind(const struct stitch *stitch, int i) {
	uint32_t found = 0xff000000;
	int lead = 0;
	int count = stitch->width - i * cell < cell ? stitch->width - i * cell : cell;
	for (int y = 0; y < stitch->height; y++) {
		const uint32_t *at = stitch->page + (size_t)y * (size_t)stitch->width + i * cell;
		bool plain = true;
		for (int x = 1; x < count; x++) {
			plain = plain && at[x] == at[0];
		}
		if (!plain) {
			continue;
		}
		if (lead == 0) {
			found = at[0];
		}
		lead += at[0] == found ? 1 : -1;
	}
	return found;
}

/* What stood still and never let the page be seen under it is on the page once
 * for every picture. The first stays; the rest are what is behind it. */
static void stains_clean(struct stitch *stitch) {
	for (int i = 0; i < stitch->cells; i++) {
		uint32_t color = behind(stitch, i);
		bool side = stitch->sides[i] > 0;
		int count = stitch->width - i * cell < cell ? stitch->width - i * cell : cell;
		for (int row = stitch->height; row < stitch->rows; row++) {
			bool stained = stitch->stains[(size_t)row * (size_t)stitch->cells + (size_t)i] ==
				STAINED;
			if (!stained && !side) {
				continue;
			}
			/* The same in the same place of the first picture, still there
			 * now that others have shown what else there was to see. */
			uint32_t mine = page_cell(stitch, row, i);
			if (mine != page_cell(stitch, row - offset_of(stitch, row), i) ||
					(!stained && (mine & PLAIN) != 0)) {
				continue;
			}
			uint32_t *at = stitch->page + (size_t)row * (size_t)stitch->width + i * cell;
			for (int x = 0; x < count; x++) {
				at[x] = color;
			}
		}
	}
}

int stitch_finish(struct stitch *stitch, int *width, int *height) {
	stains_clean(stitch);
	*width = stitch->width;
	for (int i = 0; i < bar_cells && i < stitch->cells - 1; i++) {
		if (stitch->steps > 0 && stitch->bar[i] * 2 > stitch->steps) {
			*width = (stitch->cells - 1 - i) * cell;
		}
	}
	*height = stitch->rows;
	int fd = stitch->fd;
	stitch->fd = -1;
	/* What was not filled was never there. */
	if (ftruncate(fd, (off_t)((size_t)stitch->rows * (size_t)stitch->width *
			sizeof(*stitch->page))) != 0) {
		close(fd);
		fd = -1;
	}
	stitch_free(stitch);
	return fd;
}

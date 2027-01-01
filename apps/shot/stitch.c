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
 * What stands still over the page (a header, a button, the shadow of either) is
 * a matter of the place in the window, not of the page, and one step does not
 * tell it for sure: a blank looks the same everywhere. So each place has trust,
 * which it gains when what was there is where the page took it and loses when
 * it is not. Of each row of the page two samples are kept for a while, from two
 * places, and when some more steps have been seen the one from the better place
 * is taken.
 */
enum {
	cell = 8,
	strip = 8,          /* cells */
	least_votes = 6,
	least_overlap = 8,  /* rows of the page in both pictures */
	trust_most = 30,
	near_rows = 6,      /* the edge of what stands still reaches this far past it */
	second_heights = 4, /* of the window: how much of the page has a second sample */
	bar_cells = 5,      /* at the right edge, where a scrollbar is */
};

/* How a place is thought of. */
enum rank {
	CLEAN,
	NEAR,    /* beside one that is not */
	STANDS,  /* what is there stands still, or lets the page through */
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
	uint32_t *page;      /* the first sample of each row, and in the end the best */
	size_t mapped;
	int fd;
	uint32_t *second;    /* the other sample of the last `second_rows` rows, in a ring */
	int *second_at;      /* where in the window it was; -1: there is none */
	int second_rows;
	int settled;         /* the first row that is not yet decided on */
	int8_t *trust;       /* a cell of the window */
	uint8_t *ranks;      /* the same, from it */
	struct sight last, next;
	struct laid *laid;
	size_t laid_count, laid_room;
	int steps;
	int bar[bar_cells];  /* in how many steps something moved there by itself */
	/* For the vote: rows of a strip by their hash. */
	uint32_t *keys;
	int *places;
	size_t table;
	size_t *occupied;
	uint8_t *since;
	int *votes;          /* by distance */
};

static void stitch_free(struct stitch *stitch) {
	if (stitch->page != NULL) {
		munmap(stitch->page, stitch->mapped);
	}
	if (stitch->fd >= 0) {
		close(stitch->fd);
	}
	free(stitch->second);
	free(stitch->second_at);
	free(stitch->trust);
	free(stitch->ranks);
	sight_free(&stitch->last);
	sight_free(&stitch->next);
	free(stitch->laid);
	free(stitch->keys);
	free(stitch->places);
	free(stitch->since);
	free(stitch->occupied);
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
	size_t cells = (size_t)height * (size_t)stitch->cells;
	stitch->second_rows = height * second_heights;
	stitch->second = malloc((size_t)stitch->second_rows * (size_t)width *
		sizeof(*stitch->second));
	stitch->second_at = malloc((size_t)stitch->second_rows * sizeof(*stitch->second_at));
	stitch->trust = calloc(cells, 1);
	stitch->ranks = malloc(cells);
	stitch->keys = malloc(stitch->table * 2 * sizeof(*stitch->keys));
	stitch->places = malloc(stitch->table * 2 * sizeof(*stitch->places));
	stitch->occupied = malloc((size_t)height * sizeof(*stitch->occupied));
	stitch->since = malloc((size_t)stitch->cells);
	stitch->votes = malloc((size_t)height * sizeof(*stitch->votes));
	if (stitch->page == NULL || stitch->second == NULL || stitch->second_at == NULL ||
			stitch->trust == NULL || stitch->ranks == NULL || stitch->keys == NULL ||
			stitch->places == NULL || stitch->votes == NULL || !stitch->occupied || !stitch->since) {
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
static size_t rows_note(const uint32_t *cells, int across, int count, int height,
		uint32_t *keys, int *places, size_t table, size_t *occupied) {
	size_t used = 0;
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
		if (occupied && places[at] == nowhere) {
			occupied[used++] = at;
		}
		places[at] = places[at] == nowhere ? y : twice;
		keys[at] = hash;
	}
	return used;
}

static void vote(struct stitch *stitch) {
	const int height = stitch->height;
	memset(stitch->votes, 0, (size_t)height * sizeof(*stitch->votes));
	uint32_t *keys[2] = {stitch->keys, stitch->keys + stitch->table};
	int *places[2] = {stitch->places, stitch->places + stitch->table};
	for (int first = 0; first < stitch->cells; first += strip) {
		int count = stitch->cells - first < strip ? stitch->cells - first : strip;
		rows_note(stitch->last.cells + first, stitch->cells, count, height, keys[0], places[0],
			stitch->table, NULL);
		size_t used = rows_note(stitch->next.cells + first, stitch->cells, count, height, keys[1], places[1],
			stitch->table, stitch->occupied);
		for (size_t k = 0; k < used; k++) {
			size_t i = stitch->occupied[k];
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
 * it did go somewhere, so that a page that repeats itself is worth the search. */
static int distance(struct stitch *stitch, int expected, bool hard) {
	const int most = stitch->height - least_overlap;
	vote(stitch);
	int best = 0, second = 0;
	for (int i = 1; i < most; i++) {
		best = best == 0 || stitch->votes[i] > stitch->votes[best] ? i : best;
	}
	/* The one beside it is no rival: at a scale like 1.25 a page can go half a
	 * pixel, and each thing on it is then drawn at one or the other. */
	for (int i = 1; i < most; i++) {
		if (abs(i - best) > 1 && (second == 0 || stitch->votes[i] > stitch->votes[second])) {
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

static void trust_add(struct stitch *stitch, size_t at, int by) {
	int trust = stitch->trust[at] + by;
	stitch->trust[at] = (int8_t)(trust > trust_most ? trust_most : trust < -trust_most ?
		-trust_most : trust);
}

/* Compares each place with the one the page took what was there to. If it is not
 * there, at least one of the two is not the page's: the one with less trust. */
static void trust_learn(struct stitch *stitch, int moved) {
	size_t far = (size_t)moved * (size_t)stitch->cells;
	size_t count = (size_t)(stitch->height - moved) * (size_t)stitch->cells;
	const uint32_t *last = stitch->last.cells, *next = stitch->next.cells;
	/* After next to no distance the middle of anything large is where it
	 * would be. */
	bool tells = moved * 8 >= stitch->height;
	const int height = stitch->height;
	for (size_t at = 0; at < count; at++) {
		size_t from = at + far;
		if (next[at] == last[from]) {
			trust_add(stitch, at, tells);
			trust_add(stitch, from, tells);
			continue;
		}
		int here = stitch->trust[at], there = stitch->trust[from];
		if (here == there) {
			/* The one that changed is more likely to be the page's, and then
			 * the one further from the top and the foot of the window. */
			here -= next[at] == last[at];
			there -= next[from] == last[from];
		}
		if (here == there) {
			int y = (int)(at / (size_t)stitch->cells), y_from = y + moved;
			here = y < height - 1 - y ? y : height - 1 - y;
			there = y_from < height - 1 - y_from ? y_from : height - 1 - y_from;
		}
		trust_add(stitch, at, here < there ? -2 : here == there ? -1 : 0);
		trust_add(stitch, from, there < here ? -2 : here == there ? -1 : 0);
	}
}

static void ranks_make(struct stitch *stitch) {
	const int cells = stitch->cells, height = stitch->height;
	uint8_t *ranks = stitch->ranks;
	if (cells <= 0) {
		return;
	}
	/* Sweep whole rows in memory order. Only STANDS propagates. */
	for (int pass = 0; pass < 2; pass++) {
		memset(stitch->since, 0, (size_t)cells);
		for (int step = 0; step < height; step++) {
			size_t row = (size_t)(pass ? height - 1 - step : step) * (size_t)cells;
			for (int i = 0; i < cells; i++) {
				size_t at = row + (size_t)i;
				if (!pass) {
					ranks[at] = stitch->trust[at] < 0 ? STANDS : CLEAN;
				}
				if (ranks[at] == STANDS) {
					stitch->since[i] = near_rows;
				} else if (stitch->since[i]) {
					stitch->since[i]--;
					ranks[at] = NEAR;
				}
			}
		}
	}
	for (int y = 0; y < height; y++) {
		uint8_t *row = ranks + (size_t)y * (size_t)cells;
		for (int i = 0; i < cells; i++) {
			if (row[i] == CLEAN && ((i > 0 && row[i - 1] == STANDS) ||
					(i + 1 < cells && row[i + 1] == STANDS))) {
				row[i] = NEAR;
			}
		}
	}
}

/* Of the cells with something in them, in places known to be the page's if any
 * are, nearly all are as they were: the page did not move, though something in
 * it did. What is blank says nothing. */
static bool at_rest(const struct stitch *stitch) {
	size_t count = (size_t)stitch->height * (size_t)stitch->cells;
	size_t all[2] = {0}, same[2] = {0};
	for (size_t at = 0; at < count; at++) {
		uint32_t was = stitch->last.cells[at], now = stitch->next.cells[at];
		if ((was & now & PLAIN) == 0) {
			bool page = stitch->trust[at] > 0;
			all[page]++;
			same[page] += was == now;
		}
	}
	bool known = all[1] > 50;
	size_t of = known ? all[1] : all[0] + all[1], still = known ? same[1] : same[0] + same[1];
	return still * 10 >= of * 9;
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

/* The colour that most of a column of cells has where it is of one, in the first
 * picture: what a bar at the side has behind it. */
static uint32_t behind(const struct stitch *stitch, int i, int count) {
	uint32_t found = 0xff000000;
	int lead = 0;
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

/*
 * Decides on the rows before `end`. What stands still is on the page once: in
 * the first picture, but for what is at its foot, and in the last one, whose
 * rows have no second sample.
 */
static void rows_settle(struct stitch *stitch, int end) {
	const int cells = stitch->cells, height = stitch->height;
	int row = stitch->settled;
	if (row >= end) {
		return;
	}
	ranks_make(stitch);
	for (; row < end; row++) {
		int other = stitch->second_at[row % stitch->second_rows];
		int place = row - offset_of(stitch, row);
		bool first = row < height;
		if (other < 0 || (first && place < height * 3 / 4)) {
			continue;
		}
		const uint8_t *mine = stitch->ranks + (size_t)place * (size_t)cells;
		const uint8_t *others = stitch->ranks + (size_t)other * (size_t)cells;
		uint32_t *out = stitch->page + (size_t)row * (size_t)stitch->width;
		const uint32_t *in = stitch->second + (size_t)(row % stitch->second_rows) *
			(size_t)stitch->width;
		for (int i = 0; i < cells; i++) {
			int count = stitch->width - i * cell < cell ? stitch->width - i * cell : cell;
			if (others[i] < mine[i]) {
				memcpy(out + i * cell, in + i * cell, (size_t)count * sizeof(*out));
			} else if (mine[i] == STANDS && !first) {
				/* Nothing was ever seen under it. */
				uint32_t color = behind(stitch, i, count);
				for (int x = 0; x < count; x++) {
					out[i * cell + x] = color;
				}
			}
		}
	}
	stitch->settled = end;
}

static void lay(struct stitch *stitch, const uint32_t *pixels, int moved) {
	const int height = stitch->height;
	const size_t width = (size_t)stitch->width, row_size = width * sizeof(*pixels);
	int offset = stitch->offset + moved;
	/* Those that make place for the new ones have to be decided on. */
	rows_settle(stitch, stitch->rows + moved - stitch->second_rows);
	for (int y = 0; y + moved < height; y++) {
		int row = offset + y;
		int *at = &stitch->second_at[row % stitch->second_rows];
		int place = row - offset_of(stitch, row);
		/* From a place well away from the first: a button is as high as the
		 * page may have moved. */
		if (*at < 0 || place - *at < height / 5) {
			memcpy(stitch->second + (size_t)(row % stitch->second_rows) * width,
				pixels + (size_t)y * width, row_size);
			*at = y;
		}
	}
	memcpy(stitch->page + (size_t)stitch->rows * width, pixels + (size_t)(height - moved) * width,
		(size_t)moved * row_size);
	for (int row = stitch->rows; row < stitch->rows + moved; row++) {
		stitch->second_at[row % stitch->second_rows] = -1;
	}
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
		for (int row = 0; row < stitch->second_rows; row++) {
			stitch->second_at[row] = -1;
		}
		return laid_note(stitch, 0, 0) ? STITCH_MOVED : STITCH_LOST;
	}
	if (sight_changed(&stitch->last, &stitch->next, stitch->width, stitch->height) == 0) {
		return STITCH_SAME;
	}
	bool rests = at_rest(stitch);
	int went = distance(stitch, expected, !rests);
	if (went == 0) {
		return rests ? STITCH_SAME : STITCH_LOST;
	}
	if (stitch->rows + went > stitch->rows_most ||
			!laid_note(stitch, stitch->rows, stitch->offset + went)) {
		return STITCH_FULL;
	}
	trust_learn(stitch, went);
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

int stitch_finish(struct stitch *stitch, int *width, int *height) {
	rows_settle(stitch, stitch->rows);
	*width = stitch->width;
	for (int i = 0; i < bar_cells && i < stitch->cells - 1; i++) {
		if (stitch->steps > 0 && stitch->bar[i] * 2 > stitch->steps) {
			*width = (stitch->cells - 1 - i) * cell;
		} else if (i > 0) {
			break; /* what moves further in is no scrollbar */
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

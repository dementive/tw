#define _GNU_SOURCE
#include <ctype.h>
#include <string.h>
#include <stdbool.h>

#include "fuzzy.h"

enum {
	text_max = 400,
	pattern_max = 64,
};

static int lower(int c) {
	return tolower((unsigned char)c);
}

static int separator(char c) {
	return c == '/' || c == ' ' || c == '-' || c == '_' || c == '.' || c == ':';
}

int fuzzy_matches(const char *pattern, const char *text) {
	const char *at = text;
	for (; *pattern != '\0'; pattern++) {
		while (*at != '\0' && lower(*at) != lower(*pattern)) {
			at++;
		}
		if (*at == '\0') {
			return 0;
		}
		at++;
	}
	return 1;
}

/* The bonus of a match at text[j]: where a person means a match to be. */
static int base(const char *text, int j) {
	int score = 10;
	if (j == 0) {
		score += 16;
	} else if (separator(text[j - 1])) {
		score += 9;
	} else if (islower((unsigned char)text[j - 1]) && isupper((unsigned char)text[j])) {
		score += 5;
	}
	return score;
}

int fuzzy_score(const char *pattern, const char *text) {
	int m = (int)strnlen(pattern, pattern_max + 1), n = (int)strnlen(text, text_max);
	if (m == 0) {
		return 0;
	}
	if (m > pattern_max || m > n) {
		return FUZZY_NO_MATCH;
	}
	int best = FUZZY_NO_MATCH;
	if (m == 1) {
		for (int j = 0; j < n; j++) {
			if (lower(text[j]) == lower(pattern[0])) {
				int score = base(text, j) - (j < 6 ? j : 6);
				if (score > best) {
					best = score;
				}
			}
		}
		return best == FUZZY_NO_MATCH ? best : best - (n - 1) / 4;
	}
	/* match[j]: the best score with the pattern so far ending at text[j];
	 * gap[j]: the best of those up to j, less a point for each place since. */
	int matches[2][text_max], gaps[2][text_max];
	for (int i = 0; i < m; i++) {
		int *match = matches[i % 2], *gap = gaps[i % 2];
		int *previous_match = matches[1 - i % 2], *previous_gap = gaps[1 - i % 2];
		bool any = false;
		for (int j = i; j <= n - m + i; j++) {
			int here = FUZZY_NO_MATCH;
			if (lower(text[j]) == lower(pattern[i])) {
				int via;
				if (i == 0) {
					via = -(j < 6 ? j : 6); /* starting late costs a little */
				} else {
					via = previous_match[j - 1] > FUZZY_NO_MATCH ? previous_match[j - 1] + 6 : FUZZY_NO_MATCH;
					if (previous_gap[j - 1] > FUZZY_NO_MATCH && previous_gap[j - 1] - 2 > via) {
						via = previous_gap[j - 1] - 2;
					}
				}
				if (via > FUZZY_NO_MATCH) {
					here = via + base(text, j);
					any = true;
				}
			}
			if (i == m - 1) {
				if (here > best) {
					best = here;
				}
				continue;
			}
			match[j] = here;
			int carried = j > i && gap[j - 1] > FUZZY_NO_MATCH ? gap[j - 1] - 1 : FUZZY_NO_MATCH;
			gap[j] = here > carried ? here : carried;
		}
		if (!any) {
			return FUZZY_NO_MATCH;
		}
	}
	/* A whole name matched is better than a part of a longer one. */
	return best == FUZZY_NO_MATCH ? FUZZY_NO_MATCH : best - (n - m) / 4;
}

#include <ctype.h>
#include <string.h>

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
	int m = (int)strlen(pattern), n = (int)strlen(text);
	if (m == 0) {
		return 0;
	}
	if (m > pattern_max || !fuzzy_matches(pattern, text)) {
		return FUZZY_NO_MATCH;
	}
	if (n > text_max) {
		n = text_max;
	}
	/* match[j]: the best score with the pattern so far ending at text[j];
	 * gap[j]: the best of those up to j, less a point for each place since. */
	int previous_match[text_max], previous_gap[text_max], match[text_max], gap[text_max];
	for (int i = 0; i < m; i++) {
		for (int j = 0; j < n; j++) {
			int here = FUZZY_NO_MATCH;
			if (lower(text[j]) == lower(pattern[i])) {
				int via;
				if (i == 0) {
					via = -(j < 6 ? j : 6); /* starting late costs a little */
				} else if (j == 0) {
					via = FUZZY_NO_MATCH;
				} else {
					via = previous_match[j - 1] > FUZZY_NO_MATCH ? previous_match[j - 1] + 6 : FUZZY_NO_MATCH;
					if (previous_gap[j - 1] > FUZZY_NO_MATCH && previous_gap[j - 1] - 2 > via) {
						via = previous_gap[j - 1] - 2;
					}
				}
				if (via > FUZZY_NO_MATCH) {
					here = via + base(text, j);
				}
			}
			match[j] = here;
			int carried = j > 0 && gap[j - 1] > FUZZY_NO_MATCH ? gap[j - 1] - 1 : FUZZY_NO_MATCH;
			gap[j] = here > carried ? here : carried;
		}
		memcpy(previous_match, match, (size_t)n * sizeof(int));
		memcpy(previous_gap, gap, (size_t)n * sizeof(int));
	}
	int best = FUZZY_NO_MATCH;
	for (int j = 0; j < n; j++) {
		if (previous_match[j] > best) {
			best = previous_match[j];
		}
	}
	/* A whole name matched is better than a part of a longer one. */
	return best == FUZZY_NO_MATCH ? FUZZY_NO_MATCH : best - (n - m) / 4;
}

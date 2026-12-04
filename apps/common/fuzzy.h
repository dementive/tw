/*
 * Fuzzy matching, as a launcher or a code editor does it: the characters of
 * the pattern must come in the text in that order, not next to one another,
 * and the better the match the higher the score: at the start, after a
 * separator or a capital, in a run. Case does not matter.
 */
#ifndef TW_FUZZY_H
#define TW_FUZZY_H

#define FUZZY_NO_MATCH (-1000000)

/* How well `pattern` matches `text`: higher is better; FUZZY_NO_MATCH if its
 * characters are not all there in order. An empty pattern matches anything
 * at score 0. Text longer than 400 bytes is looked at to there. */
int fuzzy_score(const char *pattern, const char *text);
/* Only whether it matches: fast, for a long list. */
int fuzzy_matches(const char *pattern, const char *text);

#endif

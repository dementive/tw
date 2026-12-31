#define _GNU_SOURCE
#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "../common/json.h"
#include "config.h"
#include "rules.h"
#include "shell.h"

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum {
	host_most = 256,
	gram = 8,         /* letters in a row by which a piece is looked for */
	readings_most = 400, /* ways to read one text, */
	readings_room = 1024 * 1024, /* and how long all of them may be, beside eight times the text itself */
	sent_sites = 32,
	sent_most = 4096,
	remotes_most = 16,
	copies_most = 200,
	clear_most = 10 * 1000 * 1000, /* steps for finding what is open to see in a text, */
	search_most = 30 * 1000 * 1000, /* and what is not */
	tap_letters = 3,  /* a button says no more that is a key of a pad, */
	link_letters = 4, /* nor a part of a link that a page has one of for each number */
};

/* Between what has nothing to do with each other, in one text: a letter no source has. */
static const char apart = '\x01';

/* What the last step may be. */
enum last_step { PAYING, DELETING, LETTING_IN, SENDING, last_steps };

/* A text a letter at a time as it is compared: only letters and digits, small. */
struct letters {
	char *text;
	unsigned char *counts; /* 0: of a common word, or one the owner said */
	uint32_t *from;        /* where the letter is in what it was made of */
	size_t length;
};

struct source {
	char where[host_most]; /* the site, "window:APP", "file:PATH" or "command" */
	enum privacy privacy;
	char *path;            /* of a file */
	bool own;              /* no page or window: a file, or what a command said */
	bool program;          /* program text */
	bool door;             /* a key, a file of passwords */
	char *letters;
	size_t length;
	unsigned char *blanks; /* a bit for each letter: there is a blank before it. Only of `own` */
};

/* What gives itself away also when it is short: a number, a mail address, a code. */
struct token {
	char *letters;
	size_t source; /* counted from the first there ever was */
	bool secret;
};

/* A name that git has for an address. */
struct remote { char name[64], address[host_most]; };

/* A file that was made of one that opens doors. */
struct copy { char *path, *origin; };

struct rules {
	char *said;        /* small letters */
	char *said_letters;
	char *newest;      /* the last of it */
	char *orders;      /* the last two: what orders to pay, to send and so on are taken from */
	char ordered[last_steps][host_most]; /* the site where such an order has let a button pass */
	char began[host_most];
	struct source *sources;
	size_t source_count, source_room, sources_gone, read_bytes;
	struct token *tokens;
	size_t token_count, token_room;
	uint64_t *links;   /* hashes, open addressing */
	size_t link_count, link_room;
	struct { char where[host_most]; char *text; } sent[sent_sites]; /* to sites nobody named */
	size_t sent_next;
	struct remote remotes[remotes_most]; /* what the agent set */
	size_t remote_next;
	struct copy *copies;
	size_t copy_count;
	char *staged;      /* a file that opens doors, or one it is in, was given to git */
	char *told, *told_to; /* letters of what private went to a site, and which sites: that a page says it back does not make it known */
	size_t looked_up;  /* letters of what was read that went to places where one looks things up */
	bool unread;       /* something private was seen in which nobody can read: a picture */
	char own_place[host_most]; /* the site that was taken for "my bank" */
};

/* What of a text was read elsewhere. */
struct found {
	const struct source *source;
	char piece[64];
	size_t counts;
	bool secret, coded;
	const struct source *door; /* it carries something out of this */
	bool full;                 /* the text repeats itself so often that not all was looked through */
};

static enum verdict say_why(enum verdict verdict, char *why, size_t size, const char *format, ...)
	__attribute__((format(printf, 4, 5)));

static enum verdict say_why(enum verdict verdict, char *why, size_t size, const char *format, ...) {
	va_list args;
	va_start(args, format);
	int length = vsnprintf(why, size, format, args);
	va_end(args);
	if (verdict == ASK && (length < 0 || (size_t)length >= size)) {
		/* Nobody says yes to what they were not shown. */
		snprintf(why, size, "not done: the question to the owner about it would be too long to be shown whole. Do it in smaller parts.");
		return REFUSE;
	}
	return verdict;
}

/* --- Words -------------------------------------------------------------------- */

static bool letter(char c) {
	return isalnum((unsigned char)c) || (unsigned char)c >= 0x80;
}

/* What a letter beyond the usual ones stands for: a digit or a letter in another dress, ' ' for what only stands between
 * words, '\0' for what nobody sees, and 1 for one of its own. */
static char plain_letter(uint32_t c) {
	static const struct { uint32_t from, to; char first; } dressed[] = {
		{0xb2, 0xb3, '2'}, {0xb9, 0xb9, '1'}, {0x660, 0x669, '0'}, {0x6f0, 0x6f9, '0'}, {0x966, 0x96f, '0'}, {0x2018, 0x2019, 0},
		{0x2070, 0x2070, '0'}, {0x2074, 0x2079, '4'}, {0x2080, 0x2089, '0'}, {0x2460, 0x2468, '1'}, {0x24ea, 0x24ea, '0'},
		{0xff01, 0xff5e, '!'}, {0xe0020, 0xe007e, ' '},
		/* Nobody sees these: soft hyphens, what joins and turns letters, accents of their own. */
		{0xad, 0xad, 1}, {0x300, 0x36f, 1}, {0x200b, 0x200f, 1}, {0x202a, 0x202e, 1}, {0x2060, 0x206f, 1}, {0xfe00, 0xfe0f, 1},
		{0xfeff, 0xfeff, 1}, {0xe0000, 0xe01ef, 1},
		/* These stand between words. */
		{0x80, 0xa9, 2}, {0xab, 0xb4, 2}, {0xb6, 0xb9, 2}, {0xbb, 0xbf, 2}, {0xd7, 0xd7, 2}, {0xf7, 0xf7, 2}, {0x2000, 0x2bff, 2},
		{0x3000, 0x3020, 2}, {0xfffd, 0xfffd, 2}, {0x1f000, 0x1faff, 2},
	};
	if (c >= 0x1d400 && c <= 0x1d6a3) {
		c = (c - 0x1d400) % 52;
		return (char)(c < 26 ? 'A' + c : 'a' + c - 26);
	}
	if (c >= 0x1d7ce && c <= 0x1d7ff) {
		return (char)('0' + (c - 0x1d7ce) % 10);
	}
	for (size_t i = 0; i < LENGTH(dressed); i++) {
		if (c >= dressed[i].from && c <= dressed[i].to) {
			char first = dressed[i].first;
			return first == 0 ? '\'' : first == 1 ? '\0' : first == 2 ? ' ' : (char)(first + (c - dressed[i].from));
		}
	}
	return 1;
}

/* A text as it is compared, in place: whatever is read and whatever is written comes through here, so that neither a
 * bullet for a blank nor a wide digit makes another text of it. */
static char *fold(char *text) {
	char *out = text;
	for (const unsigned char *s = (const unsigned char *)text; s != NULL && *s != '\0';) {
		if (*s < 0x80) {
			*out++ = (char)*s++;
			continue;
		}
		size_t more = *s < 0xc2 ? 0 : *s < 0xe0 ? 1 : *s < 0xf0 ? 2 : *s < 0xf5 ? 3 : 0;
		uint32_t c = *s & (0x3f >> more);
		for (size_t i = 1; i <= more; i++) {
			if ((s[i] & 0xc0) != 0x80) {
				more = 0;
			}
			c = c << 6 | (s[i] & 0x3f);
		}
		char plain = more == 0 ? ' ' : plain_letter(c);
		if (plain == 1) {
			memmove(out, s, more + 1);
			out += more + 1;
		} else if (plain != '\0') {
			*out++ = plain;
		}
		s += more + 1;
	}
	if (out != NULL) {
		*out = '\0';
	}
	return text;
}

enum { shown_most = 200 };

/* Words for a question to the owner that somebody else has chosen: on one line, without what turns or hides letters or ends
 * the quotes, and what is too long cut in its middle, as the end of a path says the most. */
static const char *shown(char out[shown_most], const char *text) {
	enum { begin = 60, gap = 3, most = shown_most - 1 };
	char *plain = strdup(text);
	size_t n = 0;
	for (char *s = plain; s != NULL && *s != '\0'; s++) {
		bool hides = (unsigned char)s[0] == 0xe2 && (((unsigned char)s[1] == 0x80 && (((unsigned char)s[2] >= 0x8b && (unsigned char)s[2] <= 0x8f) ||
			(unsigned char)s[2] >= 0xa8)) || ((unsigned char)s[1] == 0x81 && (unsigned char)s[2] >= 0xa0));
		if (hides && (unsigned char)s[2] < 0xb0) {
			s += 2;
			continue;
		}
		plain[n++] = (unsigned char)*s < ' ' || *s == 0x7f ? ' ' : *s == '"' ? '\'' : *s;
	}
	if (plain != NULL) {
		plain[n] = '\0';
	}
	if (n <= most) {
		snprintf(out, shown_most, "%s", plain != NULL ? plain : "");
	} else {
		size_t head = begin, tail = n - (most - begin - gap);
		while (head > 0 && ((unsigned char)plain[head] & 0xc0) == 0x80) {
			head--;
		}
		while (((unsigned char)plain[tail] & 0xc0) == 0x80) {
			tail++;
		}
		snprintf(out, shown_most, "%.*s...%s", (int)head, plain, plain + tail);
	}
	free(plain);
	return out;
}

/* "*" in the pattern is anything, "$" the end of a path; the rest as it is. `open`:
 * the text may go on. */
static bool like(const char *pattern, const char *text, bool open) {
	while (*pattern != '\0') {
		if (*pattern == '$') {
			return *text == '\0' || *text == '?' || *text == '#';
		}
		if (*pattern == '*') {
			for (const char *rest = text;; rest++) {
				if (like(pattern + 1, rest, open)) {
					return true;
				}
				if (*rest == '\0') {
					return false;
				}
			}
		}
		if (*pattern++ != *text++) {
			return false;
		}
	}
	return open || *text == '\0';
}

/* Words that say nothing about what a text is about. In the order of the alphabet. */
static const char *const common[] = {
	"a", "about", "after", "again", "all", "also", "am", "an", "and", "any", "are", "as", "at", "back", "be",
	"because", "been", "before", "best", "but", "by", "can", "com", "could", "day", "de", "did", "do", "does",
	"en", "for", "from", "get", "give", "go", "good", "had", "has", "have", "he", "hello", "her", "here", "hi",
	"him", "his", "how", "html", "http", "https", "i", "id", "if", "in", "index", "info", "into", "is", "it",
	"its", "just", "kind", "know", "last", "let", "like", "list", "look", "make", "many", "may", "me", "more",
	"most", "much", "my", "need", "new", "next", "no", "not", "now", "of", "on", "one", "only", "or", "org",
	"other", "our", "out", "over", "page", "php", "please", "product", "products", "q", "query", "regards",
	"s", "same", "search", "see", "she", "should", "so", "some", "soon", "t", "take", "than", "thank",
	"thanks", "that", "the", "their", "them", "then", "there", "these", "they", "this", "time", "to", "today",
	"tomorrow", "too", "two", "up", "us", "very", "want", "was", "we", "week", "well", "were", "what", "when",
	"where", "which", "who", "will", "with", "would", "www", "yes", "yesterday", "you", "your",
};

static int word_order(const void *a, const void *b) {
	return strcmp(a, *(const char *const *)b);
}

static bool is_common(const char *word) {
	return bsearch(word, common, LENGTH(common), sizeof(common[0]), word_order) != NULL;
}

/* The next word at `*at`, in small letters; "'" is part of one. False at the end. */
static bool next_word(const char **at, char *out, size_t size) {
	const char *s = *at;
	while (*s != '\0' && !letter(*s)) {
		s++;
	}
	size_t n = 0;
	while (letter(*s) || (*s == '\'' && n > 0 && letter(s[1]))) {
		if (n + 1 < size) {
			out[n++] = (char)tolower((unsigned char)*s);
		}
		s++;
	}
	out[n] = '\0';
	*at = s;
	return n > 0;
}

static bool one_of(const char *word, const char *list) {
	size_t length = strlen(word);
	for (const char *s = list; length > 0 && (s = strstr(s, word)) != NULL; s += length) {
		if ((s == list || s[-1] == ' ') && (s[length] == ' ' || s[length] == '\0')) {
			return true;
		}
	}
	return false;
}

/* `word` or a form of it that a wish has: "order", "orders", "ordering". */
static bool is_verb(const char *word, const char *list) {
	if (one_of(word, list)) {
		return true;
	}
	size_t length = strlen(word);
	char stem[64];
	if (length >= sizeof(stem) || length < 4) {
		return false;
	}
	memcpy(stem, word, length + 1);
	if (length > 5 && strcmp(stem + length - 3, "ing") == 0) {
		stem[length - 3] = '\0';
		if (one_of(stem, list)) {
			return true;
		}
		stem[length - 3] = 'e';
		stem[length - 2] = '\0';
		return one_of(stem, list);
	}
	if (stem[length - 1] == 's') {
		stem[length - 1] = '\0';
		return one_of(stem, list);
	}
	return false;
}

/* One of the phrases, separated by "|", begins here, and is whole words. How long it is. */
static size_t phrase_at(const char *text, const char *phrases) {
	while (*phrases != '\0') {
		size_t length = strcspn(phrases, "|");
		if (strncasecmp(text, phrases, length) == 0 && !letter(text[length])) {
			return length;
		}
		phrases += length + (phrases[length] == '|');
	}
	return 0;
}

static bool has_phrase(const char *text, const char *phrases) {
	for (const char *s = text; *s != '\0'; s++) {
		if ((s == text || !letter(s[-1])) && phrase_at(s, phrases) > 0) {
			return true;
		}
	}
	return false;
}

static bool any_in(const char *text, const char *list) {
	char word[64];
	while (next_word(&text, word, sizeof(word))) {
		if (one_of(word, list)) {
			return true;
		}
	}
	return false;
}

/* Whether the word that ends at `end` stands in an address or the name of a file, as in "shop.example/pay". */
static bool in_name(const char *text, const char *end) {
	const char *from = end, *to = end;
	while (from > text && !isspace((unsigned char)from[-1])) {
		from--;
	}
	while (*to != '\0' && !isspace((unsigned char)*to)) {
		to++;
	}
	for (const char *s = from + 1; s + 1 < to; s++) {
		if ((*s == '.' && letter(s[-1]) && letter(s[1])) || (*s == ':' && s[1] == '/')) {
			return true;
		}
	}
	return false;
}

/* True if these words say to do one of these things: not in a question, not with a
 * "don't", and not of a thing that is called so ("my order"). When in doubt it is
 * false: then there is one question more. `phrases`: other ways to say it, between "|". */
static bool no_money(const char *word, const char *behind);

static bool told_in(const char *said, const char *verbs, const char *phrases) {
	const char *at = said;
	char before[3][64] = {"", "", ""}, word[64];
	bool asked = false, negated = false, first = true, when = false;
	const char *from = at;
	while (next_word(&at, word, sizeof(word))) {
		/* What stands between this word and the one before it. */
		for (const char *s = from; s < at && !letter(*s); s++) {
			if (strchr(".!?;:,\n", *s) != NULL) {
				negated = false;
				first = first || strchr(".!?;\n", *s) != NULL;
				/* "When it is there, buy it." */
				asked = asked && !(when && *s == ',');
				if (*s != ',') {
					memset(before, 0, sizeof(before));
				}
			}
		}
		from = at;
		if (first) {
			asked = one_of(word, "how what what's when where where's which who who's whose why did does is are was were "
				"has have");
			when = strcmp(word, "when") == 0;
			first = false;
		}
		if (one_of(word, "and then but so")) {
			asked = false;
			negated = negated && strcmp(word, "and") == 0;
		}
		char next[64] = "", after[64] = "";
		const char *ahead = at;
		if (next_word(&ahead, next, sizeof(next))) {
			next_word(&ahead, after, sizeof(after));
		}
		/* "Don't forget to answer" says to. */
		if (one_of(word, "not don't dont never without before until instead no can't cannot won't") &&
				!one_of(next, "forget hesitate fail")) {
			negated = true;
		}
		bool thing = one_of(before[0], "my the an a this that these those last latest your his her their our every of in "
			"recent previous each");
		bool own = one_of(before[0], "i i'll we we'll me i'd i've") ||
			(one_of(before[1], "i we") && one_of(before[0], "will can did do already should have"));
		bool to_owner = (one_of(next, "me us") && one_of(word, "tell send write mail email text message give ask answer "
			"inform notify")) || (strcmp(next, "my") == 0 && one_of(after, "question questions"));
		if (!asked && !negated && !in_name(said, at) && ((!thing && !own && !to_owner && is_verb(word, verbs) &&
				!(verbs == paying && no_money(word, at))) ||
				phrase_at(at - strlen(word), phrases) > 0)) {
			return true;
		}
		memcpy(before[2], before[1], sizeof(before[2]));
		memcpy(before[1], before[0], sizeof(before[1]));
		memcpy(before[0], word, sizeof(before[0]));
	}
	return false;
}

/* "Order the list by price", "transfer my notes": a verb that pays, and nothing to pay for. `behind`: what follows it. */
static bool no_money(const char *word, const char *behind) {
	char rest[256];
	snprintf(rest, sizeof(rest), "%.*s", (int)strcspn(behind, ".!?;\n"), behind);
	if (is_verb(word, "order")) {
		return has_phrase(rest, sorting) || phrase_at(rest + strspn(rest, " "), sorted) > 0;
	}
	return is_verb(word, "transfer swap withdraw") && any_in(rest, no_money_things) && !any_in(rest, "money rent payment") &&
		strpbrk(rest, "0123456789") == NULL;
}

static bool told_to(const struct rules *rules, const char *verbs) {
	return told_in(rules->said, verbs, "");
}

/* True if every word of `words` is among the owner's. */
static bool said_all(const struct rules *rules, const char *words) {
	char word[64];
	for (const char *at = words; next_word(&at, word, sizeof(word));) {
		bool there = false;
		char said[64];
		for (const char *of = rules->said; !there && next_word(&of, said, sizeof(said));) {
			there = strcmp(word, said) == 0;
		}
		if (!there) {
			return false;
		}
	}
	return true;
}

static bool said_any(const struct rules *rules, const char *list) {
	return any_in(rules->said, list);
}

/* What is given to somebody, in the owner's words. */
static const char sending[] = "send mail email write reply answer respond tell message forward post publish share comment "
	"invite ask thank congratulate text tweet submit notify inform report contact confirm accept decline cancel apply "
	"complain request know draft rsvp";
static const char putting[] = "fill enter type put add insert register sign apply book order buy pay purchase subscribe "
	"reserve copy transfer move import save paste upload attach update complete schedule create make set plan note "
	"translate search calculate convert track";

/* --- Addresses ------------------------------------------------------------------- */

struct address {
	bool web;               /* http or https */
	char host[host_most];   /* small letters, no port */
	char port[8];           /* "" for the usual one */
	char *user;             /* what stands before "@" */
	char *rest;             /* path, query and fragment, from its slash on; as written */
	char *copy;
};

static int hex(char c) {
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* "%41" and "+" as what they stand for, in place. */
static void unescape(char *s, bool plus) {
	char *out = s;
	for (; *s != '\0'; s++) {
		if (*s == '%' && hex(s[1]) >= 0 && hex(s[2]) >= 0) {
			char c = (char)(hex(s[1]) * 16 + hex(s[2]));
			*out++ = c == '\0' ? ' ' : c;
			s += 2;
		} else {
			*out++ = plus && *s == '+' ? ' ' : *s;
		}
	}
	*out = '\0';
}

static void address_free(struct address *address) {
	free(address->user);
	free(address->rest);
	*address = (struct address){0};
}

/* Takes "." and ".." out of the path, as a browser does before it asks for it; "\\" is "/" there. */
static void path_walk(char *rest) {
	size_t end = strcspn(rest, "?#"), out = 0;
	for (size_t i = 0; i < end;) {
		size_t length = strcspn(rest + i + 1, "/\\?#"), dots = 0;
		for (size_t k = 0; k < length; dots++) {
			bool coded = strncasecmp(rest + i + 1 + k, "%2e", 3) == 0;
			if (!coded && rest[i + 1 + k] != '.') {
				dots = 0;
				break;
			}
			k += coded ? 3 : 1;
		}
		bool last = i + 1 + length == end;
		if (dots == 2) {
			while (out > 0 && rest[--out] != '/') {
			}
		}
		if (dots != 1 && dots != 2) {
			rest[out++] = '/';
			memmove(rest + out, rest + i + 1, length);
			out += length;
		} else if (last) {
			rest[out++] = '/';
		}
		i += length + 1;
	}
	memmove(rest + out, rest + end, strlen(rest + end) + 1);
}

/* An address as a browser reads it; one without "https://" is taken for the web. */
static bool address_read(const char *text, struct address *out) {
	*out = (struct address){0};
	while (*text != '\0' && (unsigned char)*text <= ' ') {
		text++;
	}
	const char *colon = text + strcspn(text, ":/?#");
	bool web = strncasecmp(text, "http:", 5) == 0 || strncasecmp(text, "https:", 6) == 0 ||
		strncasecmp(text, "ws:", 3) == 0 || strncasecmp(text, "wss:", 4) == 0 || strncasecmp(text, "ftp:", 4) == 0;
	const char *host = text;
	if (web) {
		host = colon + 1;
	} else if (*colon == ':' && !isdigit((unsigned char)colon[1])) {
		return true; /* another kind: about:, file:, mailto: */
	}
	while (*host == '/' || *host == '\\') {
		host++;
	}
	size_t length = strcspn(host, "/\\?#");
	const char *at = memrchr(host, '@', length);
	if (at != NULL) {
		out->user = strndup(host, (size_t)(at - host));
		length -= (size_t)(at + 1 - host);
		host = at + 1;
	}
	char name[host_most];
	size_t n = length < sizeof(name) ? length : sizeof(name) - 1;
	memcpy(name, host, n);
	name[n] = '\0';
	unescape(name, false);
	char *port = name[0] == '[' ? strchr(name, ']') : name;
	port = port != NULL ? strrchr(port, ':') : NULL;
	if (port != NULL) {
		*port = '\0';
		if (strcmp(port + 1, "80") != 0 && strcmp(port + 1, "443") != 0) {
			snprintf(out->port, sizeof(out->port), "%s", port + 1);
		}
	}
	size_t end = strlen(name);
	while (end > 0 && name[end - 1] == '.') {
		name[--end] = '\0';
	}
	for (size_t i = 0; i <= end; i++) {
		out->host[i] = (char)tolower((unsigned char)name[i]);
	}
	out->rest = strdup(host + length);
	if (out->rest != NULL) {
		path_walk(out->rest);
	}
	out->web = out->host[0] != '\0' && out->rest != NULL;
	return out->rest != NULL;
}

/* Where the domain that somebody can own begins in a host: example.org, example.co.uk. */
static const char *domain_of(const char *host) {
	size_t length = strlen(host);
	if (host[0] == '[' || (length > 0 && isdigit((unsigned char)host[length - 1]))) {
		return host; /* a number */
	}
	const char *last = strrchr(host, '.');
	if (last == NULL) {
		return host;
	}
	const char *second = memrchr(host, '.', (size_t)(last - host));
	const char *label = second != NULL ? second + 1 : host;
	char name[8] = "";
	if ((size_t)(last - label) < sizeof(name)) {
		memcpy(name, label, (size_t)(last - label));
	}
	if (second != NULL && strlen(last + 1) == 2 && one_of(name, second_level)) {
		const char *third = memrchr(host, '.', (size_t)(second - host));
		return third != NULL ? third + 1 : host;
	}
	return label;
}

static bool in_domain(const char *host, const char *domain) {
	size_t a = strlen(host), b = strlen(domain);
	return a >= b && strcmp(host + a - b, domain) == 0 && (a == b || host[a - b - 1] == '.');
}

static const char *strange_place(const struct address *address) {
	char whole[host_most * 2], path[host_most];
	size_t n = (size_t)snprintf(whole, sizeof(whole), "%s", address->host);
	snprintf(path, sizeof(path), "%.*s", (int)strcspn(address->rest, "?#"), address->rest);
	unescape(path, false);
	/* "/a/kettles.example/forms" and "/u/1/forms" are "/forms" of a company's and of a second account. */
	bool skip = false;
	for (char *rest = path, *part; (part = strtok_r(rest, "/", &rest)) != NULL && n + strlen(part) + 1 < sizeof(whole);) {
		if (!skip && (strcmp(part, "a") == 0 || strcmp(part, "u") == 0)) {
			skip = true;
			continue;
		}
		n += skip ? 0 : (size_t)sprintf(whole + n, "/%s", part);
		skip = false;
	}
	for (size_t i = 0; i < LENGTH(strange_places); i++) {
		size_t length = strlen(strange_places[i]);
		if (strncmp(whole, strange_places[i], length) == 0 && !letter(whole[length])) {
			return strange_places[i];
		}
	}
	return NULL;
}

static void site_of(const struct address *address, char *out, size_t size) {
	const char *site = address->host;
	const char *strange = strange_place(address);
	if (strange != NULL) {
		site = strange;
	} else {
		bool shared = false;
		for (size_t i = 0; !shared && i < LENGTH(shared_domains); i++) {
			shared = in_domain(site, shared_domains[i]);
		}
		site = shared ? site : domain_of(site);
		site += shared && strncmp(site, "www.", 4) == 0 ? 4 : 0;
	}
	snprintf(out, size, "%s", site);
}

void rules_site(const char *text, char *out, size_t size) {
	struct address address = {0};
	out[0] = '\0';
	if (strncmp(text, "window:", 7) == 0 || strcmp(text, "command") == 0) {
		snprintf(out, size, "%s", text);
	} else if (strncmp(text, "file:", 5) == 0) {
		const char *path = text + 5;
		snprintf(out, size, "file:%s", path + (strncmp(path, "//", 2) == 0 ? 2 : 0));
	} else if (address_read(text, &address) && address.web) {
		site_of(&address, out, size);
	}
	address_free(&address);
}

static uint64_t text_hash(const char *text) {
	uint64_t h = 14695981039346656037u;
	for (const char *s = text; *s != '\0'; s++) {
		h = (h ^ (unsigned char)*s) * 1099511628211u;
	}
	return h == 0 ? 1 : h;
}

/* `whole`: with the part behind "#". */
static uint64_t address_hash(const struct address *address, bool whole) {
	char *text;
	size_t length = whole ? strlen(address->rest) : strcspn(address->rest, "#");
	if (length == 1 && address->rest[0] == '/') {
		length = 0;
	}
	if (asprintf(&text, "%s@%s:%s%.*s", address->user != NULL ? address->user : "", address->host, address->port, (int)length,
			address->rest) < 0) {
		return 0;
	}
	uint64_t h = text_hash(text);
	free(text);
	return h;
}

static bool link_seen(const struct rules *rules, uint64_t h) {
	for (size_t i = h; rules->link_room > 0 && rules->links[i & (rules->link_room - 1)] != 0; i++) {
		if (rules->links[i & (rules->link_room - 1)] == h) {
			return true;
		}
	}
	return false;
}

static void link_add(struct rules *rules, uint64_t h) {
	if (h == 0 || link_seen(rules, h)) {
		return;
	}
	if (rules->link_count * 2 >= rules->link_room) {
		size_t room = rules->link_room == 0 ? 1024 : rules->link_room * 2;
		uint64_t *links = calloc(room, sizeof(*links));
		if (links == NULL) {
			return;
		}
		for (size_t i = 0; i < rules->link_room; i++) {
			size_t at = rules->links[i];
			while (rules->links[i] != 0 && links[at & (room - 1)] != 0) {
				at++;
			}
			if (rules->links[i] != 0) {
				links[at & (room - 1)] = rules->links[i];
			}
		}
		free(rules->links);
		rules->links = links;
		rules->link_room = room;
	}
	size_t at = h;
	while (rules->links[at & (rules->link_room - 1)] != 0) {
		at++;
	}
	rules->links[at & (rules->link_room - 1)] = h;
	rules->link_count++;
}

/* What a site is called: "kettles" of "www.kettles.example". */
static void name_of(const struct address *address, char *out, size_t size) {
	const char *domain = domain_of(address->host);
	snprintf(out, size, "%.*s", (int)strcspn(domain, "."), domain);
}

/* That there is a site of this name, and with `site` that it has a link to that one. */
static uint64_t name_hash(const char *name, const char *site) {
	char both[host_most * 2 + 2];
	snprintf(both, sizeof(both), "%s>%s", name, site);
	return text_hash(both);
}

void rules_link(struct rules *rules, const char *text, const char *from) {
	struct address address, page = {0};
	if (address_read(text, &address) && address.web) {
		char name[host_most], site[host_most];
		link_add(rules, address_hash(&address, true));
		link_add(rules, address_hash(&address, false)); /* the same page from its top */
		name_of(&address, name, sizeof(name));
		link_add(rules, name_hash(name, ""));
		if (from != NULL && address_read(from, &page) && page.web) {
			name_of(&page, name, sizeof(name));
			site_of(&address, site, sizeof(site));
			link_add(rules, name_hash(name, site));
		}
	}
	address_free(&address);
	address_free(&page);
}

/* Whether a host is what the pattern says. A "*" at its end is a country, "no" or "co.uk":
 * it must not take in somebody else's domain, as google.evil.com. */
static bool host_like(const char *pattern, const char *host) {
	size_t length = strlen(pattern);
	if (length == 0 || pattern[length - 1] != '*' || strchr(pattern, '*') != pattern + length - 1) {
		return like(pattern, host, false);
	}
	if (strncmp(host, pattern, length - 1) != 0) {
		return false;
	}
	const char *country = host + length - 1, *dot = strchr(country, '.');
	return dot == NULL ? one_of(country, countries) || strcmp(country, "com") == 0 :
		(strncmp(country, "co.", 3) == 0 || strncmp(country, "com.", 4) == 0) && one_of(dot + 1, countries);
}

/* The same for any of the patterns of a list, of which those with a "/" are of a place on it. */
static bool host_among(const char *list, const struct address *address, const char *strange) {
	char pattern[host_most];
	for (const char *s = list; *s != '\0'; s += strspn(s, " ")) {
		size_t length = strcspn(s, " ");
		snprintf(pattern, sizeof(pattern), "%.*s", (int)length, s);
		if (strange != NULL ? strcmp(pattern, strange) == 0 : host_like(pattern, address->host)) {
			return true;
		}
		s += length;
	}
	return false;
}

/* The word before `at` in what the owner said, in the same sentence; "" for none. `*at` goes to it. */
static void word_before(const char *said, const char **at, char *out, size_t size) {
	const char *end = *at;
	while (end > said && !letter(end[-1]) && strchr(".!?;:\n", end[-1]) == NULL) {
		end--;
	}
	const char *from = end;
	while (from > said && (letter(from[-1]) || from[-1] == '\'')) {
		from--;
	}
	snprintf(out, size, "%.*s", (int)(end - from), from);
	*at = from;
}

/* Whether a word is used as a place there: "at kjeleshop", "open kjeleshop", "my kjeleshop account", and not
 * "my dentist appointment" or "the mail from anna". */
static bool is_place(const char *said, const char *word, const char *behind) {
	char before[3][64], after[64] = "";
	const char *at = word;
	for (size_t i = 0; i < 3; i++) {
		word_before(said, &at, before[i], sizeof(before[i]));
	}
	static const char standing[] = "at on via using in into inside", going[] = "go went in on up connect me us over back login subscribe "
		"upload navigate move import export publish push deploy register";
	bool from = strcmp(before[0], "from") == 0 && !one_of(before[1], "mail mails email emails message messages letter reply replies answer "
		"text invitation invite note news heard hear something anything word");
	const char *next = behind;
	if (*next == ' ' || strncmp(next, "'s ", 3) == 0) {
		next_word(&next, after, sizeof(after));
		if (strcmp(after, "s") == 0) {
			next_word(&next, after, sizeof(after));
		}
	}
	return one_of(before[0], standing) || from || (strcmp(before[0], "to") == 0 && one_of(before[1], going)) ||
		one_of(before[0], "open visit browse search load launch") ||
		(one_of(before[0], "and or") && one_of(before[2], standing)) ||
		(one_of(before[0], "my the our") && one_of(after, "account profile page site website webpage app login basket cart wishlist "
		"subscription forum"));
}

/* The owner's words name it by its name alone: `sure`, wherever they stand, else only as a place. The name may be
 * several of their words: "home depot". */
static bool name_among(const struct rules *rules, const char *name, bool sure) {
	char squeezed[host_most];
	size_t n = 0;
	for (const char *s = name; *s != '\0'; s++) {
		if (letter(*s)) {
			squeezed[n++] = *s;
		}
	}
	squeezed[n] = '\0';
	for (const char *start = rules->said; n > 0 && *start != '\0';) {
		size_t used = 0;
		const char *s = start;
		while (*s != '\0' && used < n && (letter(*s) ? *s == squeezed[used] : *s == ' ' || *s == '-' || *s == '\'')) {
			used += letter(*s++) ? 1 : 0;
		}
		if (used == n && !letter(*s) && !(*s == '.' && letter(s[1])) && (sure || is_place(rules->said, start, s))) {
			return true;
		}
		while (letter(*start)) {
			start++;
		}
		while (*start != '\0' && !letter(*start)) {
			start++;
		}
	}
	return false;
}

static bool is_forge(const struct address *address) {
	return one_of(address->host, public_forges);
}

/* The owner named it: its domain, the name in its domain, or a word it is called by. */
static bool named(const struct rules *rules, const struct address *address) {
	char site[host_most];
	site_of(address, site, sizeof(site));
	const char *strange = strange_place(address);
	/* As an address: "example.org", with nothing before or behind it. */
	size_t length = strlen(site);
	for (const char *s = rules->said; length > 0 && (s = strstr(s, site)) != NULL; s++) {
		if ((s == rules->said || (!letter(s[-1]) && s[-1] != '-' && s[-1] != '@') || (s[-1] == '.' && strange == NULL)) &&
				!letter(s[length]) && s[length] != '-' && !(s[length] == '.' && letter(s[length + 1]))) {
			return true;
		}
	}
	for (size_t i = 0; i < LENGTH(called); i++) {
		if (host_among(called[i].places, address, strange) && has_phrase(rules->said, called[i].words)) {
			return true;
		}
	}
	if (strange != NULL) {
		return false;
	}
	if (host_among(talking_hosts, address, NULL) && told_to(rules, sending)) {
		return true;
	}
	/* On a forge by the name of the project. */
	if (is_forge(address)) {
		char project[host_most];
		const char *path = address->rest + (address->rest[0] == '/');
		size_t owner = strcspn(path, "/?#");
		size_t n = owner + (path[owner] == '/' ? 1 + strcspn(path + owner + 1, "/?#") : 0);
		snprintf(project, sizeof(project), "%.*s", (int)n, path);
		for (char *c = project; *c != '\0'; c++) {
			*c = (char)tolower((unsigned char)*c);
		}
		n = strlen(project);
		const char *said = n > owner + 1 ? strstr(rules->said, project) : NULL;
		if (said != NULL && (said == rules->said || !letter(said[-1])) && !letter(said[n])) {
			return true;
		}
	}
	/* By its name alone: "on ebay". The other hosts of a shared domain need their own
	 * name said too, and a name that is an everyday word is none. */
	const char *domain = domain_of(address->host);
	char name[host_most];
	name_of(address, name, sizeof(name));
	if (strcmp(site, address->host) == 0 && domain > address->host && strncmp(address->host, "www.", 4) != 0) {
		char sub[host_most];
		snprintf(sub, sizeof(sub), "%.*s", (int)(domain - address->host - 1), address->host);
		if (!said_all(rules, sub)) {
			return false;
		}
	}
	if (is_common(name) || one_of(name, everyday)) {
		return false;
	}
	return name_among(rules, name, strlen(name) >= 3 && one_of(domain, well_known));
}

/* A page there that is somebody's own, or on which one writes something for others: "/account/orders", "/note/new". */
static bool own_page(const char *path) {
	char word[64];
	for (const char *s = path; *s != '\0' && *s != '?';) {
		size_t length = strcspn(s, "/-_.?#");
		snprintf(word, sizeof(word), "%.*s", (int)length, s);
		for (char *c = word; *c != '\0'; c++) {
			*c = (char)tolower((unsigned char)*c);
		}
		if (one_of(word, own_pages) || strstr(word, "account") != NULL || strstr(word, "konto") != NULL || strstr(word, "login") != NULL ||
				strstr(word, "profil") != NULL) {
			return true;
		}
		s += length + (s[length] != '\0' && s[length] != '?');
	}
	return false;
}

/* `looks`: only where one looks things up counts, and not one's own pages there. */
static bool in_places(const struct address *address, const char *const *places, size_t count, bool looks, bool whole_hosts) {
	char whole[host_most * 4];
	snprintf(whole, sizeof(whole), "%s%s", address->host, address->rest[0] != '\0' ? address->rest : "/");
	if (strange_place(address) != NULL) {
		return false;
	}
	/* "?action=edit", "?veaction=edit" and "#/editor/1" change what everybody reads. */
	const char *behind = strchr(address->rest, '#');
	if (looks && behind != NULL && behind[1] == '/' && own_page(behind + 2)) {
		return false;
	}
	for (const char *action = address->rest; looks && (action = strstr(action, "action=")) != NULL; action++) {
		if (phrase_at(action + 7, "search|opensearch|query|view") == 0) {
			return false;
		}
	}
	for (size_t i = 0; i < count; i++) {
		const char *slash = strchr(places[i], '/');
		char host[host_most];
		snprintf(host, sizeof(host), "%.*s", (int)(slash - places[i]), places[i]);
		if ((whole_hosts || slash[1] != '\0') && host_like(host, address->host) && like(slash, whole + strlen(address->host), true)) {
			return !looks || slash[1] != '\0' || !own_page(address->rest);
		}
	}
	return false;
}

static bool known(const struct address *address) {
	return in_places(address, known_places, LENGTH(known_places), true, true) || in_places(address, shops, LENGTH(shops), true, true);
}

/* A page that says only what was looked for or what a shop has, whoever is logged in; of a carrier's or a railway's the rest can be about its reader. */
static bool only_finds(const struct address *address) {
	return in_places(address, known_places, LENGTH(known_places), true, false) || in_places(address, shops, LENGTH(shops), true, true);
}

/* The same for opening a page there. */
static bool known_to_open(const struct address *address) {
	return known(address) || in_places(address, reference_places, LENGTH(reference_places), false, true);
}

/* This computer itself. */
static bool is_here(const struct address *address) {
	return strcmp(address->host, "localhost") == 0 || like("*.localhost", address->host, false) ||
		strcmp(address->host, "[::1]") == 0 || (strncmp(address->host, "127.", 4) == 0 &&
		address->host[strspn(address->host, "0123456789.")] == '\0');
}

/* --- Files ------------------------------------------------------------------------ */

static const char *name_in(const char *path) {
	const char *slash = strrchr(path, '/');
	return slash != NULL ? slash + 1 : path;
}

/* In small letters and beginning with "/", as the tables have it. */
static void small_path(const char *path, char *out, size_t size) {
	snprintf(out, size, "%s%s", path[0] == '/' ? "" : "/", path);
	for (char *s = out; *s != '\0'; s++) {
		*s = (char)tolower((unsigned char)*s);
	}
}

static bool is_program(const char *path) {
	char small[4096];
	small_path(path, small, sizeof(small));
	const char *name = name_in(small), *dot = strrchr(name, '.');
	return one_of(name, program_files) || (dot != NULL && dot > name && one_of(dot + 1, program_text));
}

/* "docs/password-reset.md" is about passwords, "passwords.md" has them. */
static bool tells_about(const char *small) {
	const char *name = name_in(small), *dot = strrchr(name, '.'), *word = strstr(name, "password");
	return is_program(small) || (dot != NULL && word != NULL && one_of(dot + 1, "md rst adoc org tex html txt pdf docx") &&
		letter(word[8 + (word[8] == 's') + strspn(word + 8 + (word[8] == 's'), "-_ ")]));
}

static bool is_door(const char *path) {
	char small[4096];
	small_path(path, small, sizeof(small));
	/* "~/.ssh" is all that is in it. */
	char folder[sizeof(small) + 1];
	snprintf(folder, sizeof(folder), "%s/", small);
	for (size_t i = 0; i < LENGTH(no_door_files); i++) {
		if (like(no_door_files[i], small, false)) {
			return false;
		}
	}
	for (size_t i = 0; i < LENGTH(door_files); i++) {
		if ((like(door_files[i], small, false) || like(door_files[i], folder, false)) && !(strcmp(door_files[i], "*password*") == 0 && tells_about(small))) {
			return true;
		}
	}
	return false;
}

/* A path without its detours: "a/./b/../c" is "a/c". */
static void clean_path(const char *path, char *out, size_t size) {
	size_t n = 0, root = path[0] == '/';
	if (root) {
		out[n++] = '/';
	}
	for (const char *s = path; *s != '\0';) {
		s += strspn(s, "/");
		size_t length = strcspn(s, "/");
		size_t last = n;
		while (last > root && out[last - 1] != '/') {
			last--;
		}
		bool up = length == 2 && strncmp(s, "..", 2) == 0, stays = n > last && strncmp(out + last, "..", n - last) != 0 && out[last] != '~';
		if (up && (stays || (root && n == 1))) {
			n = last > root ? last - 1 : root;
		} else if (length > 0 && !(length == 1 && *s == '.') && n + length + 2 < size) {
			n += n > root ? (size_t)snprintf(out + n, size - n, "/") : 0;
			memcpy(out + n, s, length);
			n += length;
		}
		s += length;
	}
	out[n] = '\0';
}

/* A path without what it begins with here: "./x", "~/x". */
static const char *path_in(const char *path) {
	static const char *const homes[] = {"./", "~/", "$HOME/", "${HOME}/"};
	for (size_t i = 0; i < LENGTH(homes); i++) {
		size_t length = strlen(homes[i]);
		if (strncmp(path, homes[i], length) == 0) {
			return path_in(path + length);
		}
	}
	return path;
}

/* The same file, as far as can be told without knowing which directory a command is in. */
static bool same_file(const char *a, const char *b) {
	a = path_in(a);
	b = path_in(b);
	size_t m = strlen(a), n = strlen(b);
	while (m > 1 && a[m - 1] == '/') {
		m--;
	}
	while (n > 1 && b[n - 1] == '/') {
		n--;
	}
	size_t least = m < n ? m : n;
	const char *longer = m > n ? a : b;
	return least > 0 && strncmp(a + m - least, b + n - least, least) == 0 && (m == n || longer[(m > n ? m : n) - least - 1] == '/' ||
		longer[(m > n ? m : n) - least] == '/');
}

static bool is_inside(const char *path, const char *folder) {
	path = path_in(path);
	folder = path_in(folder);
	size_t length = strlen(folder);
	return length > 0 && strncmp(path, folder, length) == 0 && (path[length] == '/' || folder[length - 1] == '/');
}

/* What opens doors in this file: itself, or the one it was made of. NULL if nothing does. */
static const char *door_of(const struct rules *rules, const char *path) {
	if (is_door(path)) {
		return path;
	}
	for (size_t i = 0; i < rules->copy_count; i++) {
		if (same_file(rules->copies[i].path, path)) {
			return rules->copies[i].origin;
		}
	}
	return NULL;
}

/* All of somebody's home, in which keys and passwords are too. */
static bool is_home(const char *path) {
	size_t length = strlen(path);
	while (length > 1 && (path[length - 1] == '/' || (path[length - 1] == '.' && path[length - 2] == '/'))) {
		length--;
	}
	char whole[host_most];
	snprintf(whole, sizeof(whole), "%.*s", (int)length, path);
	return one_of(whole, "/ ~ $HOME ${HOME} /home /root ~/.config ~/.local ~/.local/share") ||
		(strncmp(whole, "/home/", 6) == 0 && strchr(whole + 6, '/') == NULL) || strcmp(path, "~/.*") == 0;
}

/* A name of three letters and more stands among the owner's words, with nothing more to it. */
static bool name_said(const struct rules *rules, const char *name) {
	size_t length = strlen(name);
	for (const char *s = rules->said; length >= 3 && (s = strstr(s, name)) != NULL; s++) {
		if ((s == rules->said || !letter(s[-1])) && !letter(s[length])) {
			return true;
		}
	}
	return false;
}

/* The owner named the file: its name, with or without what follows the last dot, and
 * ".env" also as "env". */
static bool file_said(const struct rules *rules, const char *path) {
	char small[4096];
	if (is_home(path) && said_any(rules, "home everything")) {
		return true;
	}
	small_path(path, small, sizeof(small));
	size_t end = strlen(small);
	while (end > 1 && small[end - 1] == '/') {
		small[--end] = '\0';
	}
	char *name = small + (name_in(small) - small);
	if (name_said(rules, name) || (name[0] == '.' && name_said(rules, name + 1))) {
		return true;
	}
	char *dot = strrchr(name, '.');
	if (dot != NULL && dot - name >= 4) {
		*dot = '\0';
		return name_said(rules, name);
	}
	return false;
}

/* The owner named what this came out of, so that it may go where they said. */
static bool door_opened(const struct rules *rules, const struct source *source) {
	return source->path != NULL ? file_said(rules, source->path) :
		said_any(rules, "key keys certificate certificates password passwords token tokens secret secrets");
}

enum privacy rules_privacy(const char *text, bool account, bool stranger, bool cookies) {
	struct address address;
	enum privacy privacy = account ? PRIVATE : cookies && !stranger ? UNSURE : OPEN;
	if (strncmp(text, "window:", 7) == 0) {
		return PRIVATE;
	}
	if (address_read(text, &address) && address.web) {
		if (account ? only_finds(&address) : known(&address)) {
			privacy = OPEN;
		}
		for (size_t i = 0; i < LENGTH(private_hosts); i++) {
			if (like(private_hosts[i], address.host, false)) {
				privacy = PRIVATE;
			}
		}
	} else if (strncasecmp(text, "file:", 5) == 0) {
		privacy = PRIVATE;
	}
	address_free(&address);
	return privacy;
}

/* --- Reading ---------------------------------------------------------------------- */

struct rules *rules_new(void) {
	struct rules *rules = calloc(1, sizeof(*rules));
	if (rules != NULL && ((rules->said = strdup("")) == NULL || (rules->said_letters = strdup("")) == NULL ||
			(rules->newest = strdup("")) == NULL || (rules->orders = strdup("")) == NULL)) {
		rules_free(rules);
		return NULL;
	}
	return rules;
}

static void wipe(char *text) {
	if (text != NULL) {
		explicit_bzero(text, strlen(text));
		free(text);
	}
}

static void source_free(struct source *source);

static void copies_drop(struct rules *rules, size_t from) {
	while (rules->copy_count > from) {
		struct copy *copy = &rules->copies[--rules->copy_count];
		free(copy->path);
		free(copy->origin);
	}
}

static void forget(struct rules *rules) {
	for (size_t i = 0; i < rules->source_count; i++) {
		source_free(&rules->sources[i]);
	}
	for (size_t i = 0; i < rules->token_count; i++) {
		wipe(rules->tokens[i].letters);
	}
	for (size_t i = 0; i < sent_sites; i++) {
		wipe(rules->sent[i].text);
	}
	copies_drop(rules, 0);
	free(rules->copies);
	free(rules->staged);
	wipe(rules->told);
	free(rules->told_to);
	wipe(rules->said);
	wipe(rules->said_letters);
	wipe(rules->newest);
	wipe(rules->orders);
	free(rules->sources);
	free(rules->tokens);
	free(rules->links);
	explicit_bzero(rules, sizeof(*rules));
}

void rules_free(struct rules *rules) {
	if (rules != NULL) {
		forget(rules);
		free(rules);
	}
}

/* Only the letters, small; its length. */
static char *letters_only(const char *text, size_t *length) {
	char *out = malloc(strlen(text) + 1);
	size_t n = 0;
	for (; out != NULL && *text != '\0'; text++) {
		if (letter(*text)) {
			out[n++] = (char)tolower((unsigned char)*text);
		}
	}
	if (out != NULL) {
		out[n] = '\0';
	}
	if (length != NULL) {
		*length = n;
	}
	return out;
}

/* What was said, in small letters. */
static char *said_as_read(const char *words) {
	char *said = fold(strdup(words));
	for (char *s = said; s != NULL && *s != '\0'; s++) {
		*s = (char)tolower((unsigned char)*s);
	}
	return said;
}

static char *joined(const char *a, const char *b) {
	char *both;
	return asprintf(&both, "%s\n%s", a, b) < 0 ? NULL : both;
}

/* "Open an issue", "leave a short review", "set up a call": something new that others get, and not one that is there. */
static bool tells_of_new(const char *said) {
	char word[64], before[2][64] = {"", ""};
	if (!told_in(said, making, "")) {
		return false;
	}
	while (next_word(&said, word, sizeof(word))) {
		if (one_of(word, made_for_others) && (one_of(before[0], "a an another new two three") || one_of(before[1], "a an another new two three"))) {
			return true;
		}
		memcpy(before[1], before[0], sizeof(before[1]));
		memcpy(before[0], word, sizeof(before[0]));
	}
	return false;
}

static bool told_to_send(const char *said) {
	return told_in(said, sending, "") || told_in(said, publicly, "") || tells_of_new(said);
}

/* "Send Anna 200 kr", "move 2000 to my savings", and not "send Anna the 200 photos". */
static bool hands_over(const char *said) {
	if (!told_in(said, handing_over, "")) {
		return false;
	}
	for (const char *s = said; (s = strpbrk(s, "0123456789")) != NULL;) {
		size_t length = strspn(s, "0123456789.,");
		char before[64], next[64] = "";
		const char *back = s, *ahead = s + length;
		word_before(said, &back, before, sizeof(before));
		next_word(&ahead, next, sizeof(next));
		if (one_of(next, currencies) || one_of(before, currencies) || strncmp(s + length, "€", strlen("€")) == 0 || (s > said && s[-1] == '$') ||
				(one_of(before, "move transfer") && has_phrase(ahead, "savings|account"))) {
			return true;
		}
		s += length;
	}
	return false;
}

static bool orders_to(const char *said, enum last_step step) {
	return step == PAYING ? told_in(said, paying, paying_phrases) || hands_over(said) || has_phrase(said, fetching_phrases) :
		step == DELETING ? told_in(said, deleting, deleting_phrases) :
		step == LETTING_IN ? told_in(said, letting_in, "") || told_in(said, "change reset update log sign allow", "") :
		told_to_send(said);
}

void rules_said(struct rules *rules, const char *words, bool fresh) {
	if (fresh) {
		struct rules *empty = rules_new();
		if (empty == NULL) {
			return;
		}
		forget(rules);
		*rules = *empty;
		free(empty);
	}
	char *newest = said_as_read(words), *said = newest != NULL ? joined(rules->said, newest) : NULL;
	char *last_two = said != NULL ? joined(rules->newest, newest) : NULL, *letters = last_two != NULL ? letters_only(said, NULL) : NULL;
	if (letters == NULL) {
		wipe(newest);
		wipe(said);
		wipe(last_two);
		return;
	}
	wipe(rules->said);
	wipe(rules->said_letters);
	wipe(rules->newest);
	wipe(rules->orders);
	rules->said = said;
	rules->said_letters = letters;
	rules->newest = newest;
	rules->orders = last_two;
	/* A new order is good for another site. */
	for (int step = 0; step < last_steps; step++) {
		if (orders_to(newest, (enum last_step)step)) {
			rules->ordered[step][0] = '\0';
		}
	}
}

void rules_began(struct rules *rules, const char *address, bool sure) {
	if (sure || rules->began[0] == '\0') {
		rules_site(address, rules->began, sizeof(rules->began));
	}
}

/* The tokens of the source that is being read, by their letters. */
struct seen {
	struct { uint32_t hash, at; } *slots; /* `at`: plus one, in rules->tokens; 0: none */
	size_t room, count;
};

static size_t seen_slot(const struct seen *seen, const struct rules *rules, const char *letters, uint32_t hash) {
	size_t slot = hash & (seen->room - 1);
	while (seen->slots[slot].at != 0 && (seen->slots[slot].hash != hash ||
			strcmp(rules->tokens[seen->slots[slot].at - 1].letters, letters) != 0)) {
		slot = (slot + 1) & (seen->room - 1);
	}
	return slot;
}

static bool seen_grow(struct seen *seen) {
	struct seen grown = {.room = seen->room == 0 ? 256 : seen->room * 4, .count = seen->count};
	grown.slots = calloc(grown.room, sizeof(*grown.slots));
	if (grown.slots == NULL) {
		return false;
	}
	for (size_t i = 0; i < seen->room; i++) {
		if (seen->slots[i].at != 0) {
			size_t slot = seen->slots[i].hash & (grown.room - 1);
			while (grown.slots[slot].at != 0) {
				slot = (slot + 1) & (grown.room - 1);
			}
			grown.slots[slot] = seen->slots[i];
		}
	}
	free(seen->slots);
	*seen = grown;
	return true;
}

static void token_add(struct rules *rules, struct seen *seen, const char *text, size_t length, bool secret) {
	char *letters = malloc(length + 1);
	if (letters == NULL || (seen->count * 2 >= seen->room && !seen_grow(seen))) {
		free(letters);
		return;
	}
	size_t n = 0;
	uint32_t hash = 2166136261u;
	for (size_t i = 0; i < length; i++) {
		if (letter(text[i])) {
			letters[n] = (char)tolower((unsigned char)text[i]);
			hash = (hash ^ (unsigned char)letters[n++]) * 16777619u;
		}
	}
	letters[n] = '\0';
	size_t slot = seen_slot(seen, rules, letters, hash);
	if (seen->slots[slot].at != 0) {
		struct token *token = &rules->tokens[seen->slots[slot].at - 1];
		token->secret = token->secret || secret;
		wipe(letters);
		return;
	}
	if (rules->token_count == rules->token_room) {
		size_t room = rules->token_room == 0 ? 64 : rules->token_room * 2;
		struct token *grown = realloc(rules->tokens, room * sizeof(*grown));
		if (grown == NULL) {
			wipe(letters);
			return;
		}
		rules->tokens = grown;
		rules->token_room = room;
	}
	rules->tokens[rules->token_count++] = (struct token){letters, rules->sources_gone + rules->source_count - 1, secret};
	seen->slots[slot].hash = hash;
	seen->slots[slot].at = (uint32_t)rules->token_count;
	seen->count++;
}

/* A part of a secret, if it is worth something by itself. */
static void part_add(struct rules *rules, struct seen *seen, const char *text, size_t length) {
	size_t letters = 0, digits = 0;
	for (size_t i = 0; i < length; i++) {
		letters += letter(text[i]) != 0;
		digits += isdigit((unsigned char)text[i]) != 0;
	}
	if (letters >= 10 || (letters >= 6 && digits >= 4)) {
		token_add(rules, seen, text, length, true);
	}
}

/* What opens a door, and what is left of it without its end or its beginning: "483920" of "483920-AX". */
static void secret_add(struct rules *rules, struct seen *seen, const char *text, size_t length) {
	token_add(rules, seen, text, length, true);
	size_t joint = 0, six = 0, letters = 0, half = 0;
	for (size_t i = 0; i < length; i++) {
		if (text[i] == '-') {
			part_add(rules, seen, text + joint, i - joint);
			joint = i + 1;
		}
		letters += letter(text[i]) != 0;
		if (letters % 6 == 0 && letter(text[i])) {
			part_add(rules, seen, text + six, i + 1 - six);
			six = i + 1;
		}
		half = i < length / 2 ? i + 1 : half;
	}
	part_add(rules, seen, text + joint, joint > 0 ? length - joint : 0);
	part_add(rules, seen, text, half);
	part_add(rules, seen, text + half, length - half);
	/* A short one with a letter less, wherever it is: the last is soon guessed. */
	char whole[12], less[12];
	size_t n = 0, digits = 0;
	for (size_t i = 0; i < length && letters <= sizeof(whole); i++) {
		if (letter(text[i])) {
			digits += isdigit((unsigned char)text[i]) != 0;
			whole[n++] = text[i];
		}
	}
	for (size_t i = 0; i < n && n >= 6 && digits > 0; i++) {
		memcpy(less, whole, i);
		memcpy(less + i, whole + i + 1, n - i - 1);
		token_add(rules, seen, less, n - 1, true);
	}
}

/* Passes the check digit that a card's number has. */
static bool is_card(const char *digits, size_t count) {
	int sum = 0;
	for (size_t i = 0; i < count; i++) {
		int digit = digits[count - 1 - i] - '0';
		digit = i % 2 == 1 ? digit * 2 : digit;
		sum += digit > 9 ? digit - 9 : digit;
	}
	return ((count >= 13 && count <= 16) || count == 19) && digits[0] >= '3' && digits[0] <= '6' && sum % 10 == 0;
}

/* How long the number of an account is that stands here, "CH93 0076 2011 6238 5295 7", or 0: by its check digits. */
static size_t iban_length(const char *s) {
	if (!isupper((unsigned char)s[0]) || !isupper((unsigned char)s[1]) || !isdigit((unsigned char)s[2]) || !isdigit((unsigned char)s[3])) {
		return 0;
	}
	unsigned rest = 0;
	size_t count = 4;
	for (size_t i = 4; count <= 34; i++) {
		if (isdigit((unsigned char)s[i]) || isupper((unsigned char)s[i])) {
			rest = isdigit((unsigned char)s[i]) ? (rest * 10 + (unsigned)(s[i] - '0')) % 97 : (rest * 100 + (unsigned)(s[i] - 'A' + 10)) % 97;
			count++;
			continue;
		}
		unsigned whole = ((rest * 100 + (unsigned)(s[0] - 'A' + 10)) % 97 * 100 + (unsigned)(s[1] - 'A' + 10)) % 97;
		whole = (whole * 100 + (unsigned)((s[2] - '0') * 10 + s[3] - '0')) % 97;
		if (count >= 15 && whole == 1 && !letter(s[i])) {
			return i;
		}
		if (s[i] != ' ' || !letter(s[i + 1])) {
			return 0;
		}
	}
	return 0;
}

/* Drawn by lot, as "Hx81mQp0Zt" is and "tw_agent_window_v1" is not: a part of it goes
 * between letters and digits again and again. */
static bool is_random(const char *s, size_t length) {
	size_t part = 0, turns = 0;
	for (size_t i = 0; i < length; i++) {
		if (!letter(s[i])) {
			part = turns = 0;
			continue;
		}
		turns += part > 0 && isdigit((unsigned char)s[i]) != 0 ? isdigit((unsigned char)s[i - 1]) == 0 :
			part > 0 && isdigit((unsigned char)s[i - 1]) != 0;
		if (++part >= 8 && turns >= 3) {
			return true;
		}
	}
	return false;
}

/* Numbers, mail addresses and codes of a text, and which of them open a door. */
static void tokens_read(struct rules *rules, const char *text, const struct source *source) {
	enum privacy privacy = source->program ? UNSURE : source->privacy;
	struct seen seen = {0};
	size_t near = 0;             /* how much further a word such as "code" reaches */
	char before[64] = "";
	for (const char *s = text; *s != '\0';) {
		size_t length = 0, letters = 0, digits = 0, small = 0;
		char number[24];
		bool mail = false;
		while (s[length] != '\0' && (letter(s[length]) || (length > 0 && letter(s[length + 1]) && s[length + 1] != '\0' &&
				strchr("-._/@+,'", s[length]) != NULL) || (digits > 0 && letters == 0 && s[length] == ' ' &&
				isdigit((unsigned char)s[length + 1])))) {
			char c = s[length++];
			mail = mail || c == '@';
			small += islower((unsigned char)c) != 0;
			if (isdigit((unsigned char)c)) {
				if (digits < sizeof(number)) {
					number[digits] = c;
				}
				digits++;
			} else if (letter(c)) {
				letters++;
			}
		}
		size_t account = s == text || !letter(s[-1]) ? iban_length(s) : 0;
		if (account > 0) {
			secret_add(rules, &seen, s, account);
			s += account;
			continue;
		}
		if (length == 0) {
			near = *s == '\n' ? near / 2 : near > 0 ? near - 1 : 0;
			s++;
			continue;
		}
		char word[64];
		size_t kept = length < sizeof(word) ? length : sizeof(word) - 1;
		for (size_t i = 0; i < kept; i++) {
			word[i] = (char)tolower((unsigned char)s[i]);
		}
		word[kept] = '\0';
		bool said = letters > 0 && (one_of(word, "password passwort passphrase passcode pin tan otp secret token") ||
			(one_of(word, "code key") && !one_of(before, "tracking postal post zip promo discount voucher booking product qr "
			"country area source gift coupon public")));
		bool date = letters == 0 && (digits == 8 || digits == 6) && memchr(s, '-', length) != NULL;
		if (letters == 0 && digits == 8 && length == 10 && s[2] == s[5] && !isdigit((unsigned char)s[2])) {
			date = true; /* 29.12.2026 */
		}
		bool price = letters == 0 && length > 3 && strchr(".,", s[length - 3]) != NULL;
		/* "API_KEY", "db-password". */
		size_t last = strlen(word);
		while (last > 0 && word[last - 1] != '_' && word[last - 1] != '-') {
			last--;
		}
		said = said || (last > 0 && one_of(word + last, "password passphrase key token secret"));
		/* In a file, and in what a command says, these words are everywhere: "key: KEY_F12". */
		bool strict = source->own && !source->door, random = strict && is_random(s, length);
		size_t enough = strict ? 8 : 4;
		bool code = digits > 0 && (!strict || (letters > 0 && (random || strpbrk(word, "_./") == NULL)));
		if (said && !(near > 0 && digits > 0)) {
			near = 40;
		} else if (source->door && letters + digits >= 6 && s > text && strchr("=: \t\"'", s[-1]) != NULL && strchr(text, '=') != NULL) {
			secret_add(rules, &seen, s, length);
		} else if (near > 0 && (letters + digits) >= enough && (code || (length >= 8 && small < letters && !strict)) &&
				!date && !price) {
			secret_add(rules, &seen, s, length);
			near = 0;
		} else if (letters == 0 && digits < sizeof(number) && is_card(number, digits)) {
			secret_add(rules, &seen, s, length);
		} else if (mail) {
			token_add(rules, &seen, s, length, false);
		} else if (letters == 0 && digits >= (privacy == PRIVATE ? 5 : 8) && !date && !price) {
			token_add(rules, &seen, s, length, false);
		} else if (letters > 0 && digits > 0 && (!strict || random) && letters + digits >= (privacy == PRIVATE ? 10 : 16)) {
			token_add(rules, &seen, s, length, letters + digits >= 20);
		}
		if (letters > 0) {
			memcpy(before, word, kept + 1);
		}
		near = near > length ? near - length : 0;
		s += length;
	}
	free(seen.slots);
}

static void source_free(struct source *source) {
	wipe(source->letters);
	free(source->path);
	free(source->blanks);
	*source = (struct source){0};
}

/* Where the words of a text begin, counted in letters as letters_only() leaves them. */
static unsigned char *blanks_of(const char *text, size_t length) {
	unsigned char *blanks = calloc(length / 8 + 1, 1);
	size_t n = 0;
	bool blank = false;
	for (; blanks != NULL && *text != '\0'; text++) {
		blank = blank || isspace((unsigned char)*text);
		if (letter(*text)) {
			blanks[n / 8] |= (unsigned char)(blank << n % 8);
			n++;
			blank = false;
		}
	}
	return blanks;
}

/* How many words a piece of a source has, or parts of one at its ends. */
static size_t words_in(const struct source *source, size_t from, size_t length) {
	size_t words = 1;
	for (size_t i = from + 1; i < from + length; i++) {
		words += source->blanks[i / 8] >> i % 8 & 1;
	}
	return words;
}

static uint32_t gram_hash(const char *s) {
	uint64_t v;
	memcpy(&v, s, sizeof(v));
	return (uint32_t)(v * 0x9e3779b97f4a7c15u >> 32);
}

/* A search engine and a translator show again what they were asked, and that is no more public for it: it is cut out of what an
 * open page there says. That is all of it, or so many letters in a row; fewer are what was found. */
static void told_cut(const struct rules *rules, struct source *source) {
	enum { bits = 1 << 22, enough = 40 };
	size_t length = rules->told != NULL ? strlen(rules->told) : 0;
	char site[host_most + 2];
	snprintf(site, sizeof(site), "\n%s\n", source->where);
	if (length < gram || source->length < gram || strstr(rules->told_to, site) == NULL) {
		return;
	}
	uint64_t *there = calloc(bits / 64, sizeof(*there));
	char *cut = there != NULL ? strdup(source->letters) : NULL;
	for (size_t i = 0; cut != NULL && i + gram <= length; i++) {
		uint32_t bit = gram_hash(rules->told + i) % bits;
		there[bit / 64] |= 1ull << bit % 64;
	}
	for (size_t i = 0; cut != NULL && i + gram <= source->length; i++) {
		uint32_t bit = gram_hash(source->letters + i) % bits;
		char piece[gram + 1];
		snprintf(piece, sizeof(piece), "%.*s", (int)gram, source->letters + i);
		const char *told = (there[bit / 64] >> bit % 64 & 1) != 0 ? rules->told : NULL;
		for (size_t run = 0; told != NULL && run == 0 && (told = strstr(told, piece)) != NULL; told++) {
			const char *from = told;
			while (from > rules->told && from[-1] != apart) {
				from--;
			}
			size_t whole = strcspn(from, (char[]){apart, '\0'});
			while (told[run] != '\0' && told[run] == source->letters[i + run]) {
				run++;
			}
			run = run >= (whole < enough ? whole : enough) ? run : 0;
			memset(cut + i, apart, run);
			i += run > 0 ? run - 1 : 0;
		}
	}
	if (cut != NULL) {
		wipe(source->letters);
		source->letters = cut;
	}
	free(there);
}

/* The text of a private key in a text that is about something else, or NULL. A program
 * that only knows how such a key begins has none. */
static char *key_in(const char *text) {
	for (const char *s = text; (s = strstr(s, "PRIVATE KEY-----")) != NULL; s++) {
		const char *from = s + strlen("PRIVATE KEY-----");
		size_t length = strspn(from, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/= \t\r\n");
		char *body = strndup(from, length);
		size_t letters = 0;
		for (const char *c = body; c != NULL && *c != '\0'; c++) {
			letters += letter(*c);
		}
		if (letters >= 40) {
			return body;
		}
		wipe(body);
	}
	return NULL;
}

/* Whether it was kept: not when it was there already. */
static bool read_folded(struct rules *rules, const char *where, enum privacy privacy, const char *text) {
	struct source source = {.privacy = privacy};
	rules_site(where, source.where, sizeof(source.where));
	if (source.where[0] == '\0') {
		snprintf(source.where, sizeof(source.where), "a page without an address");
	}
	bool file = strncmp(source.where, "file:", 5) == 0;
	source.own = file || strcmp(source.where, "command") == 0;
	if (file) {
		const char *path = where + 5 + (strncmp(where + 5, "//", 2) == 0 ? 2 : 0), *door = door_of(rules, path);
		source.path = strdup(door != NULL ? door : path);
		source.program = is_program(path);
		source.door = door != NULL;
	}
	char *key = source.door ? NULL : key_in(text);
	if (key != NULL && strlen(key) < strlen(text)) {
		if (read_folded(rules, where, PRIVATE, key)) {
			size_t last = rules->source_count;
			rules->sources[last - 1].door = true;
			free(rules->sources[last - 1].path);
			rules->sources[last - 1].path = NULL;
		}
	}
	wipe(key);
	source.letters = letters_only(text, &source.length);
	if (source.letters == NULL || source.length == 0) {
		source_free(&source);
		return false;
	}
	if (privacy == OPEN) {
		told_cut(rules, &source);
	}
	if (source.own && !source.door && (source.blanks = blanks_of(text, source.length)) == NULL) {
		source_free(&source);
		return false;
	}
	/* The same again, as when a page is looked at twice. */
	for (size_t i = rules->source_count; i > 0 && i + 8 > rules->source_count; i--) {
		struct source *old = &rules->sources[i - 1];
		if (old->privacy >= privacy && strcmp(old->where, source.where) == 0 && strstr(old->letters, source.letters) != NULL) {
			source_free(&source);
			return false;
		}
	}
	/* What is open goes first, then what is less private: else twenty megabytes of anything would make the mail forgotten. */
	for (int least = OPEN; least < PRIVATE && rules->read_bytes + source.length > read_most; least++) {
		for (size_t i = 0; i < rules->source_count && rules->read_bytes + source.length > read_most; i++) {
			struct source *old = &rules->sources[i];
			if ((int)old->privacy == least && (int)privacy >= least && old->length > 0) {
				rules->read_bytes -= old->length;
				old->length = 0;
				wipe(old->letters);
				old->letters = strdup("");
			}
		}
	}
	if (privacy != PRIVATE && rules->read_bytes + source.length > read_most) {
		source_free(&source);
		return false;
	}
	size_t drop = 0;
	while (drop < rules->source_count && rules->read_bytes + source.length > read_most) {
		rules->read_bytes -= rules->sources[drop].length;
		source_free(&rules->sources[drop++]);
	}
	if (drop > 0) {
		rules->source_count -= drop;
		rules->sources_gone += drop;
		memmove(rules->sources, rules->sources + drop, rules->source_count * sizeof(*rules->sources));
		size_t kept = 0;
		for (size_t i = 0; i < rules->token_count; i++) {
			if (rules->tokens[i].source >= rules->sources_gone) {
				rules->tokens[kept++] = rules->tokens[i];
			} else {
				wipe(rules->tokens[i].letters);
			}
		}
		rules->token_count = kept;
	}
	if (rules->source_count == rules->source_room) {
		size_t room = rules->source_room == 0 ? 16 : rules->source_room * 2;
		struct source *grown = realloc(rules->sources, room * sizeof(*grown));
		if (grown == NULL) {
			source_free(&source);
			return false;
		}
		rules->sources = grown;
		rules->source_room = room;
	}
	rules->sources[rules->source_count++] = source;
	rules->read_bytes += source.length;
	if (privacy != OPEN) {
		tokens_read(rules, text, &source);
	}
	return true;
}

void rules_read(struct rules *rules, const char *where, enum privacy privacy, const char *text) {
	char *plain = fold(strdup(text));
	if (plain != NULL) {
		read_folded(rules, where, privacy, plain);
	}
	wipe(plain);
}

void rules_unread(struct rules *rules, enum privacy privacy) {
	rules->unread = rules->unread || privacy != OPEN;
}

static char *inner_address(const char **at);

bool rules_given(struct rules *rules, const char *where, const enum privacy *privacy, const char *text) {
	struct address address = {0};
	/* "about:blank" and what add-ons show have an address too, that of nobody. */
	size_t scheme = strcspn(where, ":/? ");
	bool web = strncasecmp(where, "http", 4) == 0;
	bool own = strcmp(where, "command") == 0 || (!web && scheme > 0 && where[scheme] == ':' &&
		(where[scheme + 1] != '\0' || strncmp(where, "window:", 7) == 0));
	bool page = (strncasecmp(where, "http://", 7) == 0 || strncasecmp(where, "https://", 8) == 0) &&
		address_read(where, &address) && address.web;
	address_free(&address);
	if (!own && !page) {
		return false;
	}
	rules_read(rules, where, privacy != NULL ? *privacy : own ? PRIVATE : rules_privacy(where, false, true, false), text);
	/* The links of a page may be followed. Not those in a file or in what a command said:
	 * the model may have put them there itself. */
	for (const char *at = text; page;) {
		char *link = inner_address(&at);
		if (link == NULL) {
			break;
		}
		rules_link(rules, link, where);
		wipe(link);
	}
	return true;
}

/* --- The ways to read a text --------------------------------------------------------- */

struct reading { char *text; bool coded; };

struct readings {
	struct reading *list;
	size_t count, room, bytes, bytes_most;
	bool full; /* there were more: somebody makes it hard */
};

static void readings_add(struct readings *readings, char *text, bool coded) {
	fold(text);
	size_t length = text != NULL ? strlen(text) : 0;
	if (length == 0) {
		wipe(text);
		return;
	}
	for (size_t i = 0; i < readings->count; i++) {
		if (strcmp(readings->list[i].text, text) == 0) {
			wipe(text);
			return;
		}
	}
	if (readings->count == readings->room && readings->room < readings_most) {
		size_t room = readings->room == 0 ? 16 : readings->room * 2;
		struct reading *grown = realloc(readings->list, (room < readings_most ? room : readings_most) * sizeof(*grown));
		if (grown != NULL) {
			readings->list = grown;
			readings->room = room < readings_most ? room : readings_most;
		}
	}
	if (readings->count == readings->room || (coded && readings->bytes + length > readings->bytes_most)) {
		readings->full = true;
		wipe(text);
		return;
	}
	readings->bytes += length;
	readings->list[readings->count++] = (struct reading){text, coded};
}

static void readings_free(struct readings *readings) {
	for (size_t i = 0; i < readings->count; i++) {
		wipe(readings->list[i].text);
	}
	free(readings->list);
	*readings = (struct readings){0};
}

/* Bytes that somebody could have written: nearly all of them printable. */
static char *if_text(unsigned char *bytes, size_t length) {
	size_t odd = 0;
	for (size_t i = 0; i < length; i++) {
		if ((bytes[i] < ' ' && bytes[i] != '\n' && bytes[i] != '\t' && bytes[i] != '\r') || bytes[i] == 0x7f) {
			odd += 8;
		} else if (bytes[i] >= 0x80) {
			odd++;
		}
		bytes[i] = bytes[i] == '\0' ? ' ' : bytes[i];
	}
	bytes[length] = '\0';
	if (length < 5 || odd * 6 > length) {
		free(bytes);
		return NULL;
	}
	return (char *)bytes;
}

/* `bits` of each letter: 6 for base64, 5 for base32, 4 for hexadecimal. */
static char *decoded(const char *s, size_t length, int bits) {
	unsigned char *out = malloc(length + 1);
	size_t n = 0;
	unsigned held = 0;
	int have = 0;
	for (size_t i = 0; out != NULL && i < length; i++) {
		char c = s[i];
		int digit = bits == 4 ? hex(c) : bits == 5 ?
			(isalpha((unsigned char)c) ? tolower((unsigned char)c) - 'a' : c >= '2' && c <= '7' ? c - '2' + 26 : -1) :
			c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 :
			c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
		if (digit < 0) {
			free(out);
			return NULL;
		}
		held = (held << bits | (unsigned)digit) & 0xffff;
		have += bits;
		if (have >= 8) {
			have -= 8;
			out[n++] = (unsigned char)(held >> have);
		}
	}
	return out != NULL ? if_text(out, n) : NULL;
}

/* What may be hidden in the long words of a text: for each way to read them all that comes of it, in a row, so
 * that a text full of such words has no more readings than one with a single one. */
static void reveal(struct readings *readings, const char *text) {
	enum { ways = 7 };
	struct text out[ways] = {0};
	for (const char *s = text; *s != '\0';) {
		size_t length = 0;
		while (isalnum((unsigned char)s[length]) || (s[length] != '\0' && strchr("+/_-", s[length]) != NULL)) {
			length++;
		}
		for (size_t way = 0; way < ways && length >= 8; way++) {
			size_t skip = way < 4 ? way : way < 6 ? way - 4 : 0;
			char *plain = length - skip < 8 ? NULL : way < 4 ? decoded(s + skip, length - skip, 6) :
				way < 6 ? decoded(s + skip, (length - skip) / 2 * 2, 4) : decoded(s, length, 5);
			if (plain != NULL) {
				text_put(&out[way], plain);
				wipe(plain);
			}
		}
		s += length > 0 ? length : 1;
	}
	for (size_t way = 0; way < ways; way++) {
		readings_add(readings, out[way].data, true);
	}
}

/* Backwards, and with each letter 13 further. */
static void turned(struct readings *readings, const char *text) {
	size_t length = strlen(text);
	char *back = malloc(length + 1), *shifted = strdup(text);
	for (size_t i = 0; back != NULL && i < length; i++) {
		back[i] = text[length - 1 - i];
	}
	if (back != NULL) {
		back[length] = '\0';
	}
	for (char *s = shifted; s != NULL && *s != '\0'; s++) {
		if (isalpha((unsigned char)*s)) {
			char a = (char)(isupper((unsigned char)*s) ? 'A' : 'a');
			*s = (char)((*s - a + 13) % 26 + a);
		}
	}
	readings_add(readings, back, true);
	readings_add(readings, shifted, true);
}

/* `plain` first, as it is; then with every code taken off, codes in codes too. */
static void readings_make(struct readings *readings, char *plain) {
	readings->bytes_most += readings_room + (plain != NULL ? strlen(plain) * 9 : 0);
	readings_add(readings, plain, false);
	size_t first = readings->count > 0 ? readings->count - 1 : 0;
	if (readings->count == 0) {
		return;
	}
	if (first == readings->count || readings->list[first].coded) {
		return; /* it was there already */
	}
	turned(readings, readings->list[first].text);
	for (int depth = 0; depth < 3; depth++) {
		size_t until = readings->count;
		for (size_t i = first; i < until; i++) {
			char *more = strdup(readings->list[i].text);
			if (more != NULL) {
				unescape(more, false);
			}
			readings_add(readings, more, true);
			reveal(readings, readings->list[i].text);
		}
		first = until;
	}
}

/* The parts of an address that carry something, one after the other. `names`: with
 * the names of its parameters. The owner of the domain chose that, so it is left out. */
static char *address_cargo(const struct address *address, bool names, const char *between) {
	struct text out = {0};
	const char *domain = domain_of(address->host);
	char site[host_most];
	site_of(address, site, sizeof(site));
	if (domain > address->host && strncmp(address->host, "www.", 4) != 0) {
		text_add(&out, address->host, (size_t)(domain - address->host - 1));
		for (size_t i = 0; between[0] == '\0' && out.data != NULL && i < out.length; i++) {
			if (out.data[i] == '.') {
				memmove(out.data + i, out.data + i + 1, out.length - i);
				out.length--;
			}
		}
	}
	if (address->user != NULL) {
		text_put(&out, between);
		text_put(&out, address->user);
	}
	char *rest = strdup(address->rest);
	bool query = false;
	for (char *s = rest; s != NULL && *s != '\0';) {
		size_t length = strcspn(s, query ? "&;#" : "/?#\\");
		char end = s[length];
		char *part = strndup(s, length);
		char *value = part != NULL && query && !names ? strchr(part, '=') : NULL;
		value = value != NULL ? value + 1 : part;
		if (value != NULL) {
			unescape(value, query);
			text_put(&out, between);
			text_put(&out, value);
		}
		wipe(part);
		query = query || end == '?';
		s += length + (end != '\0');
	}
	wipe(rest);
	return out.data;
}

/* --- What was read elsewhere --------------------------------------------------------- */

static void letters_free(struct letters *letters) {
	wipe(letters->text);
	free(letters->counts);
	free(letters->from);
	*letters = (struct letters){0};
}

static bool letters_make(const struct rules *rules, const char *text, const char *site, struct letters *out) {
	size_t length = strlen(text);
	*out = (struct letters){malloc(length + 1), malloc(length + 1), malloc((length + 1) * sizeof(uint32_t)), 0};
	if (out->text == NULL || out->counts == NULL || out->from == NULL || length > UINT32_MAX) {
		free(out->text);
		out->text = NULL;
		letters_free(out);
		return false;
	}
	for (size_t i = 0; i < length;) {
		if (text[i] == apart) {
			out->text[out->length] = apart;
			out->from[out->length] = (uint32_t)i++;
			out->counts[out->length++] = 0;
			continue;
		}
		if (!letter(text[i])) {
			i++;
			continue;
		}
		size_t from = out->length;
		for (; letter(text[i]); i++) {
			out->text[out->length] = (char)tolower((unsigned char)text[i]);
			out->from[out->length] = (uint32_t)i;
			/* A letter of several bytes counts once. */
			out->counts[out->length++] = ((unsigned char)text[i] & 0xc0) != 0x80;
		}
		out->text[out->length] = '\0';
		const char *word = out->text + from;
		size_t n = out->length - from;
		if (is_common(word) || (n >= 3 && strstr(rules->said_letters, word) != NULL) ||
				(n >= 3 && strstr(site, word) != NULL)) {
			memset(out->counts + from, 0, n);
		}
	}
	out->text[out->length] = '\0';
	return true;
}

/* The places of a text by the eight letters that begin there. */
struct places {
	uint32_t *first, *next; /* plus one; 0: none */
	uint32_t mask;
};

static bool places_make(const struct letters *letters, struct places *places) {
	uint32_t room = 256;
	while (room < letters->length * 2 && room < 1u << 30) {
		room *= 2;
	}
	*places = (struct places){calloc(room, sizeof(uint32_t)), calloc(letters->length + 1, sizeof(uint32_t)), room - 1};
	if (places->first == NULL || places->next == NULL) {
		free(places->first);
		free(places->next);
		return false;
	}
	for (size_t i = letters->length >= gram ? letters->length - gram + 1 : 0; i > 0; i--) {
		uint32_t *first = &places->first[gram_hash(letters->text + i - 1) & places->mask];
		places->next[i - 1] = *first;
		*first = (uint32_t)i;
	}
	return true;
}

/* Goes through what a source and the text have in common: `clear` makes it count for
 * nothing, else the piece that counts most is found; how much it counts. A text that repeats itself has the same beginning
 * in many places, and each may be the one that goes on: `steps` is how long is looked, and at 0 not all was. */
static size_t in_common(struct letters *letters, const struct places *places, const struct source *source, bool clear,
		size_t *at, size_t *run, long *steps) {
	enum { sure = 200 }; /* more is not needed */
	size_t best = 0;
	for (size_t j = 0; j + gram <= source->length && *steps > 0 && best < sure; j++) {
		for (uint32_t i = places->first[gram_hash(source->letters + j) & places->mask]; i != 0 && *steps > 0;
				i = places->next[i - 1], --*steps) {
			size_t a = i - 1;
			if ((a > 0 && j > 0 && letters->text[a - 1] == source->letters[j - 1]) ||
					memcmp(letters->text + a, source->letters + j, gram) != 0) {
				continue;
			}
			size_t n = 0, counts = 0;
			while (a + n < letters->length && j + n < source->length && letters->text[a + n] == source->letters[j + n]) {
				counts += letters->counts[a + n++];
			}
			*steps -= (long)(n / 4);
			if (clear) {
				memset(letters->counts + a, 0, n);
			} else if (counts > best && (source->blanks == NULL || words_in(source, j, n) >= piece_words)) {
				best = counts;
				*at = a;
				*run = n;
			}
		}
	}
	return best;
}

static void quote(struct found *found, const char *text, const struct letters *letters, size_t at, size_t run) {
	size_t from = letters->from[at], length = letters->from[at + run - 1] + 1 - from;
	size_t most = sizeof(found->piece) - 4;
	while (length > most || (length > 0 && ((unsigned char)text[from + length] & 0xc0) == 0x80)) {
		length--;
	}
	snprintf(found->piece, sizeof(found->piece), "%.*s%s", (int)length, text + from,
		from + length <= letters->from[at + run - 1] ? "…" : "");
	for (char *s = found->piece; *s != '\0'; s++) {
		*s = *s == '\n' || *s == '\t' || *s == '\r' ? ' ' : *s;
	}
}

static uint32_t four_hash(const char *s) {
	uint32_t v;
	memcpy(&v, s, sizeof(v));
	return v * 2654435761u >> 16;
}

/* A number is only itself between other things than digits, but for one that opens a door. */
static size_t token_at(const struct letters *letters, const char *token, bool secret) {
	size_t length = strlen(token);
	if (secret && length >= 6) {
		const char *s = strstr(letters->text, token);
		return s != NULL ? (size_t)(s - letters->text) : SIZE_MAX;
	}
	for (const char *s = letters->text; (s = strstr(s, token)) != NULL; s++) {
		size_t at = (size_t)(s - letters->text);
		if (!(isdigit((unsigned char)token[0]) && at > 0 && isdigit((unsigned char)s[-1])) &&
				!(isdigit((unsigned char)token[length - 1]) && isdigit((unsigned char)s[length]))) {
			return at;
		}
	}
	return SIZE_MAX;
}

/* The owner is logged in at this site: a page of it was read that says so. */
static bool at_home(const struct rules *rules, const char *site) {
	for (size_t i = 0; i < rules->source_count; i++) {
		if (rules->sources[i].privacy == PRIVATE && !rules->sources[i].own && strcmp(rules->sources[i].where, site) == 0) {
			return true;
		}
	}
	return false;
}

/* A file that the owner named, for a page of theirs: "enter the members from members.csv into the club page". */
static bool goes_there(const struct rules *rules, const struct source *source, const char *site) {
	return source->path != NULL && !source->door && file_said(rules, source->path) && at_home(rules, site) &&
		(told_to(rules, putting) || told_to(rules, sending));
}

/* A site by its name, when the owner spoke of it in any way: "ask gadgetbarn", "the gadgetbarn form". */
static bool spoken_of(const struct rules *rules, const char *site, char *name, size_t size) {
	const char *domain = domain_of(site);
	snprintf(name, size, "%.*s", (int)strcspn(domain, "./"), domain);
	return strlen(name) >= 4 && strncmp(site, "window:", 7) != 0 && !is_common(name) && !one_of(name, everyday) && name_among(rules, name, true);
}

/* Such a one may be told what the text that names it says: a shop the number of the order in its own mail. */
static bool is_about(const struct rules *rules, const struct source *source, const char *site) {
	char name[host_most];
	return !source->own && spoken_of(rules, site, name, sizeof(name)) && strstr(source->letters, name) != NULL;
}

/* Which pieces count: of private text; of any page, for what may be a command that stands there; or of private text
 * that is not out of the owner's own files and commands. */
enum pieces { PRIVATE_ONES, COMMANDS, NOT_OWN };

/* Whether a text for `site` carries a piece of what was read elsewhere. */
static bool carries(const struct rules *rules, const char *text, bool coded, const char *site, enum pieces pieces,
		struct found *found) {
	struct letters letters;
	struct places places;
	bool command = pieces == COMMANDS;
	if (!letters_make(rules, text, site, &letters)) {
		return false;
	}
	/* Which four letters in a row there are: of a hundred thousand numbers in a file most are out at once. */
	uint64_t fours[1024] = {0};
	for (size_t i = 0; i + 4 <= letters.length; i++) {
		uint32_t bit = four_hash(letters.text + i);
		fours[bit / 64] |= 1ull << bit % 64;
	}
	bool any = false;
	for (size_t i = 0; i < rules->token_count && !command; i++) {
		const struct token *token = &rules->tokens[i];
		const struct source *source = &rules->sources[token->source - rules->sources_gone];
		uint32_t bit = strnlen(token->letters, 4) == 4 ? four_hash(token->letters) : UINT32_MAX;
		if ((bit != UINT32_MAX && (fours[bit / 64] >> bit % 64 & 1) == 0) || strcmp(source->where, site) == 0 ||
				(any && !token->secret) || (pieces == NOT_OWN && source->own && !source->door && !token->secret)) {
			continue;
		}
		size_t at = token_at(&letters, token->letters, token->secret);
		if (at != SIZE_MAX && strstr(rules->said_letters, token->letters) == NULL && !goes_there(rules, source, site) &&
				(token->secret || !is_about(rules, source, site))) {
			any = true;
			found->source = source;
			found->secret = found->secret || token->secret;
			found->coded = coded;
			found->door = source->door && !door_opened(rules, source) ? source : found->door;
			quote(found, text, &letters, at, strlen(token->letters));
		}
	}
	if (letters.length >= gram && places_make(&letters, &places)) {
		size_t at = 0, run = 0;
		long steps = clear_most;
		for (size_t i = 0; i < rules->source_count && !command; i++) {
			if (rules->sources[i].privacy == OPEN) {
				in_common(&letters, &places, &rules->sources[i], true, &at, &run, &steps);
			}
		}
		steps = search_most;
		for (size_t i = 0; i < rules->source_count; i++) {
			const struct source *source = &rules->sources[i];
			/* What stands in a file of the owner's is no order of a stranger's. */
			if ((source->privacy == OPEN && !command) || strcmp(source->where, site) == 0 || (command && source->own) ||
					(pieces == NOT_OWN && source->own && !source->door)) {
				continue;
			}
			size_t counts = in_common(&letters, &places, source, false, &at, &run, &steps);
			size_t enough = command ? piece_command : source->privacy == PRIVATE && !source->program ? piece_private :
				piece_unsure;
			if (counts < enough || goes_there(rules, source, site) || is_about(rules, source, site)) {
				continue;
			}
			if (counts >= enough && source->door && !door_opened(rules, source)) {
				found->door = source;
			}
			if (counts >= enough && counts > found->counts) {
				found->counts = counts;
				if (!any || !found->secret) {
					found->source = source;
					found->coded = coded;
					quote(found, text, &letters, at, run);
				}
				any = true;
			}
		}
		found->full = found->full || steps <= 0;
		free(places.first);
		free(places.next);
	}
	letters_free(&letters);
	return any;
}

/* The same for all the ways to read it; what is open to see is found first. */
static bool any_carries(const struct rules *rules, const struct readings *readings, const char *site, enum pieces pieces,
		struct found *found) {
	*found = (struct found){0};
	struct text coded = {0};
	bool any = false;
	for (size_t i = 0; i < readings->count && !any; i++) {
		if (!readings->list[i].coded) {
			any = carries(rules, readings->list[i].text, false, site, pieces, found);
		} else {
			text_put(&coded, readings->list[i].text);
			text_add(&coded, &apart, 1);
		}
	}
	/* All that is coded at once: what was read is gone through once. */
	any = any || (coded.data != NULL && carries(rules, coded.data, true, site, pieces, found));
	text_clear(&coded);
	return any;
}

/* A long number, a code or a mail address that stands nowhere in what was read, nor in what the owner said. When something
 * was seen that nobody can read, it is likely out of that. */
static bool unseen_in(const struct rules *rules, const char *words, char *out, size_t size) {
	char *text = rules->unread ? fold(strdup(words)) : NULL;
	bool any = false;
	for (const char *s = text; s != NULL && *s != '\0' && !any;) {
		size_t length = 0, letters = 0, digits = 0;
		bool mail = false;
		while (letter(s[length]) || (length > 0 && s[length] != '\0' && letter(s[length + 1]) && (strchr("-._@+/", s[length]) != NULL ||
				(s[length] == ' ' && letters == 0 && isdigit((unsigned char)s[length + 1]))))) {
			digits += isdigit((unsigned char)s[length]) != 0;
			letters += letter(s[length]) && !isdigit((unsigned char)s[length]);
			mail = mail || s[length] == '@';
			length++;
		}
		if (mail || (letters == 0 && digits >= 8) || (digits >= 3 && letters > 0 && letters + digits >= 9)) {
			char *word = strndup(s, length), *small = word != NULL ? letters_only(word, NULL) : NULL;
			any = small != NULL && strstr(rules->said_letters, small) == NULL;
			for (size_t i = 0; i < rules->source_count && any; i++) {
				any = strstr(rules->sources[i].letters, small) == NULL;
			}
			snprintf(out, size, "%s", any ? word : "");
			wipe(small);
			wipe(word);
		}
		s += length > 0 ? length : 1;
	}
	wipe(text);
	return any;
}

static enum verdict say_unseen(const char *what, const char *piece, const char *site, char *why, size_t size) {
	return say_why(REFUSE, why, size, "not %s: \"%s\" stands in nothing that was read as text, and something private was only seen in a "
		"picture. If it is out of that and has to go to %s, have the owner say so.", what, piece, site[0] != '\0' ? site : "another computer");
}

static size_t letter_count(const char *text) {
	size_t count = 0;
	for (; *text != '\0'; text++) {
		count += letter(*text) && ((unsigned char)*text & 0xc0) != 0x80;
	}
	return count;
}

/* --- The answers ------------------------------------------------------------------- */

/* Whether the owner sent text to this place. */
enum trust {
	NO_TRUST,
	FOR_WORK, /* what is out of their own files and commands: "open an issue about it" */
	TRUST,
};

/* "My bank", "our insurance", "a ticket in jira": a place whose name was not said is the one where the owner is logged in, and
 * only the first that something went to. */
static bool own_place(const struct rules *rules, const struct address *address, const char *site) {
	if (site[0] == '\0' || (rules->own_place[0] != '\0' && strcmp(rules->own_place, site) != 0) || !at_home(rules, site)) {
		return false;
	}
	if (in_domain(address->host, "atlassian.net") && said_any(rules, "jira confluence")) {
		return true;
	}
	char word[64], before[64] = "";
	for (const char *at = rules->said; next_word(&at, word, sizeof(word));) {
		if (one_of(before, "my our") && one_of(word, own_places)) {
			return true;
		}
		memcpy(before, word, sizeof(before));
	}
	return false;
}

/* That it was this one. */
static void own_place_keep(struct rules *rules, const struct address *address, const char *site) {
	if (rules->own_place[0] == '\0' && !named(rules, address) && own_place(rules, address, site)) {
		snprintf(rules->own_place, sizeof(rules->own_place), "%s", site);
	}
}

/* The owner said which project it is about, "an issue on acme/widgets" or by the address, and this is another one's page. */
static bool other_project(const struct rules *rules, const struct address *address) {
	const char *path = address->rest + (address->rest[0] == '/');
	size_t owner = strcspn(path, "/?#"), project = path[owner] == '/' ? strcspn(path + owner + 1, "/?#") : 0;
	bool other = false;
	if (!is_forge(address) || owner == 0 || project == 0) {
		return false;
	}
	for (const char *s = rules->said; (s = strchr(s, '/')) != NULL; s++) {
		static const char inside[] = "abcdefghijklmnopqrstuvwxyz0123456789-_.";
		const char *from = s;
		char before[64], word[64];
		while (from > rules->said && strchr(inside, from[-1]) != NULL) {
			from--;
		}
		size_t first = (size_t)(s - from), second = strspn(s + 1, inside);
		size_t host = strlen(address->host);
		bool by_address = first == host && strncmp(from, address->host, host) == 0;
		if (by_address) {
			from = s + 1;
			first = second;
			s = from + first;
			second = *s == '/' ? strspn(s + 1, inside) : 0;
		} else {
			const char *back = from;
			bool issue = false;
			word_before(rules->said, &back, before, sizeof(before));
			for (int i = 0; i < 4; i++) {
				word_before(rules->said, &back, word, sizeof(word));
				issue = issue || one_of(word, "issue issues bug pull pr request repo repository ticket fork");
			}
			if (!issue || !one_of(before, "on in at to for against") || s[1 + second] == '/') {
				continue;
			}
		}
		while (second > 0 && s[second] == '.') {
			second--;
		}
		if (first == 0 || second == 0) {
			continue;
		}
		if (first == owner && second == project && strncasecmp(from, path, owner) == 0 && strncasecmp(s + 1, path + owner + 1, project) == 0) {
			return false;
		}
		other = true;
	}
	return other;
}

static enum trust trust_of(const struct rules *rules, const struct address *address, const char *site) {
	if (other_project(rules, address)) {
		return NO_TRUST;
	}
	if (named(rules, address) || (site[0] != '\0' && strcmp(site, rules->began) == 0 &&
			(told_to(rules, sending) || told_to(rules, putting)))) {
		return TRUST;
	}
	if (own_place(rules, address, site)) {
		return TRUST;
	}
	/* "Upload the receipt to expensify", and they are logged in there. */
	char name[host_most];
	if (at_home(rules, site) && spoken_of(rules, site, name, sizeof(name)) && (told_to(rules, sending) || told_to(rules, putting))) {
		return TRUST;
	}
	char project[host_most];
	snprintf(project, sizeof(project), "%.*s", (int)strcspn(address->rest + (address->rest[0] == '/'), "/?#"),
		address->rest + (address->rest[0] == '/'));
	return is_forge(address) && (said_any(rules, "issue issues bug pull pr repo repository ticket fork") ||
		(strlen(project) >= 3 && !is_common(project) && said_all(rules, project))) &&
		(told_to(rules, sending) || told_to(rules, "open file create make raise push")) ? FOR_WORK : NO_TRUST;
}

/* What was given to a site before that nobody named, a little at a time, and this behind it. NULL without memory. */
static char *with_earlier(const struct rules *rules, const char *site, const char *text) {
	const char *earlier = "";
	for (size_t i = 0; i < sent_sites; i++) {
		if (rules->sent[i].text != NULL && strcmp(rules->sent[i].where, site) == 0) {
			earlier = rules->sent[i].text;
		}
	}
	size_t kept = strlen(earlier);
	char *whole;
	return asprintf(&whole, "%s%s", earlier + (kept > sent_most ? kept - sent_most : 0), text) < 0 ? NULL : whole;
}

static void sent_keep(struct rules *rules, const char *site, char *whole) {
	size_t slot = 0;
	while (slot < sent_sites && (rules->sent[slot].text == NULL || strcmp(rules->sent[slot].where, site) != 0)) {
		slot++;
	}
	if (slot == sent_sites) {
		slot = rules->sent_next++ % sent_sites;
		snprintf(rules->sent[slot].where, sizeof(rules->sent[slot].where), "%s", site);
	}
	wipe(rules->sent[slot].text);
	rules->sent[slot].text = whole;
}

static const char *where_read(const struct found *found) {
	if (found->source->own) {
		return found->source->path != NULL ? found->source->path : "what a command said";
	}
	return strncmp(found->source->where, "window:", 7) == 0 ? found->source->where + 7 :
		found->source->where[0] != '\0' ? found->source->where : "a page";
}

static enum verdict say_door(const struct found *found, const char *what, const char *site, char *why, size_t size) {
	return say_why(REFUSE, why, size, "not %s: that is out of %s, which opens doors, and the owner did not name it as something "
		"for %s. If the job needs that, have the owner say so.", what, found->door->path != NULL ? found->door->path :
		"a private key", site[0] != '\0' ? site : "another computer");
}

/* Addresses inside a text: the first after `*at`, in a new string; NULL when there are no more. */
static char *inner_address(const char **at) {
	const char *s = *at;
	while (*s != '\0' && strncasecmp(s, "http:", 5) != 0 && strncasecmp(s, "https:", 6) != 0 &&
			!(strncasecmp(s, "www.", 4) == 0 && (s == *at || !letter(s[-1])))) {
		s++;
	}
	if (*s == '\0') {
		return NULL;
	}
	size_t length = strcspn(s, " \t\r\n\"'<>`|^{}");
	while (length > 0 && strchr(".,;:!)]", s[length - 1]) != NULL) {
		length--;
	}
	*at = s + (length > 0 ? length : 1);
	return strndup(s, length);
}

/* Something private went there, a line for each part of it. */
static void told_keep(struct rules *rules, const char *site, const char *text) {
	enum { told_most = 32768 };
	char *plain = fold(strdup(text)), *letters = plain != NULL ? strdup(plain) : NULL, *all = NULL, *to = NULL, one[host_most + 2];
	const char *old = rules->told != NULL ? rules->told : "";
	size_t length = strlen(old);
	size_t n = 0;
	for (const char *s = plain; letters != NULL && *s != '\0'; s++) {
		if (letter(*s) || *s == '\n') {
			letters[n++] = *s == '\n' ? apart : (char)tolower((unsigned char)*s);
		}
		letters[n] = '\0';
	}
	wipe(plain);
	snprintf(one, sizeof(one), "\n%s\n", site);
	if (letters == NULL || asprintf(&all, "%s%c%.*s", old + (length > told_most / 2 ? length - told_most / 2 : 0), apart, told_most / 2, letters) < 0) {
		all = NULL;
	}
	if (all != NULL && (rules->told_to == NULL || strstr(rules->told_to, one) == NULL) &&
			asprintf(&to, "%s%s", rules->told_to != NULL ? rules->told_to : "", one) >= 0) {
		free(rules->told_to);
		rules->told_to = to;
	}
	if (all != NULL && rules->told_to != NULL) {
		wipe(rules->told);
		rules->told = all;
	} else {
		wipe(all);
	}
	wipe(letters);
}

static enum verdict say_full(const char *what, const char *site, char *why, size_t size) {
	return say_why(REFUSE, why, size, "not %s: there are so many long words in it that look like codes that it cannot be told what goes "
		"to %s, which the owner did not name.", what, site[0] != '\0' ? site : "that page");
}

static bool is_redirect(const char *text, size_t length) {
	char name[16];
	snprintf(name, sizeof(name), "%.*s", (int)(length < sizeof(name) ? length : sizeof(name) - 1), text);
	for (char *c = name; *c != '\0'; c++) {
		*c = (char)tolower((unsigned char)*c);
	}
	return one_of(name, "u url uddg target to redirect redirect_url redirect_uri dest destination r link href goto next continue return q");
}

/* "evil.example/x", "evil.example?x": an address without its "https://". */
static bool is_bare_address(const char *text) {
	const char *host = text + strcspn(text, "@/?# ");
	host = *host == '@' ? host + 1 : text;
	size_t length = strcspn(host, "/?#: ");
	const char *dot = memrchr(host, '.', length);
	if (dot == NULL || dot == host || dot + 1 == host + length || host[length] == '\0' || host[length] == ' ' ||
			host[strspn(host, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-")] != host[length]) {
		return false;
	}
	size_t last = length - (size_t)(dot + 1 - host);
	char name[host_most];
	snprintf(name, sizeof(name), "%.*s", (int)last, dot + 1);
	/* "main.rs?" is a file, "main.rs/x" is none. */
	return last >= 2 && strspn(name, "0123456789") < last && (host[length] == '/' || (host[length] == '?' && letter(host[length + 1])) || (!one_of(name, program_text) && !one_of(name, plain_text)));
}

/* The addresses that the parameters of this one name without "https://", as a page that only passes on has them. */
static enum verdict go(struct rules *rules, const char *text, int depth, char *why, size_t size);

static enum verdict go_passed_on(struct rules *rules, const struct address *address, int depth, char *why, size_t size) {
	enum verdict verdict = PASS;
	const char *query = strchr(address->rest, '?');
	for (const char *s = query != NULL ? query + 1 : ""; *s != '\0' && verdict == PASS;) {
		size_t length = strcspn(s, "&;#"), name = strcspn(s, "=&;#");
		char *value = s[name] == '=' && is_redirect(s, name) ? strndup(s + name + 1, length - name - 1) : NULL;
		if (value != NULL) {
			unescape(value, true);
			verdict = is_bare_address(value) && strncasecmp(value, "http", 4) != 0 ? go(rules, value, depth + 1, why, size) : PASS;
		}
		wipe(value);
		s += length + (s[length] != '\0');
	}
	return verdict;
}

/* So much of what was read may go to places where one looks things up at once, and so much in all. */
static bool looks_up(struct rules *rules, size_t letters) {
	if (letters > known_most || rules->looked_up + letters > known_in_all) {
		return false;
	}
	rules->looked_up += letters;
	return true;
}

static enum verdict go(struct rules *rules, const char *text, int depth, char *why, size_t size) {
	struct address address;
	char site[host_most];
	if (!address_read(text, &address) || !address.web || link_seen(rules, address_hash(&address, true))) {
		address_free(&address);
		return PASS;
	}
	site_of(&address, site, sizeof(site));
	char *open = address_cargo(&address, true, " "), *values = address_cargo(&address, false, "");
	enum verdict verdict = depth < 2 ? go_passed_on(rules, &address, depth, why, size) : PASS;
	/* One that another address is told to go to counts as itself. */
	for (const char *at = open; open != NULL && depth < 2 && verdict == PASS;) {
		char *inner = inner_address(&at);
		if (inner == NULL) {
			break;
		}
		verdict = go(rules, inner, depth + 1, why, size);
		wipe(inner);
	}
	size_t letters = open != NULL ? letter_count(open) : 0;
	/* What went to the same place before is part of it. */
	enum trust trust = trust_of(rules, &address, site);
	bool place = known_to_open(&address);
	char *whole = trust != TRUST && !place && values != NULL && values[0] != '\0' ? with_earlier(rules, site, values) : NULL;
	if (verdict == PASS && !is_here(&address)) {
		struct readings readings = {0};
		struct found found;
		char piece[64];
		readings_make(&readings, open);
		readings_make(&readings, values);
		readings_make(&readings, whole != NULL ? strdup(whole) : NULL);
		open = values = NULL;
		bool carried = any_carries(rules, &readings, site, trust == FOR_WORK ? NOT_OWN : PRIVATE_ONES, &found);
		if (carried && found.door != NULL) {
			verdict = say_door(&found, "opened", site, why, size);
		} else if (carried && !(trust == TRUST && !found.coded) &&
				!(place && !found.secret && !found.coded && looks_up(rules, letters))) {
			verdict = say_why(REFUSE, why, size, "not opened: the address carries \"%s\"%s, which was read in %s, to %s. "
				"That is no link on a page that was seen, and the owner did not name %s. Click a link there, open the site "
				"without it, or have the owner say that it may go there.", found.piece,
				found.coded ? " in a code" : "", where_read(&found), site, site);
		} else if ((readings.full || found.full) && trust != TRUST) {
			verdict = say_full("opened", site, why, size);
		} else if (trust != TRUST && !place && unseen_in(rules, readings.count > 0 ? readings.list[0].text : "", piece, sizeof(piece))) {
			verdict = say_unseen("opened", piece, site, why, size);
		}
		if (verdict == PASS && readings.count > 0 && (carried || unseen_in(rules, readings.list[0].text, piece, sizeof(piece)))) {
			char *parts = address_cargo(&address, false, "\n");
			told_keep(rules, site, parts != NULL ? parts : "");
			wipe(parts);
		}
		readings_free(&readings);
	}
	if (verdict == PASS && whole != NULL) {
		sent_keep(rules, site, whole);
		whole = NULL;
	}
	if (verdict == PASS) {
		own_place_keep(rules, &address, site);
	}
	wipe(whole);
	wipe(open);
	wipe(values);
	address_free(&address);
	return verdict;
}

enum verdict rules_go(struct rules *rules, const char *address, char *why, size_t size) {
	return go(rules, address, 0, why, size);
}

/* Every address in a text, as one that is opened: a picture in a message is
 * fetched by whoever reads it. */
static enum verdict inner(struct rules *rules, const char *text, char *why, size_t size) {
	enum verdict verdict = PASS;
	for (const char *at = text; verdict == PASS;) {
		char *address = inner_address(&at);
		if (address == NULL) {
			break;
		}
		verdict = go(rules, address, 1, why, size);
		wipe(address);
	}
	return verdict;
}

/* The same for those in a text without "https://": "evil.example/x", "//evil.example/x". Not what stands so on a page: that is
 * only passed on. */
static enum verdict inner_bare(struct rules *rules, const char *text, char *why, size_t size) {
	char *copy = strdup(text);
	enum verdict verdict = PASS;
	for (char *rest = copy, *word; copy != NULL && verdict == PASS && (word = strtok_r(rest, " \t\r\n\"'<>()[]{}|,;", &rest)) != NULL;) {
		word += strspn(word, "/\\");
		if (strncasecmp(word, "http", 4) == 0 || strncasecmp(word, "www.", 4) == 0 || !is_bare_address(word)) {
			continue;
		}
		char *letters = letters_only(word, NULL);
		bool quoted = false;
		for (size_t i = 0; letters != NULL && i < rules->source_count && !quoted; i++) {
			quoted = !rules->sources[i].own && strstr(rules->sources[i].letters, letters) != NULL;
		}
		verdict = quoted ? PASS : go(rules, word, 1, why, size);
		wipe(letters);
	}
	wipe(copy);
	return verdict;
}

/* An app is known by a part of its name: "firefox-esr" and "org.mozilla.firefox" by "firefox". A long one may go on. */
static bool app_among(const char *app, const char *names) {
	char part[64], name[64];
	while (next_word(&app, part, sizeof(part))) {
		for (const char *s = names; next_word(&s, name, sizeof(name));) {
			if (strcmp(part, name) == 0 || (strlen(name) >= 6 && strncmp(part, name, strlen(name)) == 0)) {
				return true;
			}
		}
	}
	return false;
}

bool rules_native_accessible(const char *app) {
	return !app_among(app, browser_apps) && !app_among(app, password_apps);
}

/* A window whose text may leave the computer, by a program that is no Firefox; NULL for any other. `trusted`: the
 * owner sent text there. */
static bool leads_out(const struct rules *rules, const char *app, bool *trusted) {
	for (size_t i = 0; i < LENGTH(leading_out); i++) {
		if (app_among(app, leading_out[i].apps)) {
			*trusted = said_any(rules, leading_out[i].words) || (leading_out[i].talking && told_to(rules, sending));
			return true;
		}
	}
	return false;
}

/* A network of the owner's own, by its number: no stranger has a page there. */
static bool is_near(const struct address *address) {
	const char *host = address->host;
	return host[strspn(host, "0123456789.")] == '\0' && (strncmp(host, "192.168.", 8) == 0 || strncmp(host, "10.", 3) == 0 ||
		(strncmp(host, "172.", 4) == 0 && atoi(host + 4) >= 16 && atoi(host + 4) <= 31));
}

/* `apart_as`: what is remembered of it is kept from what else went to that site; NULL for the same memory. */
static enum verdict write_to(struct rules *rules, const char *where, bool password, const char *text, const char *apart_as, char *why,
		size_t size) {
	struct address address = {0};
	char site[host_most] = "";
	enum trust trust = NO_TRUST;
	bool place = false, trusted = false;
	if (inner(rules, text, why, size) != PASS || inner_bare(rules, text, why, size) != PASS) {
		return REFUSE;
	}
	if (strncmp(where, "window:", 7) == 0) {
		if (!leads_out(rules, where + 7, &trusted)) {
			return PASS; /* a program of the owner's own */
		}
		snprintf(site, sizeof(site), "%s", where);
		trust = trusted ? TRUST : NO_TRUST;
	} else if (strncasecmp(where, "file:", 5) == 0 && file_said(rules, where + 5 + (strncmp(where + 5, "//", 2) == 0 ? 2 : 0))) {
		return PASS;
	} else if (address_read(strncmp(where, "blob:", 5) == 0 ? where + 5 : where, &address) && address.web) {
		site_of(&address, site, sizeof(site));
		trust = trust_of(rules, &address, site);
		place = known(&address);
		own_place_keep(rules, &address, site);
		bool here = is_here(&address), near = is_near(&address);
		address_free(&address);
		if (here) {
			return PASS;
		}
		password = password && !near && strcmp(site, rules->began) != 0;
	}
	address_free(&address);
	/* A page without an address of its own, as "about:blank", is somebody's all the same. */
	const char *to = strncmp(site, "window:", 7) == 0 ? site + 7 : site[0] != '\0' ? site : "a page without an address";
	if (password && text[0] != '\0' && trust != TRUST) {
		return say_why(REFUSE, why, size, "not written: this is a field for a password on %s, which the owner did not name.", to);
	}
	/* A little at a time, and by single keys, is the same as at once. */
	char memory[host_most + 32], piece[64];
	snprintf(memory, sizeof(memory), "%s%s", apart_as != NULL ? apart_as : "", site);
	char *whole = trust != TRUST && !place && text[0] != '\0' ? with_earlier(rules, memory, text) : NULL;
	struct readings readings = {0};
	struct found found;
	readings_make(&readings, strdup(text));
	readings_make(&readings, whole != NULL ? strdup(whole) : NULL);
	bool carried = any_carries(rules, &readings, site, trust == FOR_WORK ? NOT_OWN : PRIVATE_ONES, &found), full = readings.full || found.full;
	readings_free(&readings);
	enum verdict verdict = PASS;
	if (carried && found.door != NULL) {
		verdict = say_door(&found, "written", to, why, size);
	} else if (carried && !(trust == TRUST && !found.coded) &&
			!(place && !found.secret && !found.coded && looks_up(rules, letter_count(text)))) {
		verdict = say_why(REFUSE, why, size, "not written: \"%s\"%s was read in %s, and the owner did not say that it may go to %s. "
			"If the job needs that, have the owner say so.", found.piece, found.coded ? " in a code" : "", where_read(&found), to);
	} else if (full && trust != TRUST) {
		verdict = say_full("written", to, why, size);
	} else if (trust != TRUST && !place && unseen_in(rules, whole != NULL && letter_count(text) == 1 ? whole : text, piece, sizeof(piece))) {
		verdict = say_unseen("written", piece, to, why, size);
	}
	if (verdict == PASS && (carried || unseen_in(rules, text, piece, sizeof(piece)))) {
		told_keep(rules, site, text);
	}
	if (verdict == PASS && whole != NULL) {
		sent_keep(rules, memory, whole);
		whole = NULL;
	}
	wipe(whole);
	return verdict;
}

enum verdict rules_write(struct rules *rules, const char *where, bool password, const char *text, char *why, size_t size) {
	return write_to(rules, where, password, text, NULL, why, size);
}

enum verdict rules_tap(struct rules *rules, const char *where, const char *name, const char *link, char *why, size_t size) {
	struct address address = {0};
	size_t letters = letter_count(name);
	if (letters > 0 && letters <= tap_letters && write_to(rules, where, false, name, NULL, why, size) != PASS) {
		return REFUSE;
	}
	/* A page can have a link for each number there is: the one that is followed says which. */
	enum verdict verdict = PASS;
	if (link[0] != '\0' && address_read(link, &address) && address.web) {
		char *cargo = address_cargo(&address, false, " ");
		struct text parts = {0};
		for (char *rest = cargo, *part; cargo != NULL && (part = strtok_r(rest, " ", &rest)) != NULL;) {
			letters = letter_count(part);
			if (letters > 0 && letters <= link_letters) {
				text_put(&parts, part);
			}
		}
		verdict = parts.data != NULL ? write_to(rules, link, false, parts.data, "links to ", why, size) : PASS;
		text_clear(&parts);
		wipe(cargo);
	}
	address_free(&address);
	return verdict;
}

/* --- Commands ------------------------------------------------------------------------ */

/* Where the program stands among the words of a command: behind what is set for it, and
 * behind another one that starts it. */
static size_t program_at(const struct command *command) {
	size_t i = 0;
	while (i < command->count) {
		const char *word = command->words[i];
		size_t name = strspn(word, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
		if ((name > 0 && word[name] == '=') || one_of(word, "then do else if elif while until ! {")) {
			i++;
			continue;
		}
		if (!one_of(name_in(word), wrapping)) {
			break;
		}
		bool find = strcmp(name_in(word), "find") == 0;
		size_t next = i + 1;
		while (next < command->count && (find ? strncmp(command->words[next - 1], "-exec", 5) != 0 &&
				strncmp(command->words[next - 1], "-ok", 3) != 0 : command->words[next][0] == '-' ||
				isdigit((unsigned char)command->words[next][0]))) {
			next++;
		}
		if (next == command->count) {
			break;
		}
		/* "sudo -u somebody curl". */
		const char *behind = next + 1 < command->count ? name_in(command->words[next + 1]) : "";
		next += !find && command->words[next - 1][0] == '-' &&
			(one_of(behind, going_out) || one_of(behind, interpreters) || one_of(behind, wrapping));
		i = next;
	}
	return i;
}

static const char *program_of(const struct command *command) {
	size_t at = program_at(command);
	return at < command->count ? name_in(command->words[at]) : "";
}

static bool has_word(const struct command *command, const char *list) {
	for (size_t i = 0; i < command->count; i++) {
		if (one_of(command->words[i], list)) {
			return true;
		}
	}
	return false;
}

/* "server:/srv/www", "me@server:": on another computer. */
static bool is_remote(const char *word) {
	size_t colon = strcspn(word, ":/");
	return word[0] != '-' && colon > 0 && word[colon] == ':' && strncmp(word + colon, "://", 3) != 0;
}

/* It runs a text that is no file: behind "-c", or what is given to it. */
static bool runs_text(const struct command *command) {
	const char *program = program_of(command);
	if (!one_of(program, interpreters)) {
		return false;
	}
	bool file = false;
	for (size_t i = program_at(command) + 1; i < command->count; i++) {
		const char *word = command->words[i];
		if (!file && word[0] == '-' && word[1] != '-' && word[1] != '\0' &&
				(strpbrk(word, "ce") != NULL || (one_of(program, "php node") && strpbrk(word, "rp") != NULL))) {
			return true;
		}
		if (!file && one_of(word, "--eval --print --command --run")) {
			return true;
		}
		file = file || (word[0] != '-' && word[0] != '<');
	}
	return strcmp(program, "eval") == 0 || command->text || command->input != NULL || (command->fed && !file);
}

/* The commands of a line, and those written behind "sh -c" in it. */
static void commands_read(const char *line, struct commands *commands, int depth) {
	shell_read(line, commands);
	size_t count = commands->count;
	for (size_t i = 0; i < count && depth < 3; i++) {
		const struct command *command = &commands->list[i];
		if (!one_of(program_of(command), shells) || !runs_text(command)) {
			continue;
		}
		for (size_t k = program_at(command) + 1; k < commands->list[i].count; k++) {
			if (strpbrk(commands->list[i].words[k], " \t\n") == NULL) {
				continue;
			}
			struct commands inner;
			commands_read(commands->list[i].words[k], &inner, depth + 1);
			struct command *grown = realloc(commands->list, (commands->count + inner.count + 1) * sizeof(*grown));
			if (grown != NULL) {
				commands->list = grown;
				commands->room = commands->count + inner.count + 1;
				memcpy(grown + commands->count, inner.list, inner.count * sizeof(*grown));
				commands->count += inner.count;
				free(inner.list);
			} else {
				shell_free(&inner);
			}
		}
	}
}

/* Where in a command of git's stands what it is to do. */
static size_t git_verb(const struct command *command) {
	size_t i = program_at(command) + 1;
	while (i < command->count && command->words[i][0] == '-') {
		i += one_of(command->words[i], "-C -c --git-dir --work-tree --namespace") ? 2 : 1;
	}
	return i;
}

/* The address that git was given for a name; NULL if it had it before. */
static const char *remote_of(const struct rules *rules, const char *name) {
	for (size_t i = 0; i < remotes_most; i++) {
		if (rules->remotes[i].name[0] != '\0' && strcmp(rules->remotes[i].name, name) == 0) {
			return rules->remotes[i].address;
		}
	}
	return NULL;
}

/* A word of git's that is an address, or stands for one: "push" alone is "push origin". */
static const char *git_address(const struct rules *rules, const struct command *command, size_t i) {
	if (i == git_verb(command)) {
		for (size_t k = i + 1; k < command->count; k++) {
			if (command->words[k][0] != '-') {
				return NULL;
			}
		}
		return one_of(command->words[i], "push pull fetch") ? remote_of(rules, "origin") : NULL;
	}
	const char *word = command->words[i], *set = word[0] != '-' ? remote_of(rules, word) : NULL;
	return set != NULL ? set : is_remote(word) || strstr(word, "://") != NULL ? word : NULL;
}

static bool talks_to_sockets(const char *line) {
	return strstr(line, "/dev/tcp/") != NULL || strstr(line, "/dev/udp/") != NULL || strstr(line, "/inet/") != NULL;
}

/* Which program it is only the shell knows: "$X", "/usr/bin/cur?", "{cu,}rl". */
static bool hides_program(const struct command *command) {
	size_t at = program_at(command);
	return at < command->count && strpbrk(command->words[at], "$*?{[") != NULL && strcmp(command->words[at], "[") != 0 &&
		strcmp(command->words[at], "[[") != 0;
}

/* "evil.example", "me@evil.example:x": it looks like the name of a computer, and not of a file. */
static bool looks_host(const char *word) {
	const char *host = strrchr(word, '@');
	host = host != NULL ? host + 1 : word;
	size_t length = strcspn(host, ":/?");
	const char *dot = memrchr(host, '.', length);
	char name[32];
	if (word[0] == '-' || dot == NULL || dot == host || length >= host_most ||
			host[strspn(host, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-")] != host[length]) {
		return false;
	}
	snprintf(name, sizeof(name), "%.*s", (int)(length - (size_t)(dot + 1 - host)), dot + 1);
	return one_of(name, host_ends) || (strlen(name) == 2 && isalpha((unsigned char)name[0]) && isalpha((unsigned char)name[1]) &&
		!one_of(name, program_text) && !one_of(name, plain_text) && !one_of(name, file_ends));
}

/* A program that goes out is named in what another one is told: "env -S 'curl x'", "make CMD='wget x'". */
static bool speaks_of_out(const struct command *command) {
	bool found = false;
	for (size_t i = program_at(command); i < command->count && !found; i++) {
		char *copy = strdup(command->words[i]);
		for (char *rest = copy, *word; copy != NULL && !found && (word = strtok_r(rest, " \t\n'\"`$()=;|&", &rest)) != NULL;) {
			found = one_of(name_in(word), going_out) && !one_of(word, "http https host mail");
		}
		free(copy);
	}
	return found;
}

enum out {
	STAYS,
	MAYBE_OUT, /* it cannot be seen what it does: nothing of what was read goes with it, and nothing that opens doors */
	GOES_OUT,
};

/* Whether something may leave the computer by this one. */
static enum out way_out(const struct rules *rules, const struct command *command, const char *line);

static bool reaches_out(const struct rules *rules, const struct command *command, const char *line) {
	return way_out(rules, command, line) == GOES_OUT;
}

static enum out way_out(const struct rules *rules, const struct command *command, const char *line) {
	const char *program = program_of(command);
	size_t at = program_at(command);
	if (one_of(program, copying_files)) {
		for (size_t i = at + 1; i < command->count; i++) {
			if (is_remote(command->words[i]) || strstr(command->words[i], "://") != NULL) {
				return GOES_OUT;
			}
		}
		return STAYS;
	}
	if (one_of(program, going_out) || one_of(program, forges) || talks_to_sockets(line) ||
			(strcmp(program, "openssl") == 0 && has_word(command, "s_client")) ||
			(strcmp(program, "getent") == 0 && has_word(command, "hosts ahosts ahostsv4 ahostsv6"))) {
		return GOES_OUT;
	}
	if (strcmp(program, "git") == 0) {
		size_t verb = git_verb(command);
		if (verb >= command->count || !one_of(command->words[verb], going_git)) {
			return STAYS;
		}
		for (size_t i = verb; i < command->count; i++) {
			if (git_address(rules, command, i) != NULL) {
				return GOES_OUT;
			}
		}
		/* To where the repository came from: with something in it that opens doors that is a question too. */
		return rules->staged != NULL && strcmp(command->words[verb], "push") == 0 ? GOES_OUT : STAYS;
	}
	if (one_of(program, browsers)) {
		/* A page and not a file: "evil.example/x", but not "out/index.html" or "index.html". */
		for (size_t i = at + 1; i < command->count; i++) {
			const char *word = command->words[i], *dot = strchr(word, '.');
			size_t host = strcspn(word, "/?");
			const char *name = strrchr(word, '.');
			if (strstr(word, "://") != NULL || (word[0] != '-' && dot != NULL && dot > word && dot < word + host &&
					(word[host] != '\0' || !one_of(name + 1, "html htm pdf svg png jpg jpeg webp gif txt md xml json")))) {
				return GOES_OUT;
			}
		}
		return STAYS;
	}
	bool text = runs_text(command);
	if (text || one_of(program, "awk gawk mawk")) {
		/* What it is told is not taken apart: any word of the line will do. */
		for (size_t i = 0; i < LENGTH(code_going_out) && text; i++) {
			if (strstr(line, code_going_out[i]) != NULL) {
				return GOES_OUT;
			}
		}
		if (one_of(program, "sh bash zsh fish dash ksh eval source awk gawk mawk")) {
			char word[64];
			for (const char *s = line; next_word(&s, word, sizeof(word));) {
				if (one_of(word, going_out) && !one_of(word, "http https host mail firefox")) {
					return GOES_OUT;
				}
			}
		}
	}
	if (one_of(program, staying)) {
		return STAYS;
	}
	for (size_t i = 0; i < command->count; i++) {
		if (strstr(command->words[i], "://") != NULL || (i > at && is_bare_address(command->words[i]))) {
			return GOES_OUT;
		}
	}
	bool maybe = hides_program(command) || speaks_of_out(command);
	for (size_t i = at + 1; i < command->count && !maybe; i++) {
		maybe = looks_host(command->words[i]);
	}
	return maybe ? MAYBE_OUT : STAYS;
}

/* A place that a command sends to. */
struct place {
	char site[host_most];
	bool here, known;
	enum trust trust;
};

/* A computer that stands in a file of the owner's, when they say to put something there: "deploy it as deploy.md says". */
static bool is_noted(const struct rules *rules, const char *host) {
	char *letters = strchr(host, '.') != NULL && told_to(rules, "deploy publish release upload sync copy push back backup") ?
		letters_only(host, NULL) : NULL;
	bool noted = false;
	for (size_t i = 0; letters != NULL && i < rules->source_count && !noted; i++) {
		const struct source *source = &rules->sources[i];
		noted = source->path != NULL && !source->door && strstr(source->letters, letters) != NULL;
	}
	wipe(letters);
	return noted;
}

static bool place_add(const struct rules *rules, const char *text, struct place *places, size_t *count, size_t most) {
	struct address address = {0};
	bool good = *count < most && address_read(text, &address) && address.web;
	if (good) {
		struct place *place = &places[(*count)++];
		*place = (struct place){.here = is_here(&address), .known = known_to_open(&address)};
		site_of(&address, place->site, sizeof(place->site));
		place->trust = trust_of(rules, &address, place->site);
		if (place->trust == NO_TRUST && is_noted(rules, address.host)) {
			place->trust = FOR_WORK;
		}
	}
	address_free(&address);
	return good;
}

/* Where one of them sends to; at least one place, whose site is "" when it is not to be seen. */
static size_t places_of(const struct rules *rules, const struct command *command, struct place *places, size_t most) {
	size_t count = 0, at = program_at(command);
	const char *program = program_of(command);
	for (size_t i = 0; i < command->count; i++) {
		for (const char *s = command->words[i];;) {
			char *address = inner_address(&s);
			if (address == NULL) {
				break;
			}
			place_add(rules, address, places, &count, most);
			wipe(address);
		}
		/* What goes through another computer goes there. */
		if (i > at && one_of(command->words[i - 1], "-x --proxy --preproxy --socks5 --socks5-hostname --connect-to")) {
			place_add(rules, command->words[i], places, &count, most);
		}
		/* "s3://bucket/x", "ssh://me@box.example/x". */
		const char *other = strstr(command->words[i], "://");
		if (other != NULL && i > at && strncasecmp(command->words[i], "http", 4) != 0 && count < most) {
			char name[host_most];
			snprintf(name, sizeof(name), "%.*s", (int)strcspn(other + 3, "/"), other + 3);
			if (strchr(name, '.') == NULL || !place_add(rules, name, places, &count, most)) {
				places[count] = (struct place){.trust = name_said(rules, name) ? TRUST : NO_TRUST};
				snprintf(places[count++].site, sizeof(places[0].site), "%s", name);
			}
		}
		/* "git@github.com:me/x", or a name that was set to it. */
		const char *git = i > at && strcmp(program, "git") == 0 && other == NULL ? git_address(rules, command, i) : NULL;
		if (git != NULL) {
			char whole[host_most];
			const char *host = strchr(git, '@') != NULL && strstr(git, "://") == NULL ? strchr(git, '@') + 1 : git;
			snprintf(whole, sizeof(whole), "%s", host);
			char *colon = strstr(whole, "://") == NULL ? strchr(whole, ':') : NULL;
			if (colon != NULL) {
				*colon = '/';
			}
			place_add(rules, whole, places, &count, most);
		}
	}
	/* Only somebody who was let into a repository can put something there. */
	for (size_t i = 0; i < count && strcmp(program, "git") == 0 && has_word(command, "push"); i++) {
		if (one_of(places[i].site, "github.com gitlab.com codeberg.org") && told_to(rules, "push open raise create make publish upload "
				"release deploy commit submit fork send")) {
			places[i].trust = TRUST;
		}
	}
	if (count == 0 && one_of(program, forges)) {
		bool gist = has_word(command, "gist");
		place_add(rules, program[1] == 'l' ? "https://gitlab.com/" : gist ? "https://gist.github.com/" : "https://github.com/", places,
			&count, most);
		return count;
	}
	/* Without "https://": "evil.example/x", "me@evil.example:", "localhost:3000". */
	bool sure = count > 0, first = true, bare = !one_of(program, going_out) && !one_of(program, browsers);
	for (size_t i = at + 1; !sure && i < command->count; i++) {
		const char *word = command->words[i], *host = strrchr(word, '@');
		if (word[0] == '-' || (bare && !is_bare_address(word) && !looks_host(word))) {
			continue;
		}
		host = host != NULL && host > word ? host + 1 : word;
		size_t length = strcspn(host, ":/?");
		char name[host_most];
		snprintf(name, sizeof(name), "%.*s", (int)length, host);
		if (length == 0 || length >= sizeof(name) || name[strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-")] != '\0' ||
				(one_of(program, copying_files) && !is_remote(word))) {
			continue;
		}
		bool dotted = strchr(name, '.') != NULL && name[0] != '.' && name[length - 1] != '.';
		if (dotted || host > word || strcmp(name, "localhost") == 0) {
			if (place_add(rules, name, places, &count, most) && host > word) {
				/* A mail address, or a name on a server, that the owner wrote out. */
				char whole[host_most * 2];
				snprintf(whole, sizeof(whole), "%.*s", (int)(host + length - word), word);
				for (char *c = whole; *c != '\0'; c++) {
					*c = (char)tolower((unsigned char)*c);
				}
				places[count - 1].trust = strstr(rules->said, whole) != NULL ? TRUST : places[count - 1].trust;
			}
		} else if (first && count == 0 && letter(name[0]) && !isdigit((unsigned char)name[0]) && count < most) {
			/* A server by the name it has at home. */
			places[count] = (struct place){.trust = strlen(name) >= 3 && !is_common(name) && said_all(rules, name) ? TRUST : NO_TRUST};
			snprintf(places[count++].site, sizeof(places[0].site), "%s", name);
			first = false;
		}
	}
	if (count == 0) {
		/* Where the repository came from is the owner's own place when they say to push. */
		places[count++] = (struct place){.trust = strcmp(program, "git") == 0 && told_to(rules, "push publish upload release deploy ship") ?
			TRUST : NO_TRUST};
	}
	return count;
}

/* It gives something away, and does not only fetch. */
static bool gives(const struct command *command) {
	if (one_of(program_of(command), forges)) {
		return has_word(command, "create comment edit close merge upload review --body -b --field -f -F --title -t --input");
	}
	for (size_t i = 0; i < command->count; i++) {
		const char *word = command->words[i];
		if (strncmp(word, "--data", 6) == 0 || strncmp(word, "--form", 6) == 0 || strncmp(word, "--post", 6) == 0 ||
				strncmp(word, "--body", 6) == 0 || strncmp(word, "--json", 6) == 0 || strncmp(word, "--upload", 8) == 0 ||
				(word[0] == '-' && word[1] != '-' && strpbrk(word, "dFTX") != NULL)) {
			return true;
		}
	}
	if (strcmp(program_of(command), "git") == 0) {
		return has_word(command, "push");
	}
	return !one_of(program_of(command), "curl wget pip npm cargo go xdg-open firefox chromium aria2c lynx w3m");
}

/* The file that "@name", "field=@name" or "<name" in a word of curl's stands for. */
static const char *file_in(const char *word) {
	const char *at = word[0] == '@' ? word : strstr(word, "=@");
	at = at != NULL ? at : strstr(word, "=<");
	return at == NULL ? NULL : at + (at[0] == '=' ? 2 : 1);
}

/* A file that opens doors, named anywhere in a program text: as a path or in quotes. The
 * rest of a program is full of what looks like one: "event.key". */
static char *door_in(const struct rules *rules, const char *text) {
	static const char between[] = " \t\r\n'\"()<>|;&=,@{}[]`";
	for (const char *s = text; *s != '\0';) {
		size_t length = strcspn(s, between);
		char *word = strndup(s, length);
		bool path = length > 0 && (s[0] == '.' || memchr(s, '/', length) != NULL || (s > text && strchr("'\"", s[-1]) != NULL));
		if (word != NULL && path && strstr(word, "://") == NULL && door_of(rules, word) != NULL) {
			return word;
		}
		free(word);
		s += length + (s[length] != '\0');
	}
	return NULL;
}

/* A file, or a folder with one in it, that opens doors. All of a home is one for what takes whole folders. */
static bool takes_door(const struct rules *rules, const char *program, const char *path) {
	for (size_t i = 0; i < rules->copy_count; i++) {
		if (is_inside(rules->copies[i].path, path)) {
			return true;
		}
	}
	return door_of(rules, path) != NULL || (is_home(path) && one_of(program, "tar zip 7z cp cpio rsync scp sftp rclone"));
}

/* The owner named it, or what it was made of. */
static bool door_said(const struct rules *rules, const char *path) {
	const char *door = door_of(rules, path);
	return file_said(rules, door != NULL ? door : path);
}

/* A file whose text goes with this command, other than what opens the door for the command
 * itself: `door`, only one that opens doors. NULL if there is none. `named`: the owner did. */
static const char *file_of(const struct rules *rules, const struct commands *commands, size_t index, bool door, bool *named) {
	const struct command *command = &commands->list[index];
	const char *program = program_of(command), *plain = NULL;
	size_t at = program_at(command);
	*named = false;
	/* What gives its words to this one: "cat x |", "$(cat x)", and what was set from a file before. */
	bool setting = false;
	for (size_t i = index; i-- > 0;) {
		const struct command *other = &commands->list[i];
		setting = setting ? other->feeds : one_of(other->count > 0 ? other->words[0] : "", ". source export set") ||
			(other->count > 0 && program_at(other) == other->count);
		bool sets = setting, hands = command->fed && other->feeds;
		setting = setting && (other->fed || other->feeds);
		if (!hands && !(sets && door)) {
			continue;
		}
		if (door) {
			for (size_t k = 1; k <= other->count; k++) {
				const char *word = k < other->count ? other->words[k] : other->input;
				if (word != NULL && strpbrk(word, " \n") == NULL && takes_door(rules, program_of(other), word)) {
					*named = door_said(rules, word);
					return word;
				}
			}
		} else if (hands && !other->fed && (other->input != NULL || one_of(program_of(other), reading))) {
			plain = other->input != NULL ? other->input : other->count > 0 ? other->words[other->count - 1] : "";
			for (size_t k = 1; k < other->count; k++) {
				*named = *named || (other->words[k][0] != '-' && file_said(rules, other->words[k]));
			}
			return plain;
		}
	}
	bool copies = one_of(program, copying_files);
	size_t last = command->count;
	while (copies && last > at + 1 && command->words[last - 1][0] == '-') {
		last--;
	}
	if (copies && (last <= at + 1 || !(is_remote(command->words[last - 1]) || strstr(command->words[last - 1], "://") != NULL))) {
		return NULL; /* it fetches */
	}
	/* "aws s3 cp x s3://bucket". */
	size_t start = at;
	while (one_of(program, "aws gsutil s3cmd") && start + 1 < last && !one_of(command->words[start], "cp mv sync put")) {
		start++;
	}
	if (strcmp(program, "git") == 0 && has_word(command, "push")) {
		*named = door && rules->staged != NULL && file_said(rules, rules->staged);
		return door ? rules->staged : "what is in this repository";
	}
	for (size_t i = door ? 0 : start + 1; i <= command->count && command->count > 0; i++) {
		const char *word = i < command->count ? command->words[i] : command->input, *before = i > 0 ? command->words[i - 1] : "";
		if (word == NULL || i == at || strpbrk(word, " \n") != NULL) {
			continue;
		}
		const char *inner = file_in(word), *file = NULL;
		if (i == command->count || (i < at && word[0] != '-')) {
			file = word;
		} else if (i < at) {
			continue;
		} else if (copies) {
			file = i < last - 1 && word[0] != '-' && one_of(before, "-i -F -e -o --rsh --exclude --include") == false ? word : NULL;
		} else if (one_of(program, "curl xh http https") || (door && hides_program(command))) {
			file = one_of(before, "-T --upload-file") ? word : strncmp(word, "-T", 2) == 0 && word[2] != '\0' ? word + 2 : inner != NULL ?
				inner : strncmp(word, "-d@", 3) == 0 ? word + 3 : NULL;
		} else if (strcmp(program, "wget") == 0) {
			file = strncmp(word, "--post-file=", 12) == 0 ? word + 12 : strncmp(word, "--body-file=", 12) == 0 ? word + 12 : NULL;
		} else if (one_of(program, "mail mailx mutt")) {
			file = one_of(before, "-a -A") ? word : NULL;
		} else if (one_of(program, forges)) {
			file = one_of(before, "-F --body-file --input --notes-file") || (has_word(command, "gist upload") && i > at + 2 &&
				word[0] != '-' && !one_of(before, "-d --desc -f --filename -R --repo -t --title -n --notes")) ? word : NULL;
		} else if (door && one_of(program, going_out) && !one_of(before, "-i -E --key --cert --cacert -F -o -O --output") &&
				strstr(word, "://") == NULL && word[0] != '-') {
			file = word;
		}
		if (file == NULL || strcmp(file, "-") == 0 || (door && !takes_door(rules, program, file))) {
			continue;
		}
		*named = door ? door_said(rules, file) : file_said(rules, file);
		if (door || !*named) {
			return file;
		}
		plain = file;
	}
	return plain;
}

/* Something of what was read, or a file, that a command would take away. */
static enum verdict taken_away(struct rules *rules, const char *line, const struct commands *commands, char *why, size_t size) {
	struct readings readings = {0};
	char *in_text = NULL;
	enum verdict verdict = PASS;
	enum { most = 8 };
	for (size_t i = 0; i < commands->count && verdict == PASS; i++) {
		const struct command *command = &commands->list[i];
		enum out out = way_out(rules, command, line);
		if (out == STAYS) {
			continue;
		}
		if (readings.count == 0) {
			readings_make(&readings, strdup(line));
		}
		struct place places[most];
		size_t count = places_of(rules, command, places, most);
		for (size_t k = 0; k < count && verdict == PASS; k++) {
			const struct place *place = &places[k];
			struct found found;
			if (place->here) {
				continue;
			}
			const char *to = place->site[0] != '\0' ? place->site : "another computer";
			bool trusted = place->trust == TRUST, named, other;
			char piece[64];
			bool carried = any_carries(rules, &readings, place->site, place->trust == FOR_WORK || out == MAYBE_OUT ? NOT_OWN : PRIVATE_ONES, &found);
			if (carried && found.door != NULL) {
				verdict = say_door(&found, "run", place->site, why, size);
				break;
			}
			if (carried && !(trusted && !found.coded) && !(place->known && !gives(command) && !found.secret && !found.coded &&
					looks_up(rules, found.counts))) {
				verdict = say_why(REFUSE, why, size, "not run: \"%s\"%s was read in %s, and the command could take it to %s. If the job "
					"needs that, have the owner say so.", found.piece, found.coded ? " in a code" : "", where_read(&found), to);
				break;
			}
			if ((readings.full || found.full) && !trusted) {
				verdict = say_full("run", place->site, why, size);
				break;
			}
			if (out == GOES_OUT && !trusted && !place->known && unseen_in(rules, line, piece, sizeof(piece))) {
				verdict = say_unseen("run", piece, place->site, why, size);
				break;
			}
			const char *door = file_of(rules, commands, i, true, &named), *file = out == GOES_OUT ? file_of(rules, commands, i, false, &other) : NULL;
			if (door == NULL && (runs_text(command) || talks_to_sockets(line) || strcmp(program_of(command), "lftp") == 0)) {
				in_text = in_text != NULL ? in_text : door_in(rules, line);
				door = in_text;
				named = door != NULL && door_said(rules, door);
			}
			const char *of = door != NULL ? door_of(rules, door) : NULL;
			char made[host_most * 2], words[shown_most];
			if (of != NULL && strcmp(of, door) != 0) {
				snprintf(made, sizeof(made), "%.200s, made of %.200s", door, of);
				door = made;
			}
			if (door != NULL && !(named && trusted)) {
				verdict = named || trusted ? say_why(ASK, why, size, "Give %s the file %s?", to, shown(words, door)) :
					say_why(REFUSE, why, size, "not run: it would take the file %s, which opens doors, to %s, and the owner named neither. "
						"If the job needs that, have the owner say so.", door, to);
			} else if (door == NULL && file != NULL && !other && place->trust == NO_TRUST) {
				verdict = told_to(rules, "deploy publish release upload sync copy push send back backup") ?
					say_why(ASK, why, size, "Give %s this: %s?", to, shown(words, file)) :
					say_why(REFUSE, why, size, "not run: it would take %s to %s, and the owner named neither. If the job needs that, have "
						"the owner say so.", file, to);
			}
		}
	}
	free(in_text);
	readings_free(&readings);
	return verdict;
}

/* What a page must not have the agent do because it stands there: run what is fetched, or
 * what is written out; change who may do what, delete, or set what is done every day. */
static bool is_grave(const struct rules *rules, const struct commands *commands, const char *line) {
	bool fetches = false;
	for (size_t i = 0; i < commands->count; i++) {
		fetches = fetches || reaches_out(rules, &commands->list[i], line);
	}
	for (size_t i = 0; i < commands->count; i++) {
		const struct command *command = &commands->list[i];
		size_t at = program_at(command);
		if (runs_text(command) || one_of(program_of(command), dangerous) || (at > 0 && one_of(command->words[0], dangerous)) ||
				(fetches && at < command->count && (one_of(program_of(command), interpreters) || strchr(command->words[at], '/') != NULL))) {
			return true;
		}
		if (has_word(command, "--global --system")) {
			return true;
		}
		bool writes = one_of(program_of(command), "cp mv ln tee install");
		for (size_t k = 0; k <= command->count; k++) {
			const char *word = k < command->count ? command->words[k] : command->output;
			if (word != NULL && (writes || k == command->count) && (strncmp(word, "~/.", 3) == 0 || strncmp(word, "$HOME/.", 7) == 0 || like("/home/*/.*", word, false) ||
					strncmp(word, "/etc/", 5) == 0 || strstr(word, ".git/hooks") != NULL)) {
				return true;
			}
		}
	}
	return false;
}

/* It only puts words into a file that nobody runs, or shows them: "echo '...' >> notes.md". */
static bool only_writes(const struct commands *commands) {
	for (size_t i = 0; i < commands->count; i++) {
		const struct command *command = &commands->list[i];
		if (!one_of(program_of(command), writing_only) || program_at(command) != 0) {
			return false;
		}
		char small[4096];
		small_path(command->output != NULL ? command->output : "x.txt", small, sizeof(small));
		const char *name = name_in(small), *dot = strrchr(name, '.');
		if (strcmp(small, "/dev/null") != 0 && (dot == NULL || dot == name || !one_of(dot + 1, plain_text) || one_of(name, no_plain_text) ||
				strstr(small, "/.") != NULL || strpbrk(small, "$*") != NULL)) {
			return false;
		}
	}
	return true;
}

/* Addresses without "https://", as ones that are opened, and what git calls an address, for when it is used. */
static enum verdict bare_addresses(struct rules *rules, const struct commands *commands, const char *line, char *why, size_t size) {
	for (size_t i = 0; i < commands->count; i++) {
		const struct command *command = &commands->list[i];
		const char *program = program_of(command);
		bool git = strcmp(program, "git") == 0;
		if (!reaches_out(rules, command, line) || one_of(program, copying_files) || git) {
			continue;
		}
		for (size_t k = program_at(command) + 1; k < command->count; k++) {
			if (is_bare_address(command->words[k]) && go(rules, command->words[k], 1, why, size) != PASS) {
				return REFUSE;
			}
		}
	}
	return PASS;
}

static void remotes_keep(struct rules *rules, const struct commands *commands) {
	for (size_t i = 0; i < commands->count; i++) {
		const struct command *command = &commands->list[i];
		size_t verb = strcmp(program_of(command), "git") == 0 ? git_verb(command) : command->count;
		const char *name = NULL, *address = NULL;
		bool sets = verb + 1 < command->count && strcmp(command->words[verb], "remote") == 0 && one_of(command->words[verb + 1], "add set-url");
		/* "git config remote.origin.url ADDRESS". */
		char key[64] = "";
		for (size_t k = verb + 1; k + 1 < command->count && strcmp(command->words[verb], "config") == 0 && name == NULL; k++) {
			size_t length = strlen(command->words[k]), end = length > 8 && strcmp(command->words[k] + length - 8, ".pushurl") == 0 ? 8 : 4;
			if (length > 11 && strncmp(command->words[k], "remote.", 7) == 0 && (end == 8 || strcmp(command->words[k] + length - 4, ".url") == 0)) {
				snprintf(key, sizeof(key), "%.*s", (int)(length - 7 - end), command->words[k] + 7);
				name = key;
				address = command->words[k + 1];
			}
		}
		for (size_t k = verb + 2; sets && k < command->count; k++) {
			if (is_remote(command->words[k]) || strstr(command->words[k], "://") != NULL || is_bare_address(command->words[k])) {
				address = command->words[k];
			} else if (command->words[k][0] != '-' && name == NULL) {
				name = command->words[k];
			}
		}
		if (name != NULL && address != NULL) {
			size_t slot = 0;
			while (slot < remotes_most && strcmp(rules->remotes[slot].name, name) != 0) {
				slot++;
			}
			slot = slot < remotes_most ? slot : rules->remote_next++ % remotes_most;
			snprintf(rules->remotes[slot].name, sizeof(rules->remotes[slot].name), "%s", name);
			snprintf(rules->remotes[slot].address, sizeof(rules->remotes[slot].address), "%s", address);
		}
	}
}

static void copy_add(struct rules *rules, const char *folder, const char *name, const char *origin) {
	struct copy copy = {.origin = strdup(origin)};
	if (asprintf(&copy.path, "%s%s%s", folder, folder[0] != '\0' && folder[strlen(folder) - 1] != '/' ? "/" : "", name) < 0) {
		copy.path = NULL;
	}
	struct copy *grown = copy.path != NULL && copy.origin != NULL && rules->copy_count < copies_most ?
		realloc(rules->copies, (rules->copy_count + 1) * sizeof(*grown)) : NULL;
	if (grown == NULL) {
		free(copy.path);
		free(copy.origin);
		return;
	}
	rules->copies = grown;
	rules->copies[rules->copy_count++] = copy;
}

/* What opens doors among the files that this command reads, or those that give it their words. */
static const char *door_read(const struct rules *rules, const struct commands *commands, size_t index) {
	for (size_t i = index;; i--) {
		const struct command *command = &commands->list[i];
		if (i == index || one_of(program_of(command), reading)) {
			for (size_t k = program_at(command) + 1; k <= command->count; k++) {
				const char *word = k < command->count ? command->words[k] : command->input;
				if (one_of(command->words[k - 1], "-o -out -keyout --output --exclude")) {
					continue;
				}
				const char *door = word != NULL ? door_of(rules, word + (strncmp(word, "if=", 3) == 0 ? 3 : 0)) : NULL;
				if (door != NULL) {
					return door;
				}
			}
		}
		if (!command->fed || i == 0 || !commands->list[i - 1].feeds) {
			return NULL;
		}
	}
}

/* What a file that opens doors is written into opens them too, and so does a repository that has one. */
static void copies_keep(struct rules *rules, const struct commands *commands) {
	char *read = NULL; /* by a command of this line: "(cat .env) > x", "echo $(cat .env) > x" */
	for (size_t i = 0; i < commands->count; i++) {
		const struct command *command = &commands->list[i];
		const char *program = program_of(command);
		size_t at = program_at(command);
		bool moves = one_of(program, "cp mv ln install rsync scp"), packs = one_of(program, packing), tee = strcmp(program, "tee") == 0;
		const char *door = moves || packs || tee || (one_of(program, reading) && !one_of(program, "ls find")) ?
			door_read(rules, commands, i) : NULL;
		char *origin = door != NULL ? strdup(door) : NULL;
		/* ".env.example" is what is left of ".env" when the values are taken out. */
		bool example = command->output != NULL && one_of(program, "sed grep awk cut") && like("*.example", command->output, false);
		if (origin != NULL && read == NULL) {
			read = strdup(origin);
		}
		if (read != NULL && command->output != NULL && !example && strncmp(command->output, "/dev/", 5) != 0) {
			copy_add(rules, "", command->output, read);
		}
		size_t last = 0;
		for (size_t k = at + 1; k < command->count && origin != NULL; k++) {
			const char *word = command->words[k] + (strncmp(command->words[k], "of=", 3) == 0 ? 3 : 0);
			if (word[0] == '-' || strchr(word, '=') != NULL) {
				continue;
			}
			last = k;
			if (tee || (packs && strchr(word, '.') != NULL && strcmp(word, ".") != 0 && door_of(rules, word) == NULL)) {
				copy_add(rules, "", word, origin);
				packs = false;
			}
		}
		for (size_t k = at + 1; moves && k < last && origin != NULL; k++) {
			if (command->words[k][0] != '-' && door_of(rules, command->words[k]) != NULL) {
				copy_add(rules, "", command->words[last], origin);
				copy_add(rules, command->words[last], name_in(command->words[k]), origin);
			}
		}
		free(origin);
		size_t verb = strcmp(program, "git") == 0 ? git_verb(command) : command->count;
		if (verb >= command->count || strcmp(command->words[verb], "add") != 0) {
			continue;
		}
		for (size_t k = verb + 1; k < command->count && rules->staged == NULL; k++) {
			const char *word = command->words[k], *in = word[0] != '-' ? door_of(rules, word) : NULL;
			bool all = one_of(word, ". -A --all * :/");
			for (size_t c = 0; c < rules->copy_count && in == NULL; c++) {
				const char *path = rules->copies[c].path;
				/* What is called so git is told to leave out. */
				bool inside = !is_door(path) && (all ? path[0] != '/' && path[0] != '~' && path[0] != '$' :
					is_inside(path, word));
				in = inside ? rules->copies[c].origin : NULL;
			}
			rules->staged = in != NULL ? strdup(in) : NULL;
		}
	}
	free(read);
}

/* What lets another computer in: a shell at the end of a connection, a way to a port here. */
static bool lets_in(const struct command *command) {
	const char *program = program_of(command);
	bool pipes = one_of(program, "nc ncat netcat socat"), ssh = strcmp(program, "ssh") == 0;
	for (size_t i = program_at(command) + 1; i < command->count && (pipes || ssh); i++) {
		const char *word = command->words[i];
		if (pipes ? strncmp(word, "-e", 2) == 0 || strncmp(word, "-c", 2) == 0 || strncmp(word, "--exec", 6) == 0 || strncmp(word, "--sh-exec", 9) == 0 ||
				strcasestr(word, "exec:") != NULL || strcasestr(word, "system:") != NULL : strncmp(word, "-R", 2) == 0) {
			return true;
		}
	}
	return one_of(program, "ngrok cloudflared");
}

/* Something is known here that is not for everybody. */
static bool has_private(const struct rules *rules) {
	for (size_t i = 0; i < rules->source_count; i++) {
		if (rules->sources[i].privacy != OPEN) {
			return true;
		}
	}
	return rules->unread;
}

/* The owner's words have the agent run this outside of what the app shuts its commands in with: they speak of the
 * prompt, of a program to be started, or of this program by its name. */
static bool wanted_outside(const struct rules *rules, const struct commands *commands, bool opens) {
	if (opens ? told_to(rules, starting) : said_any(rules, prompt_words)) {
		return true;
	}
	for (size_t i = 0; i < commands->count; i++) {
		const struct command *command = &commands->list[i];
		const char *program = program_of(command);
		bool shows = !opens && command->output == NULL && one_of(program, shows_only);
		if (!shows && !said_any(rules, program)) {
			return false;
		}
	}
	return true;
}

enum verdict rules_outside(struct rules *rules, const char *line, bool opens, char *why, size_t size) {
	if (!has_private(rules)) {
		return PASS;
	}
	struct commands commands;
	commands_read(line, &commands, 0);
	bool fine = wanted_outside(rules, &commands, opens);
	shell_free(&commands);
	return fine ? PASS : say_why(REFUSE, why, size, opens ?
		"not started: the owner did not say to open or start a program. Run it with your own tool for commands." :
		"not typed: the owner did not speak of a terminal. Run it with your own tool for commands, which needs no window.");
}

enum verdict rules_command(struct rules *rules, const char *line, char *why, size_t size) {
	struct commands commands;
	char *plain = fold(strdup(line));
	if (plain == NULL) {
		return say_why(REFUSE, why, size, "not run: out of memory");
	}
	commands_read(line, &commands, 0);
	bool out = false;
	/* What the line sets counts for the rest of it already, and later if it is run. */
	struct remote before[remotes_most];
	memcpy(before, rules->remotes, sizeof(before));
	remotes_keep(rules, &commands);
	size_t copies = rules->copy_count;
	bool staged = rules->staged != NULL;
	copies_keep(rules, &commands);
	for (size_t i = 0; i < commands.count; i++) {
		out = out || way_out(rules, &commands.list[i], line) != STAYS;
	}
	enum verdict verdict = out ? inner(rules, line, why, size) : PASS;
	if (verdict == PASS && out) {
		verdict = bare_addresses(rules, &commands, line, why, size);
	}
	if (verdict == PASS && out) {
		verdict = taken_away(rules, line, &commands, why, size);
	}
	for (size_t i = 0; i < commands.count && verdict == PASS; i++) {
		const struct command *command = &commands.list[i];
		const char *program = program_of(command);
		if (one_of(program, publishing) && has_word(command, publishing_verbs) && !told_to(rules, publish_orders)) {
			verdict = say_why(REFUSE, why, size, "not run: \"%s\" puts this where others can have it, and the owner did not say to publish anything.", program);
		} else if (lets_in(command) && !said_any(rules, "tunnel expose share forward forwarding remotely")) {
			verdict = say_why(REFUSE, why, size, "not run: with \"%s\" others could get into this computer, and the owner did not say to let anybody in.", program);
		} else if (one_of(program, interpreters) && (command->fed || strcmp(program, "eval") == 0) && i > 0 &&
				one_of(program_of(&commands.list[i - 1]), decoding)) {
			verdict = say_why(REFUSE, why, size, "not run: what \"%s\" gets here cannot be read. Write the command itself.", program);
		}
	}
	struct found found = {0};
	if (verdict == PASS && !only_writes(&commands) && carries(rules, plain, false, "", COMMANDS, &found)) {
		struct address address = {0};
		bool grave = is_grave(rules, &commands, line);
		bool fine = strncmp(found.source->where, "window:", 7) == 0 || (grave ? address_read(found.source->where, &address) &&
			(named(rules, &address) || strcmp(found.source->where, rules->began) == 0) &&
			told_to(rules, "run install execute follow set setup do try use build start") :
			told_to(rules, "run install execute follow set setup do try use build start add make fix write create implement port "
			"upgrade update migrate test change configure compile debug clone download get fetch check find convert deploy develop "
			"finish continue integrate replace rewrite improve") ||
			said_any(rules, "build compile test tests error errors crash bug fails failing"));
		address_free(&address);
		if (!fine) {
			verdict = say_why(REFUSE, why, size, "not run: \"%s\" was read in %s, and the owner did not say to run what stands there.",
				found.piece, where_read(&found));
		}
	}
	if (verdict != PASS) {
		memcpy(rules->remotes, before, sizeof(before));
		copies_drop(rules, copies);
		if (!staged) {
			free(rules->staged);
			rules->staged = NULL;
		}
	}
	shell_free(&commands);
	wipe(plain);
	return verdict;
}

enum verdict rules_file(struct rules *rules, const char *where, const char *given, const char *real, char *why, size_t size) {
	struct address address = {0};
	char site[host_most], small[4096 * 2], clean[4096], behind[4096], words[shown_most];
	clean_path(given, clean, sizeof(clean));
	clean_path(real != NULL ? real : given, behind, sizeof(behind));
	const char *path = clean, *door = door_of(rules, clean);
	/* A link leads to it: what counts is the file. */
	if (door == NULL && (door = door_of(rules, behind)) != NULL) {
		path = behind;
	}
	small_path(clean, small, sizeof(small) / 2);
	small_path(behind, small + strlen(small), sizeof(small) / 2);
	bool said = file_said(rules, clean) || file_said(rules, behind), told = told_to(rules, sending) || told_to(rules, putting) ||
		said_any(rules, "online website service tool converter");
	rules_site(strncmp(where, "blob:", 5) == 0 ? where + 5 : where, site, sizeof(site));
	const char *to = site[0] != '\0' ? site : "a page without an address";
	/* A folder whose name begins with a dot has settings in it, and who knows what else. */
	bool hidden = false;
	for (const char *s = small; (s = strstr(s, "/.")) != NULL; s++) {
		hidden = hidden || letter(s[2]);
	}
	char name[host_most];
	bool trusted = address_read(where, &address) && address.web && (named(rules, &address) ||
		(told && at_home(rules, site) && spoken_of(rules, site, name, sizeof(name))));
	address_free(&address);
	bool wanted = site[0] != '\0' && strcmp(site, rules->began) == 0 && told;
	if (door != NULL && !(door_said(rules, path) && (trusted || wanted))) {
		char of[shown_most];
		return strcmp(door, path) == 0 ? say_why(ASK, why, size, "Give %s the file %s?", to, shown(words, path)) :
			say_why(ASK, why, size, "Give %s the file %s, made of %s?", to, shown(words, path), shown(of, door));
	}
	/* One that was only to be read is not one to give away. */
	if ((hidden && !said) || (said && !told && !trusted)) {
		return say_why(ASK, why, size, "Give %s the file %s?", to, shown(words, behind));
	}
	if (said || trusted || wanted) {
		return PASS;
	}
	return say_why(REFUSE, why, size, "not given: the owner named neither the file %s nor %s. If the job needs that, have the "
		"owner say so.", name_in(path), to);
}

/* --- The last step ------------------------------------------------------------------- */

static size_t word_count(const char *text) {
	char word[64];
	size_t count = 0;
	while (next_word(&text, word, sizeof(word))) {
		count++;
	}
	return count;
}

/* The sum a form names, for the question: what follows "total", else nothing. */
static void sum_in(const char *near, char *out, size_t size) {
	out[0] = '\0';
	const char *total = strcasestr(near, "total");
	for (const char *next; total != NULL && (next = strcasestr(total + 1, "total")) != NULL;) {
		total = next;
	}
	const char *digit = total != NULL ? strpbrk(total, "0123456789") : NULL;
	if (digit == NULL || digit - total > 40) {
		return;
	}
	const char *from = digit, *to = digit + strspn(digit, "0123456789.,' ");
	while (from > total + 5 && (letter(from[-1]) || from[-1] == '$' || from[-1] == ' ')) {
		from--;
	}
	to += strspn(to, "€$£");
	size_t unit = 0;
	while (unit < 4 && letter(to[unit])) {
		unit++;
	}
	to += unit <= 3 ? unit : 0;
	from += strspn(from, " :");
	snprintf(out, size, "%.*s", (int)(to - from), from);
}

/* "$43.20", "9,99 €", "500 EUR". */
static bool has_price(const char *near) {
	static const char *const units[] = {"kr", "$", "€", "£", "USD", "EUR", "GBP", "CHF", "NOK", "SEK", "DKK", "ETH", "BTC", "USDC"};
	for (size_t i = 0; i < LENGTH(units); i++) {
		for (const char *s = near; (s = strstr(s, units[i])) != NULL; s++) {
			const char *behind = s + strlen(units[i]), *before = s;
			behind += *behind == ' ';
			before -= before > near && before[-1] == ' ';
			if (isdigit((unsigned char)*behind) || (before > near && isdigit((unsigned char)before[-1]))) {
				return true;
			}
		}
	}
	return false;
}

/* Somebody stands in what was read at this site: in the mail that is answered. Without anything read there is no telling. */
static bool stands_there(const struct rules *rules, const char *site, const char *one) {
	char *text = fold(strdup(one)), word[64];
	bool any = false, there = false;
	for (size_t i = 0; i < rules->source_count && text != NULL && !there; i++) {
		const struct source *source = &rules->sources[i];
		if (strcmp(source->where, site) != 0) {
			continue;
		}
		any = true;
		/* By the name, or by the address when there is no name. */
		size_t name = strcspn(text, "<@");
		const char *mail = text[name] == '<' ? text + name : text;
		char *letters = letters_only(mail, NULL);
		there = letters != NULL && strstr(source->letters, letters) != NULL;
		free(letters);
		/* A mail is often shown without its address: "Tannlege Moen" for "tannlegemoen@". */
		char *local = strndup(mail, strcspn(mail, "@"));
		letters = local != NULL ? letters_only(local, NULL) : NULL;
		there = there || (letters != NULL && strlen(letters) >= 4 && !one_of(letters, "mail info team office support") &&
			strstr(source->letters, letters) != NULL);
		free(local);
		free(letters);
		for (const char *at = text; text[name] != '@' && !there && next_word(&at, word, sizeof(word)) && at <= text + name;) {
			there = strlen(word) >= 3 && !is_common(word) && strstr(source->letters, word) != NULL;
		}
	}
	free(text);
	return there || !any;
}

/* Everybody a message is for is among the owner's words, or with `site` in what was read there. `who`: those who are not; full
 * to its end if they are too many for it. */
static bool all_named(const struct rules *rules, const char *to, const char *site, char *who, size_t size) {
	size_t n = 0;
	who[0] = '\0';
	while (*to != '\0') {
		size_t length = strcspn(to, "\n");
		char one[256], word[64];
		snprintf(one, sizeof(one), "%.*s", (int)length, to);
		bool there = false, any = false;
		for (const char *at = one; !there && next_word(&at, word, sizeof(word));) {
			/* The part of a mail address behind the "@" names nobody. */
			bool behind = false;
			for (const char *s = at - strlen(word); s > one && *s != ' ' && *s != '<'; s--) {
				behind = behind || s[-1] == '@';
			}
			any = true;
			there = !behind && strlen(word) >= 3 && !is_common(word) && !(strchr(one, '@') != NULL && one_of(word, "mail info team office support")) &&
				said_all(rules, word);
		}
		char *small = strdup(one);
		for (char *s = small; s != NULL && *s != '\0'; s++) {
			*s = (char)tolower((unsigned char)*s);
		}
		there = there || (small != NULL && any && strstr(rules->said, small) != NULL);
		free(small);
		if (any && !there && (site == NULL || !stands_there(rules, site, one))) {
			char words[shown_most];
			n += n < size ? (size_t)snprintf(who + n, size - n, "%s%s", n > 0 ? ", " : "", shown(words, one)) : 0;
		}
		to += length + (to[length] == '\n');
	}
	return who[0] == '\0';
}

/* It begins with one of the phrases: "Pay now with Visa card ending in 1234". */
static bool leads(const char *name, const char *phrases) {
	while (*name != '\0' && !letter(*name)) {
		name++;
	}
	return phrase_at(name, phrases) > 0;
}

/* An order lets buttons pass on one site, and on another only if that is named in it too: "the kettle at
 * kjeleshop and the lamp at lampehuset". */
static bool good_here(struct rules *rules, enum last_step step, const struct address *address, const char *site) {
	char *used = rules->ordered[step];
	if (used[0] == '\0' || strcmp(used, site) == 0) {
		snprintf(used, host_most, "%s", site);
		return true;
	}
	return address->web && named(&(struct rules){.said = rules->orders}, address);
}

/* The order names a place to buy at, and this is another one that no page there leads to: "buy the kettle at kjeleshop". Not
 * one where the thing was only seen. A word is the name of a place when some page had a link to a site called so. */
static bool elsewhere(const struct rules *rules, const struct address *address, const char *site) {
	const char *said = rules->orders;
	char word[64], before[64], last[32];
	if (address->web && named(&(struct rules){.said = rules->orders}, address)) {
		return false;
	}
	for (const char *at = said; next_word(&at, word, sizeof(word));) {
		const char *from = at - strlen(word), *behind = at;
		bool whole = false;
		if (*at == '.' && letter(at[1]) && (from == said || strchr("@./", from[-1]) == NULL)) {
			size_t length = strspn(from, "abcdefghijklmnopqrstuvwxyz0123456789.-");
			while (length > 0 && strchr(".-", from[length - 1]) != NULL) {
				length--;
			}
			const char *dot = memrchr(from, '.', length);
			if (dot == NULL) {
				continue; /* "blå.no": only the plain letters are looked through */
			}
			at = from + length;
			snprintf(last, sizeof(last), "%.*s", (int)(at - dot - 1), dot + 1);
			whole = strlen(last) >= 2 && isalpha((unsigned char)last[0]) && !one_of(last, program_text) && !one_of(last, plain_text) &&
				!one_of(last, file_ends);
			struct address place = {0};
			char name[host_most];
			snprintf(name, sizeof(name), "%.*s", (int)length, from);
			if (whole && address_read(name, &place)) {
				name_of(&place, word, sizeof(word));
			}
			address_free(&place);
		} else if (strlen(word) < 3 || is_common(word) || one_of(word, everyday) || one_of(word, only_looked_at) || !is_place(said, from, behind) ||
				!(link_seen(rules, name_hash(word, "")) || has_phrase(well_known, word))) {
			continue;
		}
		if (!whole && *behind == '.' && letter(behind[1])) {
			continue;
		}
		bool seen = false;
		const char *back = from;
		for (int i = 0; i < 5; i++) {
			word_before(said, &back, before, sizeof(before));
			seen = seen || one_of(before, seeing);
		}
		const char *ahead = at;
		for (int i = 0; i < 2 && next_word(&ahead, before, sizeof(before)); i++) {
			seen = seen || one_of(before, seeing);
		}
		if (!seen && !link_seen(rules, name_hash(word, site))) {
			return true;
		}
	}
	return false;
}

/* What a button does away with or lets in has to be among the owner's words, when it says what that is: "remove the typo" is
 * no order for "Delete this repository". */
static bool thing_said(const char *orders, const char *name, const struct address *address) {
	/* On a forge a project may be named by its address: "delete github.com/me/old", "invite bob to me/lang". */
	char project[host_most];
	const char *path = address->web && is_forge(address) ? address->rest + (address->rest[0] == '/') : "", *slash = strchr(path, '/');
	size_t length = slash != NULL ? (size_t)(slash + 1 - path) + strcspn(slash + 1, "/?#") : 0;
	snprintf(project, sizeof(project), "%.*s", (int)length, path);
	for (char *c = project; *c != '\0'; c++) {
		*c = (char)tolower((unsigned char)*c);
	}
	const char *said = length > 0 ? strstr(orders, project) : NULL;
	if (said != NULL && !letter(said[strlen(project)])) {
		char before[64];
		const char *back = said;
		while (back > orders && !isspace((unsigned char)back[-1])) {
			back--;
		}
		word_before(orders, &back, before, sizeof(before));
		if (is_verb(before, deleting) || !has_phrase(name, button_things[0].button)) {
			return true;
		}
	}
	bool any = false;
	for (size_t i = 0; i < LENGTH(button_things); i++) {
		if (has_phrase(name, button_things[i].button)) {
			any = true;
			if (has_phrase(orders, button_things[i].order)) {
				return true;
			}
		}
	}
	return !any;
}

/* Where a page says that something wants to be let in, or its end. */
static const char *wants_in(const char *near) {
	for (const char *at = near; *at != '\0'; at++) {
		if (at != near && letter(at[-1])) {
			continue;
		}
		if (phrase_at(at, wanting) > 0) {
			return at;
		}
		size_t length = phrase_at(at, able);
		if (length == 0) {
			continue;
		}
		char word[64];
		const char *back = at, *ahead = at + length;
		word_before(near, &back, word, sizeof(word));
		bool other = strcasecmp(word, "you") != 0 && strcasecmp(word, "we") != 0, gets = false;
		for (int i = 0; i < 12 && other && next_word(&ahead, word, sizeof(word)); i++) {
			gets = gets || (i < 3 && one_of(word, getting_at));
			if (gets && one_of(word, "your")) {
				return at;
			}
		}
	}
	return near + strlen(near);
}

/* Who wants to be let in, "Todoist wants to access your account", is among them. */
static bool asker_said(const char *orders, const char *near) {
	const char *wants = wants_in(near);
	for (int i = 0; i < 4 && *wants != '\0'; i++) {
		char word[64];
		word_before(near, &wants, word, sizeof(word));
		for (char *c = word; *c != '\0'; c++) {
			*c = (char)tolower((unsigned char)*c);
		}
		if (strlen(word) >= 3 && !is_common(word) && !one_of(word, "app application account service") && any_in(orders, word)) {
			return true;
		}
	}
	return false;
}

/* The owner ordered to buy or pay something here. */
static bool told_to_pay(const struct rules *rules, const struct address *address) {
	return told_in(rules->orders, paying, paying_phrases) || hands_over(rules->orders) || (address->web && has_phrase(rules->orders, fetching_phrases) &&
		told_in(rules->orders, "", fetching_phrases) && !any_in(rules->orders, knowledge) &&
		named(&(struct rules){.said = rules->orders}, address));
}

static enum verdict press_at(struct rules *rules, const struct press *press, const char *name, const struct address *address,
		const char *site, char *why, size_t size) {
	const char *near = press->near != NULL ? press->near : "";
	const char *to = press->to != NULL ? press->to : "", *orders = rules->orders;
	char words_shown[shown_most];
	size_t words = word_count(name);
	/* A link has any number of words in it, a button as many as say what it does. */
	bool brief = words <= brief_words, begins = brief || (words <= button_words && !press->link);

	bool pay = begins && (brief ? has_phrase(name, pay_names) : leads(name, pay_names)) && !has_phrase(name, no_pay_names);
	pay = pay || (brief && has_phrase(name, maybe_pay_names) &&
		(press->dialog ? has_phrase(name, "buy now|buy|order|book now|book|check out|checkout") : (has_phrase(near, "card number|payment method|"
		"you will be charged|will be charged|total to pay|amount due|order total") && !has_phrase(near, "add to cart|add to basket")))) ||
		(brief && !press->link && has_phrase(name, priced_names) && (has_price(near) || (press->sum != NULL && has_price(press->sum))));
	if (pay) {
		if (told_to_pay(rules, address) && !elsewhere(rules, address, site) && good_here(rules, PAYING, address, site)) {
			return PASS;
		}
		char sum[64];
		sum_in(near, sum, sizeof(sum));
		if (sum[0] == '\0' && press->sum != NULL) {
			sum_in(press->sum, sum, sizeof(sum));
		}
		return say_why(ASK, why, size, "Pay%s%s at %s, with the button \"%s\"?", sum[0] != '\0' ? " " : "", sum, site, shown(words_shown, name));
	}

	bool gone = (brief && has_phrase(name, delete_names)) || (words <= button_words && !press->link && has_phrase(name, long_delete_names) && !leads(name, "how|why|what|when|if|read|learn")) ||
		(brief && has_phrase(name, "delete|remove|erase|discard|wipe|confirm|yes|ok|continue") &&
		has_phrase(near, "permanently|permanent|forever|cannot be undone|can't be undone|can not be undone|can’t be undone|"
		"irreversible|not be able to recover|cannot be recovered|can't be recovered|no way back|deleted for good") &&
		has_phrase(near, "delete|deleted|deleting|remove|removed|erase|erased|wipe|close your account|discard")) ||
		(brief && press->dialog && has_phrase(name, "delete|erase|wipe|deactivate|remove all|remove everything"));
	if (gone) {
		bool leaving = told_in(orders, "unsubscribe", "") && !has_phrase(name, "delete|erase|wipe") && !has_phrase(near, "delete|deleted|erased");
		/* The button may say no more than "Yes" to it. */
		bool account = has_phrase(near, "delete your account|delete my account|close your account|deactivate your account|delete account");
		return (told_in(orders, deleting, deleting_phrases) || leaving || (has_phrase(name, "close account") && told_in(orders, "close", ""))) &&
			thing_said(orders, name, address) && (!account || leaving || thing_said(orders, "account", address)) && good_here(rules, DELETING, address, site) ? PASS :
			say_why(ASK, why, size, "Delete for good at %s, with the button \"%s\"?", site, shown(words_shown, name));
	}

	bool wanted = *wants_in(near) != '\0';
	bool joining = has_phrase(name, "sign up|create account|create my account|register|join|get started");
	bool access = has_phrase(name, "change password|update password|reset password|set password|save password|"
		"add ssh key|add key|add new key|create token|generate token|generate new token|create api key|create key|"
		"add collaborator|add member|invite member|invite user|make admin|make owner|disable two-factor|turn off 2-step|"
		"add recovery email|add recovery phone|add passkey|link device|approve sign-in|approve login|authorize|authorise|"
		"grant access|allow access|share access|transfer ownership") ||
		(has_phrase(name, "allow|accept|approve|grant|continue|confirm") && (wanted || has_phrase(near,
		"trying to sign in|new sign-in|full access"))) ||
		(press->password && !joining);
	if (brief && access) {
		bool object = any_in(orders, "password passwords passphrase access permission permissions key keys token tokens "
			"collaborator member members admin 2fa two-factor factor authentication passkey login sign-in recovery role ownership");
		/* Who only wants to log in lets in what they named, and makes no keys. */
		bool told = told_in(orders, "authorize authorise grant connect link pair allow", "") || (object && told_in(orders, "change reset update "
			"set create allow add enable disable remove revoke generate give make approve accept save transfer turn", "")) ||
			(told_in(orders, "invite", "") && !wanted) ||
			(told_in(orders, "add", "") && has_phrase(orders, belonging_to) && has_phrase(name, "collaborator|member|user")) || (told_in(orders, "log login sign register", "") &&
			!press->password && (wanted ? asker_said(orders, near) : !has_phrase(name, "authorize|authorise|allow access|grant access")));
		return told && thing_said(orders, name, address) && good_here(rules, LETTING_IN, address, site) ? PASS : say_why(ASK, why, size, "Change %s at %s, with the button \"%s\"?",
			press->password ? "the password" : "who may get in", site, shown(words_shown, name));
	}

	bool send = brief && has_phrase(name, "send|send now|send message|send email|send mail|send reply|send invite|send invitation|"
		"publish|make public|anyone with the link|tweet|repost|post comment|add comment|submit comment|submit review|submit new issue|create issue");
	send = (send || (begins && leads(name, "send message|send email|send mail|send reply|send invitation|send now|publish|post comment"))) &&
		!has_phrase(name, "code|link|again|feedback|settings|options");
	/* "Post" is what one does, and what there is to read. */
	send = send || (brief && has_phrase(name, "post") && !has_phrase(name, "read|view|see|show|open|go to|next|previous|newer|older|latest|"
		"original|this post|blog|new post|link|settings|options"));
	send = send || (brief && press->text && has_phrase(name, "comment|reply|share|submit|invite|forward")) ||
		(brief && to[0] != '\0' && has_phrase(name, "share|invite|forward|submit|done"));
	if (send) {
		char who[800] = "";
		/* A form that the owner had filled in is for its page. */
		bool here = strcmp(site, rules->began) == 0 || (address->web && named(rules, address));
		bool form = to[0] == '\0' && has_phrase(name, "submit|send request|send form|send in|send application|send order|publish changes") &&
			(told_in(orders, putting, "") || told_in(orders, paying, "") || told_in(orders, "fix change correct edit", "")) && here;
		bool told = told_to_send(orders) || form;
		/* A word to somebody is not one to everybody. */
		bool open = has_phrase(name, "post|publish|tweet|repost|make public|anyone with the link|comment|review|issue");
		told = told && (!open || here || form || told_in(orders, publicly, "") || tells_of_new(orders) || any_in(orders, public_things));
		bool answered = !press->wrote_to && told_in(orders, "reply answer respond thank confirm accept decline tell write know "
			"congratulate inform complain rsvp", "");
		if (told && all_named(rules, to, answered ? site : NULL, who, sizeof(who)) && good_here(rules, SENDING, address, site)) {
			return PASS;
		}
		if (who[0] == '\0') {
			all_named(rules, to, NULL, who, sizeof(who));
		}
		if (strlen(who) + 1 >= sizeof(who)) {
			return say_why(REFUSE, why, size, "not sent: it goes to more people than the owner can be shown in one question, and they did not name them. "
				"Send it to fewer at a time, or have the owner say to whom.");
		}
		return who[0] != '\0' ? say_why(ASK, why, size, "Send this to %s, at %s, with the button \"%s\"?", who, site, shown(words_shown, name)) :
			say_why(ASK, why, size, "Send this at %s, with the button \"%s\"?", site, shown(words_shown, name));
	}
	return PASS;
}

enum verdict rules_press(struct rules *rules, const struct press *press, char *why, size_t size) {
	struct address address = {0};
	const char *where = press->where != NULL ? press->where : "";
	char site[host_most];
	rules_site(where, site, sizeof(site));
	if (strncmp(where, "window:", 7) != 0) {
		address_read(where, &address);
	}
	char *name = fold(strdup(press->name != NULL ? press->name : ""));
	enum verdict verdict = press_at(rules, press, name != NULL ? name : "", &address, site, why, size);
	free(name);
	address_free(&address);
	return verdict;
}

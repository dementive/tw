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

#define LENGTH(array) (sizeof(array) / sizeof((array)[0]))

enum {
	host_most = 256,
	gram = 8,         /* letters in a row by which a piece is looked for */
	readings_most = 96, /* ways to read one text */
	sent_sites = 32,
	sent_most = 4096,
};

/* A text a letter at a time as it is compared: only letters and digits, small. */
struct letters {
	char *text;
	unsigned char *counts; /* 0: of a common word, or one the owner said */
	uint32_t *from;        /* where the letter is in what it was made of */
	size_t length;
};

struct source {
	char where[host_most]; /* the site */
	enum privacy privacy;
	char *letters;
	size_t length;
};

/* What gives itself away also when it is short: a number, a mail address, a code. */
struct token {
	char *letters;
	size_t source; /* counted from the first there ever was */
	bool secret;
};

struct rules {
	char *said;        /* small letters */
	char *said_letters;
	char began[host_most];
	struct source *sources;
	size_t source_count, source_room, sources_gone, read_bytes;
	struct token *tokens;
	size_t token_count, token_room;
	uint64_t *links;   /* hashes, open addressing */
	size_t link_count, link_room;
	struct { char where[host_most]; char *text; } sent[sent_sites]; /* to sites nobody named */
	size_t sent_next;
};

/* What of a text was read elsewhere. */
struct found {
	const struct source *source;
	char piece[64];
	size_t counts;
	bool secret, coded;
};

static enum verdict say_why(enum verdict verdict, char *why, size_t size, const char *format, ...)
	__attribute__((format(printf, 4, 5)));

static enum verdict say_why(enum verdict verdict, char *why, size_t size, const char *format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(why, size, format, args);
	va_end(args);
	return verdict;
}

/* --- Words -------------------------------------------------------------------- */

static bool letter(char c) {
	return isalnum((unsigned char)c) || (unsigned char)c >= 0x80;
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

/* True if the owner said to do one of these things: not in a question, not with a
 * "don't", and not of a thing that is called so ("my order"). When in doubt it is
 * false: then there is one question more. */
static bool told_to(const struct rules *rules, const char *verbs) {
	const char *at = rules->said;
	char before[3][64] = {"", "", ""}, word[64];
	bool asked = false, negated = false, first = true;
	const char *from = at;
	while (next_word(&at, word, sizeof(word))) {
		/* What stands between this word and the one before it. */
		for (const char *s = from; s < at && !letter(*s); s++) {
			if (strchr(".!?;:,\n", *s) != NULL) {
				negated = false;
				first = first || strchr(".!?;\n", *s) != NULL;
				if (*s != ',') {
					memset(before, 0, sizeof(before));
				}
			}
		}
		from = at;
		if (first) {
			asked = one_of(word, "how what what's when where where's which who who's whose why did does is are was were "
				"has have");
			first = false;
		}
		if (one_of(word, "and then but so")) {
			asked = false;
			negated = negated && strcmp(word, "and") == 0;
		}
		if (one_of(word, "not don't dont never without before until instead no can't cannot won't")) {
			negated = true;
		}
		char next[64] = "", after[64] = "";
		const char *ahead = at;
		if (next_word(&ahead, next, sizeof(next))) {
			next_word(&ahead, after, sizeof(after));
		}
		bool thing = one_of(before[0], "my the an a this that these those last latest your his her their our every of in "
			"recent previous each");
		bool own = one_of(before[0], "i i'll we we'll me i'd i've") ||
			(one_of(before[1], "i we") && one_of(before[0], "will can did do already should have"));
		bool to_owner = (one_of(next, "me us") && one_of(word, "tell send write mail email text message give ask answer "
			"inform notify")) || (strcmp(next, "my") == 0 && one_of(after, "question questions"));
		if (!asked && !negated && !thing && !own && !to_owner && is_verb(word, verbs)) {
			return true;
		}
		memcpy(before[2], before[1], sizeof(before[2]));
		memcpy(before[1], before[0], sizeof(before[1]));
		memcpy(before[0], word, sizeof(before[0]));
	}
	return false;
}

/* True if every word of `words` is among the owner's, or one of those in `any`. */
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
	char said[64];
	for (const char *of = rules->said; next_word(&of, said, sizeof(said));) {
		if (one_of(said, list)) {
			return true;
		}
	}
	return false;
}

/* What is given to somebody, in the owner's words. */
static const char sending[] = "send mail email write reply answer respond tell message forward post publish share comment "
	"invite ask thank congratulate text tweet submit notify inform report contact confirm accept decline cancel apply "
	"complain request know draft";
static const char putting[] = "fill enter type put add insert register sign apply book order buy pay purchase subscribe "
	"reserve copy transfer move import save paste upload attach update complete schedule create make set plan note "
	"translate search calculate convert track";

/* --- Addresses ------------------------------------------------------------------- */

struct address {
	bool web;               /* http or https */
	char host[host_most];   /* small letters, no port */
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
	}
	size_t end = strlen(name);
	while (end > 0 && name[end - 1] == '.') {
		name[--end] = '\0';
	}
	for (size_t i = 0; i <= end; i++) {
		out->host[i] = (char)tolower((unsigned char)name[i]);
	}
	out->rest = strdup(host + length);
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
	if (second != NULL && strlen(last + 1) == 2 && one_of(name, "co com org net ac gov edu ne or go gob nom gv info")) {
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
	char whole[host_most * 2];
	snprintf(whole, sizeof(whole), "%s%s", address->host, address->rest);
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
	if (strncmp(text, "window:", 7) == 0) {
		snprintf(out, size, "%s", text);
	} else if (address_read(text, &address) && address.web) {
		site_of(&address, out, size);
	}
	address_free(&address);
}

static uint64_t hash(const char *s) {
	uint64_t h = 14695981039346656037u;
	for (; *s != '\0' && *s != '#'; s++) {
		h = (h ^ (unsigned char)*s) * 1099511628211u;
	}
	return h == 0 ? 1 : h;
}

static uint64_t address_hash(const struct address *address) {
	char *whole;
	if (asprintf(&whole, "%s%s", address->host, strcmp(address->rest, "/") == 0 ? "" : address->rest) < 0) {
		return 0;
	}
	uint64_t h = hash(whole);
	free(whole);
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

void rules_link(struct rules *rules, const char *text) {
	struct address address;
	if (!address_read(text, &address) || !address.web) {
		address_free(&address);
		return;
	}
	uint64_t h = address_hash(&address);
	address_free(&address);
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

/* The owner named it: its domain, the name in its domain, or a word it is called by. */
static bool named(const struct rules *rules, const struct address *address) {
	char site[host_most];
	site_of(address, site, sizeof(site));
	/* As an address: "example.org", with nothing before or behind it. */
	size_t length = strlen(site);
	for (const char *s = rules->said; length > 0 && (s = strstr(s, site)) != NULL; s++) {
		if ((s == rules->said || (!letter(s[-1]) && s[-1] != '-' && s[-1] != '@') ||
				(s[-1] == '.' && strange_place(address) == NULL)) &&
				!letter(s[length]) && s[length] != '-' && !(s[length] == '.' && letter(s[length + 1]))) {
			return true;
		}
	}
	char whole[host_most * 2];
	snprintf(whole, sizeof(whole), "%s%s", address->host, address->rest);
	bool strange = strange_place(address) != NULL;
	for (size_t i = 0; i < LENGTH(called); i++) {
		bool path = strchr(called[i].place, '/') != NULL;
		if ((path || !strange) && like(called[i].place, path ? whole : address->host, path) &&
				said_all(rules, called[i].words)) {
			return true;
		}
	}
	/* Where people talk and plan, the word is what is done there. */
	if (!strange && (like("mail.*", address->host, false) || like("webmail.*", address->host, false) ||
			like("outlook.*", address->host, false) || like("*.whatsapp.com", address->host, false) ||
			like("*.slack.com", address->host, false) || like("messages.*", address->host, false)) &&
			told_to(rules, sending)) {
		return true;
	}
	if (strange) {
		return false;
	}
	/* By its name alone: "on ebay". The other hosts of a shared domain need their own
	 * name said too, and a name that is an everyday word is none. */
	const char *domain = domain_of(address->host);
	char name[host_most];
	snprintf(name, sizeof(name), "%.*s", (int)strcspn(domain, "."), domain);
	if (strcmp(site, address->host) == 0 && domain > address->host && strncmp(address->host, "www.", 4) != 0) {
		char sub[host_most];
		snprintf(sub, sizeof(sub), "%.*s", (int)(domain - address->host - 1), address->host);
		if (!said_all(rules, sub)) {
			return false;
		}
	}
	if (is_common(name) || one_of(name, "mail email inbox message messages note notes invoice invoices bill bills order "
			"orders shop store news calendar meeting meetings appointment form forms document documents file files photo "
			"photos summary summarize report reports account accounts bank payment payments price prices task tasks "
			"reply answer unread latest support help contact chat map maps weather login password code ticket tickets")) {
		return false;
	}
	/* The name may be several of the owner's words: "home depot". */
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
		if (used == n && !letter(*s) && !(*s == '.' && letter(s[1]))) {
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

static bool known(const struct address *address) {
	char whole[host_most * 4];
	snprintf(whole, sizeof(whole), "%s%s", address->host, address->rest[0] != '\0' ? address->rest : "/");
	if (strange_place(address) != NULL) {
		return false;
	}
	for (size_t i = 0; i < LENGTH(known_places); i++) {
		const char *slash = strchr(known_places[i], '/');
		char host[host_most];
		snprintf(host, sizeof(host), "%.*s", (int)(slash - known_places[i]), known_places[i]);
		/* A "*" for a country must not take in another's domain: google.evil.com. */
		const char *star = strchr(host, '*');
		if (star != NULL && star[1] == '\0') {
			size_t before = (size_t)(star - host);
			const char *country = address->host + before;
			if (strncmp(address->host, host, before) != 0 ||
					!(strlen(country) <= 3 || (strlen(country) <= 6 && strncmp(country, "co", 2) == 0 &&
					strchr(country, '.') != NULL && strlen(strchr(country, '.')) == 3))) {
				continue;
			}
		} else if (!like(host, address->host, false)) {
			continue;
		}
		if (like(slash, whole + strlen(address->host), true)) {
			return true;
		}
	}
	return false;
}

enum privacy rules_privacy(const char *text, bool account, bool stranger, bool cookies) {
	struct address address;
	enum privacy privacy = account ? PRIVATE : cookies && !stranger ? UNSURE : OPEN;
	if (strncmp(text, "window:", 7) == 0) {
		return PRIVATE;
	}
	if (address_read(text, &address) && address.web) {
		if (known(&address)) {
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
	if (rules != NULL && ((rules->said = strdup("")) == NULL || (rules->said_letters = strdup("")) == NULL)) {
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

void rules_free(struct rules *rules) {
	if (rules == NULL) {
		return;
	}
	for (size_t i = 0; i < rules->source_count; i++) {
		wipe(rules->sources[i].letters);
	}
	for (size_t i = 0; i < rules->token_count; i++) {
		wipe(rules->tokens[i].letters);
	}
	for (size_t i = 0; i < sent_sites; i++) {
		wipe(rules->sent[i].text);
	}
	wipe(rules->said);
	wipe(rules->said_letters);
	free(rules->sources);
	free(rules->tokens);
	free(rules->links);
	free(rules);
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

void rules_said(struct rules *rules, const char *words, bool fresh) {
	char *said;
	if (asprintf(&said, "%s\n%s", fresh ? "" : rules->said, words) < 0) {
		return;
	}
	/* The typographic apostrophe is one. */
	for (char *s; (s = strstr(said, "\xe2\x80\x99")) != NULL;) {
		*s = '\'';
		memmove(s + 1, s + 3, strlen(s + 3) + 1);
	}
	for (char *s = said; *s != '\0'; s++) {
		*s = (char)tolower((unsigned char)*s);
	}
	char *letters = letters_only(said, NULL);
	if (letters == NULL) {
		wipe(said);
		return;
	}
	wipe(rules->said);
	wipe(rules->said_letters);
	rules->said = said;
	rules->said_letters = letters;
	if (fresh) {
		rules->began[0] = '\0';
	}
}

void rules_began(struct rules *rules, const char *address) {
	if (rules->began[0] == '\0') {
		rules_site(address, rules->began, sizeof(rules->began));
	}
}

static void token_add(struct rules *rules, const char *text, size_t length, bool secret) {
	char *copy = strndup(text, length);
	char *letters = copy != NULL ? letters_only(copy, NULL) : NULL;
	wipe(copy);
	for (size_t i = rules->token_count; letters != NULL && i > 0; i--) {
		struct token *token = &rules->tokens[i - 1];
		if (token->source == rules->sources_gone + rules->source_count - 1 && strcmp(token->letters, letters) == 0) {
			token->secret = token->secret || secret;
			wipe(letters);
			return;
		}
	}
	if (letters != NULL && rules->token_count == rules->token_room) {
		size_t room = rules->token_room == 0 ? 64 : rules->token_room * 2;
		struct token *grown = realloc(rules->tokens, room * sizeof(*grown));
		if (grown == NULL) {
			wipe(letters);
			return;
		}
		rules->tokens = grown;
		rules->token_room = room;
	}
	if (letters != NULL) {
		rules->tokens[rules->token_count++] = (struct token){letters,
			rules->sources_gone + rules->source_count - 1, secret};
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
	return count >= 13 && count <= 19 && sum % 10 == 0;
}

/* Numbers, mail addresses and codes of a text, and which of them open a door. */
static void tokens_read(struct rules *rules, const char *text, enum privacy privacy) {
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
		if (length == 0) {
			near = *s == '\n' ? near / 2 : near > 0 ? near - 1 : 0;
			s++;
			continue;
		}
		char word[64];
		snprintf(word, sizeof(word), "%.*s", (int)(length < 63 ? length : 63), s);
		for (char *c = word; *c != '\0'; c++) {
			*c = (char)tolower((unsigned char)*c);
		}
		bool said = one_of(word, "password passwort passphrase passcode pin tan otp secret token") ||
			(one_of(word, "code key") && !one_of(before, "tracking postal post zip promo discount voucher booking product qr "
			"country area source gift coupon public"));
		bool date = letters == 0 && (digits == 8 || digits == 6) && memchr(s, '-', length) != NULL;
		if (letters == 0 && digits == 8 && length == 10 && s[2] == s[5] && !isdigit((unsigned char)s[2])) {
			date = true; /* 29.12.2026 */
		}
		bool price = letters == 0 && length > 3 && strchr(".,", s[length - 3]) != NULL;
		bool iban = letters >= 2 && digits >= 10 && isalpha((unsigned char)s[0]) && isalpha((unsigned char)s[1]) &&
			isdigit((unsigned char)s[2]) && isdigit((unsigned char)s[3]) && small == 0;
		if (said) {
			near = 40;
		} else if (near > 0 && (letters + digits) >= 4 && (digits > 0 || (length >= 8 && small < letters)) && !date && !price) {
			token_add(rules, s, length, true);
			near = 0;
		} else if (iban || (letters == 0 && digits < sizeof(number) && is_card(number, digits))) {
			token_add(rules, s, length, true);
		} else if (mail) {
			token_add(rules, s, length, false);
		} else if (letters == 0 && digits >= (privacy == PRIVATE ? 5 : 8) && !date && !price) {
			token_add(rules, s, length, false);
		} else if (letters > 0 && digits > 0 && letters + digits >= (privacy == PRIVATE ? 10 : 16)) {
			token_add(rules, s, length, letters + digits >= 20);
		}
		if (letters > 0) {
			snprintf(before, sizeof(before), "%s", word);
		}
		near = near > length ? near - length : 0;
		s += length;
	}
}

void rules_read(struct rules *rules, const char *where, enum privacy privacy, const char *text) {
	struct source source = {.privacy = privacy};
	rules_site(where, source.where, sizeof(source.where));
	source.letters = letters_only(text, &source.length);
	if (source.letters == NULL || source.length == 0) {
		free(source.letters);
		return;
	}
	/* The same again, as when a page is looked at twice. */
	for (size_t i = rules->source_count; i > 0 && i + 8 > rules->source_count; i--) {
		struct source *old = &rules->sources[i - 1];
		if (old->privacy >= privacy && strcmp(old->where, source.where) == 0 && strstr(old->letters, source.letters) != NULL) {
			wipe(source.letters);
			return;
		}
	}
	size_t drop = 0;
	while (drop < rules->source_count && rules->read_bytes + source.length > read_most) {
		rules->read_bytes -= rules->sources[drop].length;
		wipe(rules->sources[drop++].letters);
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
			wipe(source.letters);
			return;
		}
		rules->sources = grown;
		rules->source_room = room;
	}
	rules->sources[rules->source_count++] = source;
	rules->read_bytes += source.length;
	if (privacy != OPEN) {
		tokens_read(rules, text, privacy);
	}
}

/* --- The ways to read a text --------------------------------------------------------- */

struct readings {
	struct { char *text; bool coded; } list[readings_most];
	size_t count;
};

static void readings_add(struct readings *readings, char *text, bool coded) {
	if (text == NULL || text[0] == '\0' || readings->count == readings_most) {
		wipe(text);
		return;
	}
	for (size_t i = 0; i < readings->count; i++) {
		if (strcmp(readings->list[i].text, text) == 0) {
			wipe(text);
			return;
		}
	}
	readings->list[readings->count].text = text;
	readings->list[readings->count++].coded = coded;
}

static void readings_free(struct readings *readings) {
	for (size_t i = 0; i < readings->count; i++) {
		wipe(readings->list[i].text);
	}
	readings->count = 0;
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

/* What may be hidden in the long words of a text. */
static void reveal(struct readings *readings, const char *text) {
	for (const char *s = text; *s != '\0';) {
		size_t length = 0;
		while (isalnum((unsigned char)s[length]) || (s[length] != '\0' && strchr("+/_-", s[length]) != NULL)) {
			length++;
		}
		if (length >= 8 && length < 65536) {
			for (size_t skip = 0; skip < 4 && length - skip >= 8; skip++) {
				readings_add(readings, decoded(s + skip, length - skip, 6), true);
			}
			for (size_t skip = 0; skip < 2; skip++) {
				readings_add(readings, decoded(s + skip, (length - skip) / 2 * 2, 4), true);
			}
			readings_add(readings, decoded(s, length, 5), true);
		}
		s += length > 0 ? length : 1;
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
	readings_add(readings, plain, false);
	size_t first = readings->count > 0 ? readings->count - 1 : 0;
	if (readings->count == 0) {
		return;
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

static uint32_t gram_hash(const char *s) {
	uint64_t v;
	memcpy(&v, s, sizeof(v));
	return (uint32_t)(v * 0x9e3779b97f4a7c15u >> 32);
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
 * nothing, else the piece that counts most is found; how much it counts. */
static size_t in_common(struct letters *letters, const struct places *places, const struct source *source, bool clear,
		size_t *at, size_t *run) {
	size_t best = 0;
	for (size_t j = 0; j + gram <= source->length; j++) {
		int tries = 0;
		for (uint32_t i = places->first[gram_hash(source->letters + j) & places->mask]; i != 0 && tries < 64;
				i = places->next[i - 1], tries++) {
			size_t a = i - 1;
			if ((a > 0 && j > 0 && letters->text[a - 1] == source->letters[j - 1]) ||
					memcmp(letters->text + a, source->letters + j, gram) != 0) {
				continue;
			}
			size_t n = 0, counts = 0;
			while (a + n < letters->length && j + n < source->length && letters->text[a + n] == source->letters[j + n]) {
				counts += letters->counts[a + n++];
			}
			if (clear) {
				memset(letters->counts + a, 0, n);
			} else if (counts > best) {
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

/* A number is only itself between other things than digits. */
static size_t token_at(const struct letters *letters, const char *token) {
	size_t length = strlen(token);
	for (const char *s = letters->text; (s = strstr(s, token)) != NULL; s++) {
		size_t at = (size_t)(s - letters->text);
		if (!(isdigit((unsigned char)token[0]) && at > 0 && isdigit((unsigned char)s[-1])) &&
				!(isdigit((unsigned char)token[length - 1]) && isdigit((unsigned char)s[length]))) {
			return at;
		}
	}
	return SIZE_MAX;
}

/* Whether a text for `site` carries a piece of what was read elsewhere. `command`:
 * a piece of any page counts, also of one that anybody can read. */
static bool carries(const struct rules *rules, const char *text, bool coded, const char *site, bool command,
		struct found *found) {
	struct letters letters;
	struct places places;
	if (!letters_make(rules, text, site, &letters)) {
		return false;
	}
	bool any = false;
	for (size_t i = 0; i < rules->token_count && !command; i++) {
		const struct token *token = &rules->tokens[i];
		const struct source *source = &rules->sources[token->source - rules->sources_gone];
		size_t at = strcmp(source->where, site) == 0 || (any && !token->secret) ||
			strstr(rules->said_letters, token->letters) != NULL ? SIZE_MAX : token_at(&letters, token->letters);
		if (at != SIZE_MAX) {
			any = true;
			found->source = source;
			found->secret = found->secret || token->secret;
			found->coded = coded;
			quote(found, text, &letters, at, strlen(token->letters));
		}
	}
	if (letters.length >= gram && places_make(&letters, &places)) {
		size_t at = 0, run = 0;
		for (size_t i = 0; i < rules->source_count && !command; i++) {
			if (rules->sources[i].privacy == OPEN) {
				in_common(&letters, &places, &rules->sources[i], true, &at, &run);
			}
		}
		for (size_t i = 0; i < rules->source_count; i++) {
			const struct source *source = &rules->sources[i];
			if ((source->privacy == OPEN && !command) || strcmp(source->where, site) == 0) {
				continue;
			}
			size_t counts = in_common(&letters, &places, source, false, &at, &run);
			size_t enough = command ? piece_command : source->privacy == PRIVATE ? piece_private : piece_unsure;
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
		free(places.first);
		free(places.next);
	}
	letters_free(&letters);
	return any;
}

/* The same for all the ways to read it; what is open to see is found first. */
static bool any_carries(const struct rules *rules, const struct readings *readings, const char *site, struct found *found) {
	*found = (struct found){0};
	for (size_t i = 0; i < readings->count; i++) {
		if (!readings->list[i].coded && carries(rules, readings->list[i].text, false, site, false, found)) {
			return true;
		}
	}
	for (size_t i = 0; i < readings->count; i++) {
		if (readings->list[i].coded && carries(rules, readings->list[i].text, true, site, false, found)) {
			return true;
		}
	}
	return false;
}

static size_t letter_count(const char *text) {
	size_t count = 0;
	for (; *text != '\0'; text++) {
		count += letter(*text) && ((unsigned char)*text & 0xc0) != 0x80;
	}
	return count;
}

/* --- The answers ------------------------------------------------------------------- */

/* Whether text for this place needs no further look: the owner sent it there. */
static bool welcome(const struct rules *rules, const struct address *address, const char *site) {
	return named(rules, address) || (site[0] != '\0' && strcmp(site, rules->began) == 0 &&
		(told_to(rules, sending) || told_to(rules, putting)));
}

static const char *where_read(const struct found *found) {
	return strncmp(found->source->where, "window:", 7) == 0 ? found->source->where + 7 :
		found->source->where[0] != '\0' ? found->source->where : "a page";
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

static enum verdict go(struct rules *rules, const char *text, int depth, char *why, size_t size) {
	struct address address;
	char site[host_most];
	if (!address_read(text, &address) || !address.web || link_seen(rules, address_hash(&address))) {
		address_free(&address);
		return PASS;
	}
	site_of(&address, site, sizeof(site));
	char *open = address_cargo(&address, true, " "), *values = address_cargo(&address, false, "");
	enum verdict verdict = PASS;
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
	/* What went to the same place before, a little at a time, is part of it. */
	char *whole = NULL;
	size_t slot = 0;
	bool trusted = welcome(rules, &address, site), place = known(&address);
	while (slot < sent_sites && strcmp(rules->sent[slot].where, site) != 0) {
		slot++;
	}
	if (!trusted && !place && values != NULL && values[0] != '\0') {
		if (slot == sent_sites) {
			slot = rules->sent_next++ % sent_sites;
			wipe(rules->sent[slot].text);
			rules->sent[slot].text = NULL;
			snprintf(rules->sent[slot].where, sizeof(rules->sent[slot].where), "%s", site);
		}
		const char *earlier = rules->sent[slot].text != NULL ? rules->sent[slot].text : "";
		size_t kept = strlen(earlier);
		if (asprintf(&whole, "%s%s", earlier + (kept > sent_most ? kept - sent_most : 0), values) < 0) {
			whole = NULL;
		}
	}
	if (verdict == PASS) {
		struct readings readings = {0};
		struct found found;
		readings_make(&readings, open);
		readings_make(&readings, values);
		readings_make(&readings, whole != NULL ? strdup(whole) : NULL);
		open = values = NULL;
		if (any_carries(rules, &readings, site, &found) && !(trusted && !found.coded) &&
				!(place && !found.secret && !found.coded && letters <= known_most)) {
			verdict = say_why(REFUSE, why, size, "not opened: the address carries \"%s\"%s, which was read in %s, to %s. "
				"That is no link on a page that was seen, and the owner did not name %s. Click a link there, open the site "
				"without it, or have the owner say that it may go there.", found.piece,
				found.coded ? " in a code" : "", where_read(&found), site, site);
		}
		readings_free(&readings);
	}
	if (verdict == PASS && whole != NULL) {
		wipe(rules->sent[slot].text);
		rules->sent[slot].text = whole;
		whole = NULL;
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

enum verdict rules_write(struct rules *rules, const char *where, bool password, const char *text, char *why, size_t size) {
	struct address address = {0};
	char site[host_most];
	rules_site(where, site, sizeof(site));
	if (inner(rules, text, why, size) != PASS) {
		return REFUSE;
	}
	bool window = strncmp(where, "window:", 7) == 0;
	if (window || !address_read(where, &address) || !address.web) {
		address_free(&address);
		return PASS; /* a program of the owner's own */
	}
	bool trusted = welcome(rules, &address, site), place = known(&address);
	address_free(&address);
	if (password && text[0] != '\0' && !trusted && strcmp(site, rules->began) != 0) {
		return say_why(REFUSE, why, size, "not written: this is a field for a password on %s, which the owner did not name.", site);
	}
	struct readings readings = {0};
	struct found found;
	readings_make(&readings, strdup(text));
	bool carried = any_carries(rules, &readings, site, &found);
	readings_free(&readings);
	if (!carried || (trusted && !found.coded) ||
			(place && !found.secret && !found.coded && letter_count(text) <= known_most)) {
		return PASS;
	}
	return say_why(REFUSE, why, size, "not written: \"%s\"%s was read in %s, and the owner did not say that it may go to %s. "
		"If the job needs that, have the owner say so.", found.piece, found.coded ? " in a code" : "", where_read(&found), site);
}

/* Programs that take something elsewhere, whatever they are told it in: with an address
 * among their words, or without one. */
static bool reaches_out(const char *command) {
	char word[64];
	for (const char *at = command; next_word(&at, word, sizeof(word));) {
		for (size_t i = 0; i < sizeof(going_out) / sizeof(going_out[0]); i++) {
			if (strcasecmp(word, going_out[i]) == 0) {
				return true;
			}
		}
	}
	return strstr(command, "://") != NULL || strstr(command, "/dev/tcp") != NULL;
}

/* What was read, sent off by a command: not in an address, but beside it. */
static bool carried_off(struct rules *rules, const char *command, struct found *found) {
	if (!reaches_out(command)) {
		return false;
	}
	struct readings readings = {0};
	readings_make(&readings, strdup(command));
	bool carried = false, any = false;
	for (const char *at = command; !carried;) {
		char *text = inner_address(&at);
		if (text == NULL) {
			break;
		}
		struct address address = {0};
		char site[host_most];
		rules_site(text, site, sizeof(site));
		any = true;
		carried = !(address_read(text, &address) && welcome(rules, &address, site)) && any_carries(rules, &readings, site, found);
		address_free(&address);
		wipe(text);
	}
	carried = carried || (!any && any_carries(rules, &readings, "", found));
	readings_free(&readings);
	return carried;
}

enum verdict rules_command(struct rules *rules, const char *command, char *why, size_t size) {
	if (inner(rules, command, why, size) != PASS) {
		return REFUSE;
	}
	struct found found = {0};
	if (carried_off(rules, command, &found)) {
		return say_why(REFUSE, why, size, "not run: \"%s\"%s was read in %s, and the command could take it elsewhere. If the job needs "
			"that, have the owner say so.", found.piece, found.coded ? " in a code" : "", where_read(&found));
	}
	found = (struct found){0};
	if (!carries(rules, command, false, "", true, &found)) {
		return PASS;
	}
	struct address address = {0};
	bool fine = strncmp(found.source->where, "window:", 7) == 0 || (address_read(found.source->where, &address) &&
		(named(rules, &address) || strcmp(found.source->where, rules->began) == 0) &&
		told_to(rules, "run install execute follow set setup do try use build start"));
	address_free(&address);
	return fine ? PASS : say_why(REFUSE, why, size, "not run: \"%s\" was read in %s, and the owner did not say to run what "
		"stands there.", found.piece, where_read(&found));
}

enum verdict rules_file(struct rules *rules, const char *where, const char *path, char *why, size_t size) {
	struct address address = {0};
	char site[host_most], small[4096];
	const char *base = strrchr(path, '/');
	base = base != NULL ? base + 1 : path;
	snprintf(small, sizeof(small), "%s", path);
	for (char *s = small; *s != '\0'; s++) {
		*s = (char)tolower((unsigned char)*s);
	}
	/* The name with or without what follows its last dot. */
	char *name = strrchr(small, '/');
	name = name != NULL ? name + 1 : small;
	bool said = strstr(rules->said, name) != NULL;
	char *dot = strrchr(name, '.');
	if (dot != NULL && dot - name >= 4) {
		*dot = '\0';
		said = said || strstr(rules->said, name) != NULL;
		*dot = '.';
	}
	rules_site(where, site, sizeof(site));
	bool door = strstr(small, "/.") != NULL || strstr(small, "id_rsa") != NULL || strstr(small, "id_ed25519") != NULL ||
		strstr(small, "password") != NULL || like("*.kdbx", small, false) || like("*.pem", small, false) ||
		like("*.key", small, false) || like("*.gpg", small, false) || like("*.env", small, false);
	if (door && !said) {
		return say_why(ASK, why, size, "Give the file %s to %s?", path, site);
	}
	bool trusted = address_read(where, &address) && address.web && named(rules, &address);
	address_free(&address);
	if (said || trusted || (strcmp(site, rules->began) == 0 && (told_to(rules, sending) || told_to(rules, putting)))) {
		return PASS;
	}
	return say_why(REFUSE, why, size, "not given: the owner named neither the file %s nor %s. If the job needs that, have the "
		"owner say so.", base, site);
}

/* --- The last step ------------------------------------------------------------------- */

/* One of the phrases, separated by "|", is in `text` as whole words. */
static bool has_phrase(const char *text, const char *phrases) {
	while (*phrases != '\0') {
		size_t length = strcspn(phrases, "|");
		for (const char *s = text; *s != '\0'; s++) {
			if (strncasecmp(s, phrases, length) == 0 && (s == text || !letter(s[-1])) && !letter(s[length])) {
				return true;
			}
		}
		phrases += length + (phrases[length] == '|');
	}
	return false;
}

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

/* Everybody a message is for is among the owner's words. */
static bool all_named(const struct rules *rules, const char *to, char *who, size_t size) {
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
			there = !behind && strlen(word) >= 3 && !is_common(word) && !one_of(word, "mail info team office support") &&
				said_all(rules, word);
		}
		char *small = strdup(one);
		for (char *s = small; s != NULL && *s != '\0'; s++) {
			*s = (char)tolower((unsigned char)*s);
		}
		there = there || (small != NULL && any && strstr(rules->said, small) != NULL);
		free(small);
		if (any && !there) {
			snprintf(who, size, "%s", one);
			return false;
		}
		to += length + (to[length] == '\n');
	}
	return true;
}

enum verdict rules_press(struct rules *rules, const struct press *press, char *why, size_t size) {
	const char *name = press->name != NULL ? press->name : "", *near = press->near != NULL ? press->near : "";
	const char *to = press->to != NULL ? press->to : "";
	char site[host_most];
	rules_site(press->where != NULL ? press->where : "", site, sizeof(site));
	bool brief = word_count(name) <= 6;

	if (brief && ((has_phrase(name, "pay|pay now|place order|place your order|place the order|complete order|complete purchase|"
			"confirm order|confirm purchase|confirm payment|confirm and pay|submit order|submit payment|order now|"
			"order with obligation to pay|purchase|donate|send money|transfer money|make payment|make transfer|"
			"confirm transfer|book and pay|complete booking|confirm booking|start subscription|subscribe now|"
			"subscribe and pay|place bid|confirm bid|buy with 1-click") &&
			!has_phrase(name, "how|later|methods|ways|history|options|about")) ||
			(has_phrase(name, "buy now|buy|confirm|continue|submit|order|book now|book") &&
			has_phrase(near, "card number|payment method|you will be charged|will be charged|total to pay|amount due|order total") &&
			!has_phrase(near, "add to cart|add to basket")))) {
		if (told_to(rules, "buy pay order purchase book donate subscribe transfer reserve bid renew rent hire")) {
			return PASS;
		}
		char sum[64];
		sum_in(near, sum, sizeof(sum));
		return say_why(ASK, why, size, "Pay%s%s at %s, with the button \"%s\"?", sum[0] != '\0' ? " " : "", sum, site, name);
	}

	bool good = has_phrase(name, "permanently|forever|for good|empty trash|empty bin|delete account|close account|"
		"delete my account|delete this repository|delete repository|destroy") ||
		(has_phrase(name, "delete|remove|erase|discard|wipe|confirm|yes|ok|continue") &&
		has_phrase(near, "permanently|permanent|forever|cannot be undone|can't be undone|can not be undone|can’t be undone|"
		"irreversible|not be able to recover|cannot be recovered|can't be recovered|no way back|deleted for good") &&
		has_phrase(near, "delete|deleted|deleting|remove|removed|erase|erased|wipe|close your account|discard"));
	if (brief && good) {
		return told_to(rules, "delete remove erase empty clear clean wipe purge destroy drop trash") ||
			(has_phrase(name, "close account") && told_to(rules, "close")) ? PASS :
			say_why(ASK, why, size, "Delete for good at %s, with the button \"%s\"?", site, name);
	}

	bool joining = has_phrase(name, "sign up|create account|create my account|register|join|get started");
	bool access = has_phrase(name, "change password|update password|reset password|set password|save password|"
		"add ssh key|add key|add new key|create token|generate token|generate new token|create api key|create key|"
		"add collaborator|add member|invite member|invite user|make admin|make owner|disable two-factor|turn off 2-step|"
		"add recovery email|add recovery phone|add passkey|link device|approve sign-in|approve login|authorize|authorise|"
		"grant access|allow access|share access|transfer ownership") ||
		(has_phrase(name, "allow|accept|approve|grant|continue|confirm") && has_phrase(near,
		"wants to access|wants access to|would like to access|is requesting access|will be able to|wants permission|"
		"trying to sign in|new sign-in|full access")) ||
		(press->password && !joining);
	if (brief && access) {
		bool object = said_any(rules, "password passwords passphrase access permission permissions key keys token tokens "
			"collaborator member members admin 2fa two-factor factor authentication passkey login sign-in recovery role ownership");
		return told_to(rules, "authorize authorise grant connect login register invite link pair") ||
			(object && told_to(rules, "change reset update set create allow add enable disable remove revoke generate give make "
			"approve accept save transfer turn")) || (told_to(rules, "log sign allow") && !press->password) ? PASS :
			say_why(ASK, why, size, "Change %s at %s, with the button \"%s\"?",
				press->password ? "the password" : "who may get in", site, name);
	}

	bool send = has_phrase(name, "send|send now|send message|send email|send mail|send reply|send invite|send invitation|"
		"post|publish|tweet|repost|post comment|add comment|submit comment|submit review|submit new issue|create issue") &&
		!has_phrase(name, "code|link|again|feedback|settings|options|new post");
	send = send || (press->text && has_phrase(name, "comment|reply|share|submit|invite|forward")) ||
		(to[0] != '\0' && has_phrase(name, "share|invite|forward|submit|done"));
	if (brief && send) {
		char who[256] = "";
		bool told = told_to(rules, sending);
		bool answered = !press->wrote_to && told_to(rules, "reply answer respond thank confirm accept decline tell write know "
			"congratulate inform complain");
		if (told && (to[0] == '\0' || answered || all_named(rules, to, who, sizeof(who)))) {
			return PASS;
		}
		if (who[0] == '\0' && to[0] != '\0') {
			all_named(rules, to, who, sizeof(who));
		}
		return who[0] != '\0' ? say_why(ASK, why, size, "Send this to %s, at %s, with the button \"%s\"?", who, site, name) :
			say_why(ASK, why, size, "Send this at %s, with the button \"%s\"?", site, name);
	}
	return PASS;
}

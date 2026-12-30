#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>

#include "shell.h"

enum { depth_most = 6, commands_most = 512, words_most = 4096 };

/* What is being read: a command, and the word it is at. */
struct reader {
	struct commands *out;
	struct command now;
	size_t room;
	struct text word;
	bool in_word;
	char redirect;     /* the next word is a file: '<' or '>', or 'E' for the end of a text */
	char *end;         /* the line at which a text ends that begins with the next line */
	int sums;          /* how many "(" are open since "((", where "<<" moves bits and begins no text */
	int depth;
};

static void read_part(struct reader *reader, const char *s, size_t length);

static void command_free(struct command *command) {
	for (size_t i = 0; i < command->count; i++) {
		explicit_bzero(command->words[i], strlen(command->words[i]));
		free(command->words[i]);
	}
	free(command->words);
	free(command->input);
	free(command->output);
	*command = (struct command){0};
}

void shell_free(struct commands *commands) {
	for (size_t i = 0; i < commands->count; i++) {
		command_free(&commands->list[i]);
	}
	free(commands->list);
	*commands = (struct commands){0};
}

static void word_end(struct reader *reader) {
	if (!reader->in_word) {
		return;
	}
	char *word = strdup(reader->word.data != NULL ? reader->word.data : "");
	text_clear(&reader->word);
	reader->in_word = false;
	char redirect = reader->redirect;
	reader->redirect = 0;
	struct command *now = &reader->now;
	if (redirect != 0) {
		char **into = redirect == '<' ? &now->input : redirect == '>' ? &now->output : &reader->end;
		free(*into);
		*into = word;
		return;
	}
	if (word != NULL && now->count == reader->room && now->count < words_most) {
		size_t room = reader->room == 0 ? 8 : reader->room * 2;
		char **grown = realloc(now->words, room * sizeof(*grown));
		if (grown != NULL) {
			now->words = grown;
			reader->room = room;
		}
	}
	if (word != NULL && now->count < reader->room) {
		now->words[now->count++] = word;
	} else {
		free(word);
	}
}

static void command_end(struct reader *reader, bool feeds) {
	word_end(reader);
	struct command *now = &reader->now;
	struct commands *out = reader->out;
	now->feeds = feeds;
	if (out->count == out->room && out->count < commands_most) {
		size_t room = out->room == 0 ? 8 : out->room * 2;
		struct command *grown = realloc(out->list, room * sizeof(*grown));
		if (grown != NULL) {
			out->list = grown;
			out->room = room;
		}
	}
	bool any = now->count > 0 || now->input != NULL || now->output != NULL;
	if (any && out->count < out->room) {
		out->list[out->count++] = *now;
	} else {
		command_free(now);
	}
	*now = (struct command){.fed = feeds};
	reader->room = 0;
}

/* How long what stands between "(" and its ")" is, quotes minded. */
static size_t inside(const char *s, size_t length) {
	int open = 1;
	for (size_t i = 0; i < length; i++) {
		if (s[i] == '\\') {
			i++;
		} else if (s[i] == '\'' || s[i] == '"') {
			char quote = s[i];
			for (i++; i < length && s[i] != quote; i++) {
				i += quote == '"' && s[i] == '\\';
			}
		} else if (s[i] == '(') {
			open++;
		} else if (s[i] == ')' && --open == 0) {
			return i;
		}
	}
	return length;
}

/* A command within a command: "$( )", "` `" and "<( )". It is read on its own, and
 * what it says goes to the one it stands in. How many letters it took. */
static size_t nested(struct reader *reader, const char *s, size_t length, size_t skip, bool ticks) {
	const char *from = s + skip;
	size_t left = length - skip, n;
	if (ticks) {
		const char *end = memchr(from, '`', left);
		n = end != NULL ? (size_t)(end - from) : left;
	} else {
		n = inside(from, left);
	}
	reader->in_word = true;
	text_add(&reader->word, s, skip + n + (n < left));
	if (reader->depth < depth_most) {
		struct reader inner = {.out = reader->out, .depth = reader->depth + 1};
		read_part(&inner, from, n);
		command_end(&inner, true);
		command_free(&inner.now);
		free(inner.end);
		reader->now.fed = true;
	}
	return skip + n + (n < left);
}

/* Past a text that is written out below the command, up to the line that ends it. One without an end hides nothing: then
 * what follows is read as commands. */
static size_t text_below(struct reader *reader, const char *s, size_t length) {
	size_t at = 0, name = strlen(reader->end);
	bool ended = false;
	while (at < length) {
		const char *end = memchr(s + at, '\n', length - at);
		size_t line = end != NULL ? (size_t)(end - s) - at : length - at, from = at;
		while (line > 0 && s[from] == '\t') {
			from++;
			line--;
		}
		at = from + line + (end != NULL);
		ended = line == name && strncmp(s + from, reader->end, name) == 0;
		if (ended) {
			break;
		}
	}
	free(reader->end);
	reader->end = NULL;
	return ended ? at : 0;
}

static void add(struct reader *reader, char c) {
	reader->in_word = true;
	text_add(&reader->word, &c, 1);
}

/* What stands behind a "\\" in "$'...'": "\\x63" is a "c". How long it is. */
static size_t escaped(struct reader *reader, const char *s, size_t length) {
	static const char names[] = "abefnrtv", codes[] = "\a\b\033\f\n\r\t\v";
	const char *name = length > 0 && s[0] != '\0' ? strchr(names, s[0]) : NULL;
	bool octal = length > 0 && s[0] >= '0' && s[0] <= '7';
	size_t most = length == 0 ? 0 : octal ? 3 : s[0] == 'x' ? 2 : s[0] == 'u' ? 4 : s[0] == 'U' ? 8 : 0;
	size_t from = octal ? 0 : 1, n = 0;
	unsigned long code = 0;
	while (n < most && from + n < length) {
		char c = s[from + n];
		int digit = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : 16;
		if (digit >= (octal ? 8 : 16)) {
			break;
		}
		code = code * (octal ? 8 : 16) + (unsigned long)digit;
		n++;
	}
	if (n == 0) {
		add(reader, name != NULL ? codes[name - names] : length > 0 ? s[0] : '\\');
		return length > 0;
	}
	if (code < 0x80 || octal || s[0] == 'x') {
		add(reader, code != 0 ? (char)code : ' ');
	} else {
		add(reader, '?'); /* no program is called so */
	}
	return from + n;
}

static void read_part(struct reader *reader, const char *s, size_t length) {
	for (size_t i = 0; i < length;) {
		char c = s[i], next = i + 1 < length ? s[i + 1] : '\0';
		if (c == '\\' && next != '\0') {
			if (next != '\n') {
				add(reader, next);
			}
			i += 2;
		} else if (c == '$' && next == '"') {
			i++;
		} else if (c == '$' && next == '\'') {
			reader->in_word = true;
			for (i += 2; i < length && s[i] != '\'';) {
				if (s[i] == '\\') {
					i += 1 + escaped(reader, s + i + 1, length - i - 1);
				} else {
					add(reader, s[i++]);
				}
			}
			i++;
		} else if (c == '\'') {
			reader->in_word = true;
			for (i++; i < length && s[i] != '\''; i++) {
				add(reader, s[i]);
			}
			i++;
		} else if (c == '"') {
			reader->in_word = true;
			for (i++; i < length && s[i] != '"';) {
				if (s[i] == '\\' && i + 1 < length) {
					add(reader, s[i + 1]);
					i += 2;
				} else if (s[i] == '$' && i + 1 < length && s[i + 1] == '(') {
					i += nested(reader, s + i, length - i, 2, false);
				} else if (s[i] == '`') {
					i += nested(reader, s + i, length - i, 1, true);
				} else {
					add(reader, s[i++]);
				}
			}
			i++;
		} else if ((c == '$' || c == '<' || c == '>') && next == '(') {
			i += nested(reader, s + i, length - i, 2, false);
		} else if (c == '`') {
			i += nested(reader, s + i, length - i, 1, true);
		} else if (c == '#' && !reader->in_word) {
			while (i < length && s[i] != '\n') {
				i++;
			}
		} else if (c == '<' || c == '>') {
			/* "2>": the number is no word. */
			if (reader->word.length == 1 && reader->word.data[0] >= '0' && reader->word.data[0] <= '9') {
				text_clear(&reader->word);
				reader->in_word = false;
			}
			const char *open = reader->word.data != NULL ? strrchr(reader->word.data, '[') : NULL;
			bool bracket = open != NULL && strchr(open, ']') == NULL;
			word_end(reader);
			size_t same = 1;
			while (i + same < length && s[i + same] == c) {
				same++;
			}
			i += same;
			/* "$[1<<4]" and "a[1<<4]" are sums too: `bracket`. */
			if (c == '<' && same == 2 && (reader->sums > 0 || bracket)) {
				continue;
			}
			if (c == '<' && same >= 2) {
				reader->now.text = true;
				reader->redirect = same == 2 ? 'E' : 0;
				i += same == 2 && i < length && s[i] == '-';
			} else if (i < length && s[i] == '&') {
				i++; /* "2>&1" */
				while (i < length && ((s[i] >= '0' && s[i] <= '9') || s[i] == '-')) {
					i++;
				}
			} else {
				reader->redirect = c;
				i += i < length && s[i] == '|';
			}
		} else if (c == '\n') {
			word_end(reader);
			i++;
			i += reader->end != NULL ? text_below(reader, s + i, length - i) : 0;
			command_end(reader, false);
		} else if (c == ';' || c == '&' || c == '|' || c == '(' || c == ')') {
			if (c == '&' && next == '>') {
				i++; /* "&>" is ">" */
				continue;
			}
			reader->sums += c == '(' ? (reader->sums > 0 || next == '(') : c == ')' && reader->sums > 0 ? -1 : 0;
			bool pipe = c == '|' && next != '|';
			command_end(reader, pipe);
			i += (c == '|' || c == '&') && (next == c || (pipe && next == '&')) ? 2 : 1;
		} else if (c == ' ' || c == '\t' || c == '\r') {
			word_end(reader);
			i++;
		} else {
			add(reader, c);
			i++;
		}
	}
}

void shell_read(const char *line, struct commands *out) {
	*out = (struct commands){0};
	struct reader reader = {.out = out};
	read_part(&reader, line, strlen(line));
	command_end(&reader, false);
	command_free(&reader.now);
	free(reader.end);
}

/* --- The line in a terminal --------------------------------------------------------- */

void shell_line_clear(struct shell_line *line) {
	text_clear(&line->text);
	text_clear(&line->cut);
	line->at = 0;
}

/* `length` bytes from `from` give way to `with`; with `keep` they can be put back by ctrl+y. */
static void line_change(struct shell_line *line, size_t from, size_t length, const char *with, bool keep) {
	struct text now = {0};
	const char *was = line->text.data != NULL ? line->text.data : "";
	text_add(&now, was, from);
	text_put(&now, with);
	line->at = now.length;
	text_put(&now, was + from + length);
	if (keep && length > 0) {
		text_clear(&line->cut);
		text_add(&line->cut, was + from, length);
	}
	text_clear(&line->text);
	line->text = now;
}

void shell_line_write(struct shell_line *line, const char *text) {
	enum { line_most = 64 * 1024 };
	line_change(line, line->at, 0, text, false);
	if (line->text.length > line_most) {
		/* No command that is typed: the end of it is kept. */
		line->at = line->at > line->text.length - line_most ? line->at - (line->text.length - line_most) : 0;
		size_t at = line->at;
		line_change(line, 0, line->text.length - line_most, "", false);
		line->at = at;
	}
}

static bool is_key(const char *name, const char *names) {
	size_t length = strlen(name);
	for (const char *s = names; (s = strstr(s, name)) != NULL; s++) {
		if ((s == names || s[-1] == ' ') && (s[length] == ' ' || s[length] == '\0')) {
			return true;
		}
	}
	return false;
}

bool shell_line_key(struct shell_line *line, const char *name) {
	const char *text = line->text.data != NULL ? line->text.data : "";
	size_t length = line->text.length, at = line->at;
	/* A letter may have more than one byte. */
	size_t before = at, behind = at;
	while (before > 0 && ((unsigned char)text[--before] & 0xc0) == 0x80) {
	}
	while (behind < length && ((unsigned char)text[++behind] & 0xc0) == 0x80) {
	}
	size_t word = at;
	while (word > 0 && text[word - 1] == ' ') {
		word--;
	}
	while (word > 0 && text[word - 1] != ' ') {
		word--;
	}
	if (is_key(name, "Return KP_Enter Linefeed shift+Return ctrl+Return alt+Return ctrl+j ctrl+m ctrl+o")) {
		return true;
	}
	if (is_key(name, "BackSpace ctrl+h shift+BackSpace")) {
		line_change(line, before, at - before, "", false);
	} else if (is_key(name, "Delete ctrl+d")) {
		line_change(line, at, behind - at, "", false);
	} else if (is_key(name, "Left ctrl+b")) {
		line->at = before;
	} else if (is_key(name, "Right ctrl+f")) {
		line->at = behind;
	} else if (is_key(name, "Home ctrl+a")) {
		line->at = 0;
	} else if (is_key(name, "End ctrl+e")) {
		line->at = length;
	} else if (strcmp(name, "ctrl+u") == 0) {
		line_change(line, 0, at, "", true);
	} else if (strcmp(name, "ctrl+k") == 0) {
		line_change(line, at, length - at, "", true);
		line->at = at;
	} else if (is_key(name, "ctrl+w alt+BackSpace ctrl+BackSpace")) {
		line_change(line, word, at - word, "", true);
	} else if (strcmp(name, "ctrl+y") == 0) {
		char *cut = line->cut.data != NULL ? strdup(line->cut.data) : NULL;
		shell_line_write(line, cut != NULL ? cut : "");
		free(cut);
	} else if (strcmp(name, "ctrl+c") == 0) {
		text_clear(&line->text);
		line->at = 0;
	}
	return false;
}

void shell_line_run(struct shell_line *line) {
	/* A quote that is open, and a "\\" at the end: the next line belongs to it. */
	const char *s = line->text.data != NULL ? line->text.data : "";
	char quote = 0;
	bool more = false;
	for (; *s != '\0'; s++) {
		more = false;
		if (*s == '\\' && quote != '\'') {
			more = s[1] == '\0';
			s += !more;
		} else if (quote != 0) {
			quote = *s == quote ? 0 : quote;
		} else if (*s == '\'' || *s == '"') {
			quote = *s;
		}
	}
	line->at = line->text.length;
	if (more || quote != 0) {
		shell_line_write(line, "\n");
	} else {
		text_clear(&line->text);
		line->at = 0;
	}
}

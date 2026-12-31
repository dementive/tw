#define _GNU_SOURCE
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

enum { deepest = 64 };

struct parser {
	const char *at, *end;
	int depth;
	bool failed;
};

void json_free(struct json *value) {
	for (size_t i = 0; i < value->count; i++) {
		json_free(&value->children[i]);
	}
	free(value->children);
	free(value->string);
	free(value->key);
	*value = (struct json){0};
}

static void space(struct parser *p) {
	while (p->at < p->end && (*p->at == ' ' || *p->at == '\t' || *p->at == '\n' || *p->at == '\r')) {
		p->at++;
	}
}

static bool word(struct parser *p, const char *is) {
	size_t length = strlen(is);
	if ((size_t)(p->end - p->at) < length || memcmp(p->at, is, length) != 0) {
		return false;
	}
	p->at += length;
	return true;
}

/* The four digits after \u, or -1. */
static long digits(struct parser *p) {
	if (p->end - p->at < 4) {
		return -1;
	}
	long code = 0;
	for (int i = 0; i < 4; i++) {
		char c = p->at[i];
		int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
			c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
		if (digit < 0) {
			return -1;
		}
		code = code * 16 + digit;
	}
	p->at += 4;
	return code;
}

static size_t utf8(long code, char *out) {
	if (code < 0x80) {
		out[0] = (char)code;
		return 1;
	}
	if (code < 0x800) {
		out[0] = (char)(0xc0 | code >> 6);
		out[1] = (char)(0x80 | (code & 63));
		return 2;
	}
	if (code < 0x10000) {
		out[0] = (char)(0xe0 | code >> 12);
		out[1] = (char)(0x80 | (code >> 6 & 63));
		out[2] = (char)(0x80 | (code & 63));
		return 3;
	}
	out[0] = (char)(0xf0 | code >> 18);
	out[1] = (char)(0x80 | (code >> 12 & 63));
	out[2] = (char)(0x80 | (code >> 6 & 63));
	out[3] = (char)(0x80 | (code & 63));
	return 4;
}

static char *string(struct parser *p) {
	if (p->at >= p->end || *p->at != '"') {
		p->failed = true;
		return NULL;
	}
	p->at++;
	/* What it becomes is never longer than how it is written, but for a stray
	 * zero byte, and those are refused. */
	const char *close = p->at;
	while (close < p->end && *close != '"') {
		close += *close == '\\' ? 2 : 1;
	}
	char *out = close < p->end ? malloc((size_t)(close - p->at) + 1) : NULL;
	size_t used = 0;
	bool good = true;
	while (out != NULL && *p->at != '"') {
		char c = *p->at++;
		if ((unsigned char)c < ' ') {
			good = false;
			break;
		}
		if (c != '\\') {
			out[used++] = c;
			continue;
		}
		c = *p->at++;
		if (c == 'u') {
			long code = digits(p);
			if (code < 0) {
				good = false;
				break;
			}
			if (code >= 0xd800 && code < 0xdc00 && p->end - p->at >= 6 && p->at[0] == '\\' && p->at[1] == 'u') {
				const char *before = p->at;
				p->at += 2;
				long low = digits(p);
				if (low >= 0xdc00 && low < 0xe000) {
					code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
				} else {
					p->at = before;
				}
			}
			if (code == 0 || (code >= 0xd800 && code < 0xe000)) {
				code = 0xfffd;
			}
			used += utf8(code, out + used);
			continue;
		}
		const char *known = "\"\\/bfnrt", *found = c != '\0' ? strchr(known, c) : NULL;
		if (found == NULL) {
			good = false;
			break;
		}
		out[used++] = "\"\\/\b\f\n\r\t"[found - known];
	}
	if (out == NULL || !good || p->at != close) {
		free(out);
		p->failed = true;
		return NULL;
	}
	p->at++;
	out[used] = '\0';
	return out;
}

static void number(struct parser *p, struct json *out) {
	char buffer[64];
	size_t n = 0;
	while (p->at < p->end && n < sizeof(buffer) - 1 && *p->at != '\0' &&
			strchr("0123456789+-.eE", *p->at) != NULL) {
		buffer[n++] = *p->at++;
	}
	buffer[n] = '\0';
	char *end;
	out->kind = JSON_NUMBER;
	out->number = strtod(buffer, &end);
	p->failed = p->failed || n == 0 || *end != '\0';
}

static void value(struct parser *p, struct json *out);

static void children(struct parser *p, struct json *out, char close) {
	p->at++;
	space(p);
	if (p->at < p->end && *p->at == close) {
		p->at++;
		return;
	}
	size_t room = 0;
	while (!p->failed) {
		if (out->count == room) {
			room = room == 0 ? 8 : room * 2;
			struct json *grown = realloc(out->children, room * sizeof(*grown));
			if (grown == NULL) {
				p->failed = true;
				return;
			}
			out->children = grown;
		}
		struct json child = {0};
		char *key = NULL;
		space(p);
		if (close == '}') {
			key = string(p);
			space(p);
			if (p->at >= p->end || *p->at != ':') {
				p->failed = true;
				free(key);
				return;
			}
			p->at++;
		}
		value(p, &child);
		child.key = key;
		out->children[out->count++] = child;
		space(p);
		if (p->at < p->end && *p->at == close) {
			p->at++;
			return;
		}
		if (p->at >= p->end || *p->at != ',') {
			p->failed = true;
			return;
		}
		p->at++;
	}
}

static void value(struct parser *p, struct json *out) {
	space(p);
	if (p->failed || p->at >= p->end || p->depth >= deepest) {
		p->failed = true;
		return;
	}
	switch (*p->at) {
	case '{':
	case '[':
		out->kind = *p->at == '{' ? JSON_OBJECT : JSON_ARRAY;
		p->depth++;
		children(p, out, *p->at == '{' ? '}' : ']');
		p->depth--;
		break;
	case '"':
		out->kind = JSON_STRING;
		out->string = string(p);
		break;
	case 't':
	case 'f':
		out->kind = JSON_BOOL;
		out->number = *p->at == 't';
		p->failed = !word(p, out->number != 0 ? "true" : "false");
		break;
	case 'n':
		p->failed = !word(p, "null");
		break;
	default:
		number(p, out);
	}
}

bool json_parse(const char *text, size_t length, struct json *out) {
	*out = (struct json){0};
	struct parser p = {.at = text, .end = text + length};
	value(&p, out);
	space(&p);
	if (p.failed || p.at != p.end) {
		json_free(out);
		return false;
	}
	return true;
}

const struct json *json_get(const struct json *object, const char *key) {
	if (object == NULL || object->kind != JSON_OBJECT) {
		return NULL;
	}
	for (size_t i = 0; i < object->count; i++) {
		if (strcmp(object->children[i].key, key) == 0) {
			return &object->children[i];
		}
	}
	return NULL;
}

const struct json *json_at(const struct json *array, double index) {
	if (array == NULL || array->kind != JSON_ARRAY || !(index >= 0 && index < (double)array->count)) {
		return NULL;
	}
	return &array->children[(size_t)index];
}

double json_number(const struct json *value, double fallback) {
	return value != NULL && value->kind == JSON_NUMBER ? value->number : fallback;
}

const char *json_string(const struct json *value, const char *fallback) {
	return value != NULL && value->kind == JSON_STRING ? value->string : fallback;
}

bool json_true(const struct json *value, bool fallback) {
	return value != NULL && value->kind == JSON_BOOL ? value->number != 0 : fallback;
}

size_t json_count(const struct json *array) {
	return array != NULL && array->kind == JSON_ARRAY ? array->count : 0;
}

/* --- Text ------------------------------------------------------------------------- */

bool text_reserve(struct text *text, size_t more) {
	if (text->failed || more > SIZE_MAX / 4 - text->length) {
		text->failed = true;
		return false;
	}
	size_t needed = text->length + more + 1;
	if (needed <= text->room) {
		return true;
	}
	size_t room = text->room * 2 > needed ? text->room * 2 : needed < 64 ? 64 : needed;
	char *grown = realloc(text->data, room);
	if (grown == NULL) {
		text->failed = true;
		return false;
	}
	text->data = grown;
	text->room = room;
	return true;
}

void text_add(struct text *text, const char *bytes, size_t length) {
	if (text_reserve(text, length)) {
		if (length > 0) {
			memcpy(text->data + text->length, bytes, length);
		}
		text->length += length;
		text->data[text->length] = '\0';
	}
}

void text_put(struct text *text, const char *string) {
	text_add(text, string, strlen(string));
}

void text_format(struct text *text, const char *format, ...) {
	va_list args;
	va_start(args, format);
	text_vformat(text, format, args);
	va_end(args);
}

void text_vformat(struct text *text, const char *format, va_list given) {
	if (text->failed) {
		return;
	}
	size_t left = text->room - text->length;
	va_list args;
	va_copy(args, given);
	int length = vsnprintf(left ? text->data + text->length : NULL, left, format, args);
	va_end(args);
	if (length < 0 || (size_t)length >= left) {
		if (left) {
			text->data[text->length] = '\0';
		}
		if (length < 0 || !text_reserve(text, (size_t)length)) {
			text->failed = true;
			return;
		}
		va_copy(args, given);
		vsnprintf(text->data + text->length, (size_t)length + 1, format, args);
		va_end(args);
	}
	text->length += (size_t)length;
}

/* How many bytes of UTF-8 the character at `s` has, 0 if it is none. */
static size_t whole(const unsigned char *s) {
	size_t length = s[0] < 0x80 ? 1 : s[0] >= 0xc2 && s[0] < 0xe0 ? 2 : s[0] >= 0xe0 && s[0] < 0xf0 ? 3 :
		s[0] >= 0xf0 && s[0] < 0xf5 ? 4 : 0;
	for (size_t i = 1; i < length; i++) {
		if ((s[i] & 0xc0) != 0x80) {
			return 0;
		}
	}
	if ((s[0] == 0xe0 && s[1] < 0xa0) || (s[0] == 0xed && s[1] >= 0xa0) || (s[0] == 0xf0 && s[1] < 0x90) ||
			(s[0] == 0xf4 && s[1] >= 0x90)) {
		return 0;
	}
	return length;
}

void text_json(struct text *text, const char *string) {
	if (string == NULL) {
		text_put(text, "null");
		return;
	}
	text_add(text, "\"", 1);
	const unsigned char *s = (const unsigned char *)string, *from = s;
	while (*s != '\0') {
		size_t length = whole(s);
		if (length > 0 && *s >= ' ' && *s != '"' && *s != '\\') {
			s += length;
			continue;
		}
		text_add(text, (const char *)from, (size_t)(s - from));
		if (length == 0) {
			text_put(text, "\xef\xbf\xbd");
		} else if (*s == '\n') {
			text_put(text, "\\n");
		} else if (*s < ' ') {
			text_format(text, "\\u%04x", *s);
		} else {
			text_format(text, "\\%c", *s);
		}
		from = ++s;
	}
	text_add(text, (const char *)from, (size_t)(s - from));
	text_add(text, "\"", 1);
}

void text_value(struct text *text, const struct json *v) {
	switch (v->kind) {
	case JSON_NULL:
		text_put(text, "null");
		break;
	case JSON_BOOL:
		text_put(text, v->number != 0 ? "true" : "false");
		break;
	case JSON_NUMBER:
		/* Infinity is no JSON; what overflowed is as good as the largest. */
		text_format(text, "%.17g", v->number > 1e300 ? 1e300 : v->number < -1e300 ? -1e300 : v->number);
		break;
	case JSON_STRING:
		text_json(text, v->string);
		break;
	case JSON_ARRAY:
	case JSON_OBJECT:
		text_put(text, v->kind == JSON_ARRAY ? "[" : "{");
		for (size_t i = 0; i < v->count; i++) {
			text_put(text, i > 0 ? "," : "");
			if (v->kind == JSON_OBJECT) {
				text_json(text, v->children[i].key);
				text_put(text, ":");
			}
			text_value(text, &v->children[i]);
		}
		text_put(text, v->kind == JSON_ARRAY ? "]" : "}");
	}
}

void text_clear(struct text *text) {
	if (text->data != NULL) {
		explicit_bzero(text->data, text->room);
	}
	free(text->data);
	*text = (struct text){0};
}

/*
 * JSON as text and back: values in a tree, and text built up a piece at a time.
 * Pure, unit tested (tests/agent_test.c) and fuzzed (tests/fuzz/json.c).
 */
#ifndef TW_JSON_H
#define TW_JSON_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>

enum json_kind { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT };

struct json {
	enum json_kind kind;
	double number;         /* a number; of true and false, 1 and 0 */
	char *string;          /* a string's text, in UTF-8 */
	char *key;             /* of an object's member */
	struct json *children; /* array elements or object members, in a row */
	size_t count;
};

/* False if `text` is not one JSON value; `out` is then empty. A character that
 * could not stand in a C string (\u0000) or in UTF-8 (half a surrogate pair)
 * becomes the replacement character. To be freed with json_free(). */
bool json_parse(const char *text, size_t length, struct json *out);
void json_free(struct json *value);

/* All of these take NULL, and a value of another kind, for one that is missing. */
const struct json *json_get(const struct json *object, const char *key);
const struct json *json_at(const struct json *array, double index);
double json_number(const struct json *value, double fallback);
/* The text of a string, or `fallback`. */
const char *json_string(const struct json *value, const char *fallback);
bool json_true(const struct json *value, bool fallback);
/* How many elements an array has. */
size_t json_count(const struct json *array);

/* Text that grows. All zero is empty; without memory it is `failed` and stays
 * as it was. `data` ends with a zero once anything was added. */
struct text {
	char *data;
	size_t length, room;
	bool failed;
};

/* Reserve space for more bytes without changing the length. */
bool text_reserve(struct text *text, size_t more);
void text_add(struct text *text, const char *bytes, size_t length);
void text_put(struct text *text, const char *string);
void text_vformat(struct text *text, const char *format, va_list args) __attribute__((format(printf, 2, 0)));
void text_format(struct text *text, const char *format, ...) __attribute__((format(printf, 2, 3)));
/* A string as JSON has it, with its quotes. NULL becomes null. Bytes that are no
 * UTF-8 become the replacement character. */
void text_json(struct text *text, const char *string);
/* A value as JSON. */
void text_value(struct text *text, const struct json *value);
/* Writes over what was there, and frees it. */
void text_clear(struct text *text);

#endif

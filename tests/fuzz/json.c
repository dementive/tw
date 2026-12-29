#include <string.h>

#include "fuzz.h"
#include "json.h"

/* What it reads, it writes so that it reads the same again. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	char *copy = malloc(size + 1);
	memcpy(copy, data, size);
	struct json value, again;
	if (json_parse(copy, size, &value)) {
		struct text once = {0}, twice = {0};
		text_value(&once, &value);
		if (!json_parse(once.data, once.length, &again)) {
			abort();
		}
		text_value(&twice, &again);
		if (strcmp(once.data, twice.data) != 0) {
			abort();
		}
		text_clear(&once);
		text_clear(&twice);
		json_free(&again);
	}
	json_free(&value);
	free(copy);
	return 0;
}

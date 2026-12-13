#include <string.h>

#include "fuzz.h"
#include "parse.h"

/* What `wpctl` prints, whatever a release of it makes of it. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	char *text = malloc(size + 1);
	if (text == NULL) {
		abort();
	}
	memcpy(text, data, size);
	text[size] = '\0';
	int percent;
	bool muted;
	volume_parse(text, &percent, &muted);
	struct sound_output outputs[8];
	size_t found = outputs_parse(text, outputs, 8);
	if (found > 8) {
		abort();
	}
	for (size_t i = 0; i < found; i++) {
		if (memchr(outputs[i].name, '\0', sizeof(outputs[i].name)) == NULL) {
			abort();
		}
	}
	free(text);
	return 0;
}

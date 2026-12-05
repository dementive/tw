#include "exif.h"
#include "fuzz.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	struct exif exif;
	char text[1024];
	if (exif_parse(data, size, &exif)) {
		exif_describe(&exif, text, sizeof(text));
	}
	if (exif_parse_block(data, size, &exif)) {
		exif_describe(&exif, text, sizeof(text));
	}
	return 0;
}

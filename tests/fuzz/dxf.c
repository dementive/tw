#include "dxf.h"
#include "fuzz.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	struct drawing drawing;
	char error[256];
	if (dxf_load(fuzz_file("a.dxf", data, size), &drawing, error, sizeof(error))) {
		dxf_free(&drawing);
	}
	return 0;
}

#include <string.h>

#include "bus.h"
#include "fuzz.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	long whole = bus_message_size(data, size);
	if (whole <= 0 || (size_t)whole > size) {
		return 0;
	}
	uint8_t *copy = malloc((size_t)whole);
	memcpy(copy, data, (size_t)whole);
	struct bus_message message;
	if (bus_message_parse(copy, (size_t)whole, &message)) {
		struct bus_notify notify;
		bus_notify_read(&message, &notify);
		struct bus_reader body = message.body;
		bus_skip(&body, message.signature);
	}
	free(copy);
	return 0;
}

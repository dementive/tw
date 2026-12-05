#include <stdio.h>

#include "ids.h"

void monitor_id(char *id, size_t size, const char *make, const char *model, const char *serial,
		const char *connector, bool twin) {
	if (make[0] == '\0' || model[0] == '\0') {
		snprintf(id, size, "%s", connector);
		return;
	}
	snprintf(id, size, "%s %s%s%s%s%s", make, model, serial[0] != '\0' ? " " : "", serial,
		twin ? " at " : "", twin ? connector : "");
}

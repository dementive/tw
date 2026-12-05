#include "say.h"

#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

bool verbose;

void say(const char *format, ...) {
	if (!verbose) {
		return;
	}
	char line[4096];
	va_list args;
	va_start(args, format);
	int length = vsnprintf(line, sizeof(line) - 1, format, args);
	va_end(args);
	if (length <= 0) {
		return;
	}
	/* What does not fit is cut off, and the line still ends. */
	size_t used = (size_t)length < sizeof(line) - 2 ? (size_t)length : sizeof(line) - 2;
	line[used] = '\n';
	if (write(2, line, used + 1) < 0) {
		/* nowhere to say it */
	}
}

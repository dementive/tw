#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "format.h"

int name_compare(const char *a, const char *b) {
	while (*a != '\0' && *b != '\0') {
		if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
			/* Numbers by value: skip zeros, then the longer is the larger. */
			const char *start_a = a, *start_b = b;
			while (*a == '0') {
				a++;
			}
			while (*b == '0') {
				b++;
			}
			const char *end_a = a, *end_b = b;
			while (isdigit((unsigned char)*end_a)) {
				end_a++;
			}
			while (isdigit((unsigned char)*end_b)) {
				end_b++;
			}
			if (end_a - a != end_b - b) {
				return end_a - a < end_b - b ? -1 : 1;
			}
			int different = strncmp(a, b, (size_t)(end_a - a));
			if (different != 0) {
				return different;
			}
			/* Equal in value: "01" after "1", so the order is the same each time. */
			if (end_a - start_a != end_b - start_b) {
				return end_a - start_a < end_b - start_b ? -1 : 1;
			}
			a = end_a;
			b = end_b;
			continue;
		}
		int left = tolower((unsigned char)*a), right = tolower((unsigned char)*b);
		if (left != right) {
			return left < right ? -1 : 1;
		}
		a++;
		b++;
	}
	if (*a == '\0' && *b == '\0') {
		return 0;
	}
	return *a == '\0' ? -1 : 1;
}

void size_format(char *out, size_t length, off_t size) {
	static const char *const units[] = {"KiB", "MiB", "GiB", "TiB"};
	if (size < 1024) {
		snprintf(out, length, "%lld %s", (long long)size, size == 1 ? "byte" : "bytes");
		return;
	}
	double value = (double)size / 1024;
	size_t unit = 0;
	while (value >= 1024 && unit + 1 < sizeof(units) / sizeof(units[0])) {
		value /= 1024;
		unit++;
	}
	snprintf(out, length, value < 10 ? "%.1f %s" : "%.0f %s", value, units[unit]);
}

void time_format(char *out, size_t length, time_t then, time_t now) {
	struct tm when, today;
	if (localtime_r(&then, &when) == NULL || localtime_r(&now, &today) == NULL) {
		snprintf(out, length, "?");
		return;
	}
	char clock[16];
	strftime(clock, sizeof(clock), "%H:%M", &when);
	int days = today.tm_yday - when.tm_yday + 365 * (today.tm_year - when.tm_year);
	if (today.tm_year == when.tm_year && days == 0) {
		snprintf(out, length, "Today at %s", clock);
	} else if (days == 1 && today.tm_year == when.tm_year) {
		snprintf(out, length, "Yesterday at %s", clock);
	} else if (today.tm_year == when.tm_year) {
		char date[32];
		strftime(date, sizeof(date), "%e %b", &when);
		const char *trimmed = date + (date[0] == ' ');
		snprintf(out, length, "%s at %s", trimmed, clock);
	} else {
		char date[32];
		strftime(date, sizeof(date), "%e %b %Y", &when);
		snprintf(out, length, "%s", date + (date[0] == ' '));
	}
}

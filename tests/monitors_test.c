/*
 * Unit tests for what tw-monitors calls a screen (apps/monitors/ids.c): two
 * of a model that gives no serial must not be taken for one another, which no
 * headless screen can be made to try.
 */
#include <stdio.h>
#include <string.h>

#include "ids.h"

static int failures;

/* Not assert(): these must still run in release builds, where NDEBUG is set. */
#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static const char *id_of(const char *make, const char *model, const char *serial,
		const char *connector, bool twin) {
	static char id[300];
	monitor_id(id, sizeof(id), make, model, serial, connector, twin);
	return id;
}

int main(void) {
	CHECK(strcmp(id_of("Acme", "Wide 27", "X1", "DP-1", false), "Acme Wide 27 X1") == 0);
	CHECK(strcmp(id_of("Acme", "Wide 27", "", "DP-1", false), "Acme Wide 27") == 0);
	CHECK(strcmp(id_of("Acme", "Wide 27", "", "DP-1", true), "Acme Wide 27 at DP-1") == 0);
	CHECK(strcmp(id_of("Acme", "Wide 27", "", "HDMI-A-1", true), "Acme Wide 27 at HDMI-A-1") == 0);
	/* A serial that two screens share is no better than none. */
	CHECK(strcmp(id_of("Acme", "Wide 27", "0", "DP-2", true), "Acme Wide 27 0 at DP-2") == 0);
	/* With no make or model, the connector says it all already. */
	CHECK(strcmp(id_of("", "", "", "HEADLESS-1", true), "HEADLESS-1") == 0);
	CHECK(strcmp(id_of("Acme", "", "", "eDP-1", false), "eDP-1") == 0);
	if (failures > 0) {
		return 1;
	}
	puts("ok: what screens are called, alike ones told apart");
	return 0;
}

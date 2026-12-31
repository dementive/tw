#include "light.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The first line of <directory>/<name>/<what>; false if there is none. */
static bool line_of(const char *directory, const char *name, const char *what, char *line, size_t size) {
	char path[512];
	if (snprintf(path, sizeof(path), "%s/%s/%s", directory, name, what) >= (int)sizeof(path)) {
		return false;
	}
	FILE *file = fopen(path, "re");
	if (file == NULL) {
		return false;
	}
	bool read = fgets(line, (int)size, file) != NULL;
	fclose(file);
	if (read) {
		line[strcspn(line, "\n")] = '\0';
	}
	return read;
}

static bool number_of(const char *directory, const char *name, const char *what, long *number) {
	char line[32], *end;
	if (!line_of(directory, name, what, line, sizeof(line))) {
		return false;
	}
	errno = 0;
	*number = strtol(line, &end, 10);
	return end != line && *end == '\0' && errno == 0 && *number >= 0 && *number <= 1000000000;
}

static int rank(const char *directory, const char *name, enum light_kind kind) {
	if (kind == LIGHT_KEYBOARD) {
		const char *suffix = "::kbd_backlight";
		size_t length = strlen(name), wanted = strlen(suffix);
		return length >= wanted && strcmp(name + length - wanted, suffix) == 0 ? 1 : 0;
	}
	char type[16];
	if (!line_of(directory, name, "type", type, sizeof(type))) {
		return 1;
	}
	return strcmp(type, "firmware") == 0 ? 4 : strcmp(type, "platform") == 0 ? 3 :
		strcmp(type, "raw") == 0 ? 2 : 1;
}

enum light_found light_find(const char *sys, enum light_kind kind, struct light *light) {
	light->subsystem = kind == LIGHT_SCREEN ? "backlight" : "leds";
	light->name[0] = '\0';
	light->now = light->most = 0;
	char directory[384];
	if (snprintf(directory, sizeof(directory), "%s/class/%s", sys, light->subsystem) >=
			(int)sizeof(directory)) {
		return LIGHT_NONE;
	}
	DIR *devices = opendir(directory);
	if (devices == NULL) {
		return LIGHT_NONE;
	}
	int best = 0;
	for (struct dirent *entry; (entry = readdir(devices)) != NULL;) {
		size_t length = strlen(entry->d_name);
		if (entry->d_name[0] == '.' || length >= sizeof(light->name)) {
			continue;
		}
		int is = rank(directory, entry->d_name, kind);
		/* Of equals the first by name, whatever order they are listed in. */
		if (is > best || (is == best && is > 0 && strcmp(entry->d_name, light->name) < 0)) {
			best = is;
			memcpy(light->name, entry->d_name, length + 1);
		}
	}
	closedir(devices);
	if (best == 0) {
		return LIGHT_NONE;
	}
	if (!number_of(directory, light->name, "brightness", &light->now) ||
			!number_of(directory, light->name, "max_brightness", &light->most) ||
			light->most == 0 || light->now > light->most) {
		return LIGHT_UNREAD;
	}
	return LIGHT_FOUND;
}

bool light_readback(const char *sys, struct light *light) {
	char directory[384];
	return snprintf(directory, sizeof(directory), "%s/class/%s", sys, light->subsystem) < (int)sizeof(directory) &&
		number_of(directory, light->name, "brightness", &light->now) && light->now <= light->most;
}

int light_percent(const struct light *light) {
	return light->most > 0 ? (int)((light->now * 100 + light->most / 2) / light->most) : 0;
}

long light_changed(const struct light *light, const char *change, int least_percent) {
	char *end;
	if (change[0] < '0' || change[0] > '9') {
		return -1;
	}
	errno = 0;
	long amount = strtol(change, &end, 10);
	if (errno != 0 || amount > 1000000000) {
		return -1;
	}
	bool share = *end == '%';
	end += share;
	int way = *end == '+' ? 1 : *end == '-' ? -1 : 0;
	end += way != 0;
	if (*end != '\0' || (share && amount > 100)) {
		return -1;
	}
	if (share) {
		long steps = (light->most * amount + 50) / 100;
		/* A share too small to be a step of the device's is one all the same. */
		amount = steps == 0 && amount > 0 ? 1 : steps;
	}
	long to = way == 0 ? amount : light->now + way * amount;
	long least = (light->most * least_percent + 99) / 100;
	if (way <= 0 && to < least) {
		/* Going down stops there; what is below already does not jump up. */
		to = way < 0 && light->now < least ? light->now : least;
	}
	return to < 0 ? 0 : to > light->most ? light->most : to;
}

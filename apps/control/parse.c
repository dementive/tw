#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>

#include "parse.h"

/* "Volume: 0.40 [MUTED]" */
bool volume_parse(const char *text, int *percent, bool *muted) {
	double value;
	if (sscanf(text, "Volume: %lf", &value) != 1) {
		return false;
	}
	*percent = (int)(value * 100 + 0.5);
	*muted = strstr(text, "MUTED") != NULL;
	return true;
}

/*
 * The outputs as `wpctl status` lists them under Audio, Sinks:
 *   │  *   48. Built-in Audio Analog Stereo        [vol: 0.40]
 * The star is the one in use.
 */
size_t outputs_parse(const char *text, struct sound_output *outputs, size_t room) {
	size_t count = 0;
	bool in_audio = false, in_sinks = false;
	for (const char *line = text; *line != '\0';) {
		const char *end = strchrnul(line, '\n');
		char copy_line[256];
		snprintf(copy_line, sizeof(copy_line), "%.*s", (int)(end - line), line);
		line = *end != '\0' ? end + 1 : end;
		if (strncmp(copy_line, "Audio", 5) == 0) {
			in_audio = true;
			continue;
		}
		if (copy_line[0] != ' ' && copy_line[0] != '\0' && strncmp(copy_line, "Audio", 5) != 0 &&
				(unsigned char)copy_line[0] < 0x80) {
			in_audio = false; /* Video, Settings */
		}
		if (!in_audio) {
			continue;
		}
		if (strstr(copy_line, "Sinks:") != NULL) {
			in_sinks = true;
			continue;
		}
		if (strstr(copy_line, ":") != NULL && strstr(copy_line, "[vol:") == NULL) {
			in_sinks = false; /* the next part: Sources, Filters */
		}
		if (!in_sinks || count == room) {
			continue;
		}
		/* Past the tree's lines and the star to the number. */
		const char *at = copy_line;
		bool chosen = false;
		while (*at != '\0' && !(*at >= '0' && *at <= '9')) {
			chosen = chosen || *at == '*';
			at++;
		}
		int id, used = 0;
		if (sscanf(at, "%d. %n", &id, &used) != 1 || used == 0) {
			continue;
		}
		const char *name = at + used, *name_end = strstr(name, "[vol:");
		size_t length = name_end != NULL ? (size_t)(name_end - name) : strlen(name);
		while (length > 0 && name[length - 1] == ' ') {
			length--;
		}
		outputs[count].id = id;
		outputs[count].chosen = chosen;
		snprintf(outputs[count].name, sizeof(outputs[0].name), "%.*s",
			(int)length, name);
		count++;
	}
	return count;
}

/* brightnessctl -m: "intel_backlight,backlight,400,40%,1000" */
bool light_parse(const char *text, int *now, int *percent, int *most) {
	char device[64], class[32];
	int used = 0;
	if (sscanf(text, "%63[^,\n],%31[^,\n],%d,%d%%,%d%n", device, class, now, percent, most, &used) != 5 ||
			used == 0 || *most <= 0 || *now < 0 || *percent < 0 || *percent > 100) {
		return false;
	}
	return true;
}

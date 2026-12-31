/*
 * apps/light/light.c against made-up devices: which one is taken, what is
 * read of it, and what a change asks for.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "light.h"

static int failures;
#define CHECK(that) \
	do { \
		if (!(that)) { \
			printf("%s:%d: %s\n", __FILE__, __LINE__, #that); \
			failures++; \
		} \
	} while (0)

static char root[] = "light-test.XXXXXX";

static void put(const char *class, const char *name, const char *what, const char *text) {
	char path[512];
	snprintf(path, sizeof(path), "%s/class", root);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/class/%s", root, class);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/class/%s/%s", root, class, name);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/class/%s/%s/%s", root, class, name, what);
	FILE *file = fopen(path, "w");
	CHECK(file != NULL);
	if (file != NULL) {
		fputs(text, file);
		fclose(file);
	}
}

static void device(const char *class, const char *name, const char *type, const char *now,
		const char *most) {
	if (type != NULL) {
		put(class, name, "type", type);
	}
	put(class, name, "brightness", now);
	put(class, name, "max_brightness", most);
}

int main(void) {
	if (mkdtemp(root) == NULL) {
		return 1;
	}
	struct light light;
	CHECK(light_find(root, LIGHT_SCREEN, &light) == LIGHT_NONE);
	device("leds", "input3::capslock", NULL, "0\n", "1\n");
	CHECK(light_find(root, LIGHT_KEYBOARD, &light) == LIGHT_NONE);
	device("leds", "asus::kbd_backlight", NULL, "1\n", "3\n");
	CHECK(light_find(root, LIGHT_KEYBOARD, &light) == LIGHT_FOUND);
	CHECK(strcmp(light.name, "asus::kbd_backlight") == 0 && strcmp(light.subsystem, "leds") == 0);
	CHECK(light.now == 1 && light.most == 3 && light_percent(&light) == 33);
	CHECK(light_changed(&light, "1+", 0) == 2);
	CHECK(light_changed(&light, "1-", 0) == 0);
	CHECK(light_changed(&light, "9+", 0) == 3);
	CHECK(light_changed(&light, "2", 0) == 2);

	/* Of several backlights, the firmware's; of equals, the first by name. */
	device("backlight", "nvidia_0", "raw\n", "5\n", "100\n");
	device("backlight", "intel_backlight", "raw\n", "400\n", "1000\n");
	CHECK(light_find(root, LIGHT_SCREEN, &light) == LIGHT_FOUND);
	CHECK(strcmp(light.name, "intel_backlight") == 0 && light_percent(&light) == 40);
	put("backlight", "intel_backlight", "brightness", "450\n");
	CHECK(light_readback(root, &light) && light_percent(&light) == 45);
	device("backlight", "acpi_video0", "firmware\n", "7\n", "15\n");
	CHECK(light_find(root, LIGHT_SCREEN, &light) == LIGHT_FOUND);
	CHECK(strcmp(light.name, "acpi_video0") == 0 && light_percent(&light) == 47);

	struct light screen = {.subsystem = "backlight", .name = "x", .now = 400, .most = 1000};
	CHECK(light_changed(&screen, "5%+", 0) == 450);
	CHECK(light_changed(&screen, "5%-", 0) == 350);
	CHECK(light_changed(&screen, "100%-", 0) == 0);
	CHECK(light_changed(&screen, "100%-", 5) == 50);
	CHECK(light_changed(&screen, "100%+", 5) == 1000);
	CHECK(light_changed(&screen, "40%", 0) == 400);
	CHECK(light_changed(&screen, "0", 5) == 50);
	/* Already below the least: down goes nowhere, up goes up. */
	screen.now = 10;
	CHECK(light_changed(&screen, "5%-", 5) == 10);
	CHECK(light_changed(&screen, "5%+", 5) == 60);
	/* Fewer steps than a hundred: a share still moves. */
	struct light coarse = {.subsystem = "backlight", .name = "x", .now = 7, .most = 15};
	CHECK(light_changed(&coarse, "5%+", 0) == 8);
	CHECK(light_changed(&coarse, "1%-", 0) == 6);
	const char *wrong[] = {"", "+5%", "5%%", "%", "five", "5+-", "101%", "-1",
		"99999999999999999999", "5 +"};
	for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
		CHECK(light_changed(&screen, wrong[i], 0) == -1);
	}

	/* One that says what is no level. */
	const char *bad[][2] = {{"x\n", "100\n"}, {"", "100\n"}, {"5\n", "0\n"}, {"101\n", "100\n"},
		{"-1\n", "100\n"}, {"5 of 100\n", "100\n"}};
	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		device("backlight", "acpi_video0", NULL, bad[i][0], bad[i][1]);
		CHECK(light_find(root, LIGHT_SCREEN, &light) == LIGHT_UNREAD);
	}

	char command[64];
	snprintf(command, sizeof(command), "rm -rf %s", root);
	CHECK(system(command) == 0);
	if (failures != 0) {
		return 1;
	}
	puts("ok: which light is taken, what is read of it, and what a change asks for");
	return 0;
}

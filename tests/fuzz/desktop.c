#include "apps.h"
#include "fuzz.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
	static char dir[300];
	if (dir[0] == '\0') {
		snprintf(dir, sizeof(dir), "%s/applications", fuzz_dir());
		mkdir(dir, 0700);
	}
	fuzz_file("applications/a.desktop", data, size);
	struct apps apps;
	apps_load(&apps, fuzz_dir());
	static char first[] = "/tmp/a file", second[] = "/tmp/b";
	char *paths[] = {first, second};
	for (size_t i = 0; i < apps.count; i++) {
		argv_free(app_argv(&apps.list[i], paths, 2));
		app_takes_many(&apps.list[i]);
	}
	size_t found[4];
	apps_for(&apps, "text/plain", found, 4);
	apps_free(&apps);
	return 0;
}

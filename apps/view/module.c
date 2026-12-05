#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "module.h"

/* The module's file: beside the program if it is there, else installed. */
static void module_path(const char *name, char *path, size_t length) {
	char program[4096];
	ssize_t got = readlink("/proc/self/exe", program, sizeof(program) - 1);
	program[got > 0 ? got : 0] = '\0';
	char *slash = strrchr(program, '/');
	if (slash != NULL) {
		*slash = '\0';
		snprintf(path, length, "%s/%s.so", program, name);
		if (access(path, F_OK) == 0) {
			return;
		}
	}
	snprintf(path, length, "%s/%s.so", VIEW_MODULE_DIR, name);
}

const void *module_symbol(const char *name, const char *symbol, char *error, size_t error_length) {
	char path[4200];
	module_path(name, path, sizeof(path));
	/* Never closed: loading it again only counts it once more. */
	void *module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	const void *found = module != NULL ? dlsym(module, symbol) : NULL;
	if (found == NULL) {
		const char *why = dlerror();
		snprintf(error, error_length, "This format needs tw rebuilt: %s", why != NULL ? why : name);
	}
	return found;
}

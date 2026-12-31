#ifndef TW_SYSROOT_H
#define TW_SYSROOT_H

#include <stdlib.h>

/* Tests point the hardware readers at their own devices. */
static inline const char *sys_root(void) {
	const char *sys = getenv("TW_SYS");
	return sys != NULL ? sys : "/sys";
}

#endif

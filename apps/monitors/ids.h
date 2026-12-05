/*
 * What a screen is called in the file tw-monitors keeps. Pure, unit tested.
 */
#ifndef TW_MONITORS_IDS_H
#define TW_MONITORS_IDS_H

#include <stdbool.h>
#include <stddef.h>

/* "<make> <model> <serial>", the same as tw names it in machines.h, or the
 * connector if it gives no make and model. `twin`: another screen plugged in
 * would be called the same (two of a model that gives no serial), so the
 * connector is added to tell them apart. */
void monitor_id(char *id, size_t size, const char *make, const char *model, const char *serial,
	const char *connector, bool twin);

#endif

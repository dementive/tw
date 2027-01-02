#ifndef TW_CLUSTER_H
#define TW_CLUSTER_H
#include "draw.h"
#include <vterm.h>

bool cluster_draw(struct picture *row, int x, int width, int baseline, int size,
	const VTermScreenCell *cell, uint32_t colour);
void cluster_close(void);
#endif

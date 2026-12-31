#ifndef TW_VIEW_ZOOM_H
#define TW_VIEW_ZOOM_H

/* Keep the point at this offset from the centre under the pointer. The
 * caller has already turned the offset into the axes of the content. */
static inline double zoom_centre(double centre, double offset, double before, double after) {
	return centre + offset / before - offset / after;
}

#endif

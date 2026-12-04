/*
 * The part of a picture's Exif that is worth showing: which way up it is, the
 * camera, when, and how it was shot. Read from the TIFF structure an Exif
 * block holds, with every offset checked against the end of what there is.
 */
#ifndef TW_VIEW_EXIF_H
#define TW_VIEW_EXIF_H

#include <stdbool.h>
#include <stddef.h>

struct exif {
	int orientation;          /* 1 to 8 as Exif has them; 1 is upright; 0 if not said */
	char make[48], model[64], lens[64];
	char taken[24];           /* "2026:11:03 14:21:09" */
	double exposure;          /* seconds, or 0 */
	double aperture;          /* the f-number, or 0 */
	double focal;             /* millimetres, or 0 */
	int iso;
	bool any;                 /* something was read */
};

/* `tiff` starts at the byte order mark ("II" or "MM"). */
bool exif_parse(const unsigned char *tiff, size_t size, struct exif *out);
/* An Exif block as a JPEG or HEIF keeps it: "Exif\0\0" and then the TIFF, or
 * four bytes of offset and then the TIFF. Finds the TIFF. */
bool exif_parse_block(const unsigned char *block, size_t size, struct exif *out);
/* "Label\tvalue" lines for the information panel, into `out`. */
void exif_describe(const struct exif *exif, char *out, size_t length);

#endif

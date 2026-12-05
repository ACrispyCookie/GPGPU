#ifndef SLIDES_H
#define SLIDES_H

/* What the kernels (slides.c) and the host program (host.c) share. */

#include "slides_generated.h" /* SLIDES_ASSET_WORDS, written by generate.py */

#define SLIDES_WIDTH  1280
#define SLIDES_HEIGHT 720
#define SLIDES_PIXELS (SLIDES_WIDTH * SLIDES_HEIGHT)

/* A glyph of a text is a quad of SLIDES_QUAD_WORDS words in the assets:
 * x and y of its top-left from the text's top-left, its width and height in
 * pixels, and the byte offset of its coverage (one byte a pixel, row by row)
 * from the start of the assets. */
#define SLIDES_QUAD_WORDS 5

/* Fixed point: scales are Q16, opacities 0..256. */
#define SLIDES_ONE    65536
#define SLIDES_OPAQUE 256

#endif /* SLIDES_H */

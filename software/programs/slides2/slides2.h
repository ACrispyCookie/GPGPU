#ifndef SLIDES_H
#define SLIDES_H

/* What the kernels (slides2.c) and the host program (host.c) share. */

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

/* The 3D board. Each frame the host turns the board into spans: for every row
 * of the rectangle it draws, the runs of pixels that show one face, left to
 * right, in slides_board_segs from the row's entry in slides_board_rows
 * (first span | count << 20). A span is SLIDES_SPAN_WORDS words:
 *
 *   0  x0 | x1 << 16      its pixels x0 <= x < x1
 *   1  u, 2  v            the texel at the centre of pixel x0, Q16
 *   3  du, 4  dv          the step from one pixel to the next, Q16
 *   5  the texture: its first pixel's offset in the assets
 *   6  its width | shade << 16 (0..256)
 *
 * A flat face is a texture of one pixel with du = dv = 0. */
#define SLIDES_SPAN_WORDS 7
#define SLIDES_ROW_SPANS  32   /* spans in a row at most */
#define SLIDES_SPANS_MAX  (SLIDES_HEIGHT * SLIDES_ROW_SPANS)

#endif /* SLIDES_H */

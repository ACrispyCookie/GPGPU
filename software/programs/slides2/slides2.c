/*
 * slides: the kernels. The host program (host.c) decides what each frame
 * shows; these only draw. The GPU cannot read a framebuffer, and blending
 * needs what is already there, so the slide is drawn in slides_canvas, a
 * 1280 x 720 buffer in GMEM, and copied to a framebuffer from there:
 *
 *   slides_fill       a colour, or the rows of a background gradient
 *   slides_blit       an image, scaled and with an opacity
 *   slides_text       the glyphs of a text, anti-aliased, scaled and with an opacity
 *   slides_copy       a rectangle of the canvas to a framebuffer
 *   slides_crossfade  the mix of two whole buffers to a framebuffer (the fade transition)
 *   slides_board      the 3D board: the spans of its faces, textured and lit
 *
 * A block draws 32 neighbouring pixels of one row, one a lane. The host
 * clips every rectangle to the screen, so rows are always inside the buffer;
 * a lane past the right edge of its rectangle reads and writes its own word
 * of slides_scratch instead, so that no two lanes write the same pixel.
 */
#include "gpgpu_device.h"
#include "gpgpu_math.h"
#include "slides2.h"

/* Images, glyph coverage and glyph quads: the host copies them in at start. */
GPGPU_DEVICE unsigned int slides_assets[SLIDES_ASSET_WORDS];
/* Where the slide is drawn, and the slide before it during a fade transition. */
GPGPU_DEVICE unsigned int slides_canvas[SLIDES_PIXELS];
GPGPU_DEVICE unsigned int slides_old[SLIDES_PIXELS];
/* Where a lane outside its rectangle reads and writes. */
GPGPU_DEVICE unsigned int slides_scratch[GPGPU_NUM_CORES];
/* The board's spans for this frame (slides2.h): the host writes them before each slides_board. */
GPGPU_DEVICE unsigned int slides_board_rows[SLIDES_HEIGHT];
GPGPU_DEVICE unsigned int slides_board_segs[SLIDES_SPANS_MAX * SLIDES_SPAN_WORDS];
/* The spans of the block's row, and a word for each lane past their end. */
GPGPU_SHARED unsigned int board_row[SLIDES_ROW_SPANS * SLIDES_SPAN_WORDS + GPGPU_NUM_CORES];

/* src over dst with opacity a (0..256): red and blue in one multiply, green in another. */
INLINE unsigned int mix(unsigned int src, unsigned int dst, unsigned int a)
{
    unsigned int na = SLIDES_OPAQUE - a;
    unsigned int rb = ((src & 0xFF00FFu) * a + (dst & 0xFF00FFu) * na) >> 8;
    unsigned int g = ((src & 0x00FF00u) * a + (dst & 0x00FF00u) * na) >> 8;

    return (rb & 0xFF00FFu) | (g & 0x00FF00u);
}

/* The pixel's word, or the lane's scratch word when inside is 0. */
INLINE unsigned int *target(unsigned int *pixel, int inside)
{
    return (unsigned int *)select_mask(inside, (int)pixel, (int)(slides_scratch + gpgpu_thread_idx()));
}

/*
 * Columns x0 .. x0 + w - 1 of rows y0 .. y0 + rows - 1: the colour of the
 * row from `rows` (a table of 720 colours, for a gradient), or `color` when
 * rows is null, over what is there with opacity `alpha`.
 * Launch over gpgpu_dim3((w + 31) / 32, rows).
 */
GPGPU_GLOBAL void slides_fill(unsigned int *dst, int x0, int y0, int w, const unsigned int *rows, unsigned int color,
                              unsigned int alpha)
{
    const int y = y0 + (int)gpgpu_block_idx_y();
    const int column = (int)gpgpu_block_idx_x() * 32 + (int)gpgpu_thread_idx();
    const unsigned int c = rows ? rows[y] : color; /* the same in every lane */
    unsigned int *p = target(dst + y * SLIDES_WIDTH + x0 + column, mask_of(column < w));

    if (alpha >= SLIDES_OPAQUE)
        *p = c;
    else
        *p = mix(c, *p, alpha);
}

/*
 * An image of iw x ih pixels (0xAARRGGBB) with its top-left at (ox, oy),
 * scaled by 1 / inv (inv in Q16), with opacity alpha, inside columns
 * x0 .. x0 + w - 1 of rows y0 .. Launch over gpgpu_dim3((w + 31) / 32, rows).
 */
GPGPU_GLOBAL void slides_blit(unsigned int *dst, int x0, int y0, int w, const unsigned int *image, int iw, int ih,
                              int ox, int oy, int inv, unsigned int alpha)
{
    const int y = y0 + (int)gpgpu_block_idx_y();
    const int column = (int)gpgpu_block_idx_x() * 32 + (int)gpgpu_thread_idx();
    const int x = x0 + column;
    const int v = ((y - oy) * inv) >> 16; /* the same in every lane */

    if (v < 0 || v >= ih)
        return;
    int u = ((x - ox) * inv) >> 16;
    const int inside = mask_of(column < w) & mask_of(u >= 0) & mask_of(u < iw);
    u = select_mask(inside, u, 0);
    const unsigned int s = image[v * iw + u];
    unsigned int a = s >> 24;
    a = ((a + (a >> 7)) * alpha) >> 8; /* 0..255 to 0..256, times the opacity */
    unsigned int *p = target(dst + y * SLIDES_WIDTH + x, inside);
    *p = mix(s, *p, a);
}

/*
 * The glyphs of a text (`count` quads, slides2.h) with the text's top-left at
 * (ox, oy), scaled by sc (Q16; inv = 1 / sc), in `color` with opacity alpha,
 * inside the clip x0 <= x < x1, y0 <= y < y1. Block (cx, row, g) draws chunk
 * cx of row `row` of glyph g. Launch over
 * gpgpu_dim3(chunks, rows, count): chunks * 32 and rows at least the widest
 * and the tallest scaled glyph.
 */
GPGPU_GLOBAL void slides_text(unsigned int *dst, const int *quads, const unsigned char *atlas, int ox, int oy, int sc,
                              int inv, unsigned int color, unsigned int alpha, int x0, int y0, int x1, int y1)
{
    const int *q = quads + gpgpu_block_idx_z() * SLIDES_QUAD_WORDS;
    const int gw = q[2], gh = q[3];
    const int gx = ox + ((q[0] * sc) >> 16), gy = oy + ((q[1] * sc) >> 16);
    const int w = (gw * sc + 65535) >> 16, h = (gh * sc + 65535) >> 16;
    const int row = (int)gpgpu_block_idx_y(), y = gy + row;

    /* Every test here is the same in every lane */
    if (row >= h || y < y0 || y >= y1)
        return;
    const int left = gx > x0 ? gx : x0, right = gx + w < x1 ? gx + w : x1;
    const int start = left + (int)gpgpu_block_idx_x() * 32;
    if (start >= right)
        return;
    int v = (row * inv) >> 16;
    v = v < gh ? v : gh - 1;

    const int x = start + (int)gpgpu_thread_idx();
    const int inside = mask_of(x < right);
    int u = ((x - gx) * inv) >> 16;
    u = select_mask(inside & mask_of(u < gw), u, gw - 1);
    const unsigned int coverage = atlas[q[4] + v * gw + u];
    const unsigned int a = ((coverage + (coverage >> 7)) * alpha) >> 8;
    unsigned int *p = target(dst + y * SLIDES_WIDTH + x, inside);
    *p = mix(color, *p, a);
}

/* Columns x0 .. x0 + w - 1 of rows y0 .. of src to dst.
 * Launch over gpgpu_dim3((w + 31) / 32, rows). */
GPGPU_GLOBAL void slides_copy(unsigned int *dst, const unsigned int *src, int x0, int y0, int w)
{
    const int column = (int)gpgpu_block_idx_x() * 32 + (int)gpgpu_thread_idx();
    const int i = (y0 + (int)gpgpu_block_idx_y()) * SLIDES_WIDTH + x0 + column;
    const int inside = mask_of(column < w);

    *target(dst + i, inside) = *target((unsigned int *)src + i, inside);
}

/* dst = from, mixed towards to by t (0..256), over whole rows.
 * Launch over gpgpu_dim3(SLIDES_WIDTH / 32, SLIDES_HEIGHT). */
GPGPU_GLOBAL void slides_crossfade(unsigned int *dst, const unsigned int *from, const unsigned int *to, unsigned int t)
{
    const int i = (int)gpgpu_block_idx_y() * SLIDES_WIDTH + (int)gpgpu_block_idx_x() * 32 + (int)gpgpu_thread_idx();

    dst[i] = mix(to[i], from[i], t);
}

/* A colour times shade (0..256). */
INLINE unsigned int shaded(unsigned int c, unsigned int shade)
{
    return ((((c & 0xFF00FFu) * shade) >> 8) & 0xFF00FFu) | ((((c & 0x00FF00u) * shade) >> 8) & 0x00FF00u);
}

/*
 * The board in rows y0 .. of columns x0 .. x0 + w - 1: block row r draws row
 * y0 + r from its spans (slides2.h), 32 pixels at a time. A pixel takes the
 * texel of the span it is in, unless the texel is transparent (the rounded
 * corners of the PCB); a pixel in no span keeps what is in the canvas.
 * Launch over gpgpu_dim3(1, rows).
 */
GPGPU_GLOBAL void slides_board(unsigned int *dst, const unsigned int *rows, const unsigned int *segs,
                               const unsigned int *assets, int x0, int y0, int w)
{
    const int r = (int)gpgpu_block_idx_y();
    const unsigned int head = rows[r];
    const int n = (int)(head >> 20);
    const int lane = (int)gpgpu_thread_idx();

    if (n == 0)
        return;

    /* The row's spans into shared memory, 32 words at a time; a lane past
     * their end reads the first word and writes its own spare word. */
    const unsigned int *src = segs + (head & 0xFFFFFu) * SLIDES_SPAN_WORDS;
    const int words = n * SLIDES_SPAN_WORDS;
    for (int i = 0; i < words; i += 32) {
        const int k = i + lane;
        const int in = mask_of(k < words);
        board_row[select_mask(in, k, SLIDES_ROW_SPANS * SLIDES_SPAN_WORDS + lane)] = src[select_mask(in, k, 0)];
    }

    const int y = y0 + r;
    int first = 0; /* the first span that can reach this chunk */
    for (int c = 0; c < w; c += 32) {
        const int x = x0 + c + lane, end = x0 + c + 32;
        unsigned int color = 0;
        int covered = 0, hit = 0;

        /* Every value read here is the same in every lane. */
        for (int k = first; k < n; k++) {
            const unsigned int *g = board_row + k * SLIDES_SPAN_WORDS;
            const unsigned int span = g[0];
            const int sx0 = (int)(span & 0xFFFFu), sx1 = (int)(span >> 16);
            if (sx0 >= end)
                break;
            if (sx1 <= end)
                first = k + 1;
            hit = 1;
            const int in = mask_of(x >= sx0) & mask_of(x < sx1);
            const int d = x - sx0;
            const int u = (int)g[1] + d * (int)g[3];
            const int v = (int)g[2] + d * (int)g[4];
            const unsigned int info = g[6];
            const int texel = select_mask(in, (v >> 16) * (int)(info & 0xFFFFu) + (u >> 16), 0);
            const unsigned int t = assets[g[5] + (unsigned int)texel];
            const int show = in & mask_of(t >= 0x80000000u);
            color = (unsigned int)select_mask(show, (int)shaded(t, info >> 16), (int)color);
            covered |= show;
        }
        if (hit)
            *target(dst + y * SLIDES_WIDTH + x, covered & mask_of(c + lane < w)) = color;
    }
}

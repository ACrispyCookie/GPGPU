/*
 * menu: one frame of the program menu.
 *
 * Block y of the grid draws row y: launch it over gpgpu_dim3(1, MENU_H). The
 * host describes each row (menu_row_t): its background, the selection bar's
 * color and the line of text that crosses it. The lanes draw 32 neighbouring
 * pixels at a time.
 *
 * Lanes branch with lane 0 (no divergence), so everything that differs
 * between lanes is computed straight through, with masks from mask_of(): its
 * empty asm keeps GCC (16 does) from turning the selects back into branches.
 */
#include "gpgpu_device.h"
#include "gpgpu_math.h"
#include "menu.h"
#include "menu_font.h"

GPGPU_CONSTANT const uint32_t menu_font[MENU_FONT_WORDS] = MENU_FONT_INIT;

GPGPU_DEVICE menu_row_t menu_rows[MENU_H];
GPGPU_DEVICE menu_line_t menu_lines[MENU_LINES];

GPGPU_GLOBAL void menu_draw(unsigned int *fb, const menu_row_t *rows, const menu_line_t *lines,
                            const uint32_t *font, unsigned int frame, unsigned int bar_x0, unsigned int bar_w)
{
    const unsigned int y = gpgpu_block_idx_y();
    const menu_row_t *r = rows + y;
    const unsigned int bg = r->bg, bar = r->bar, fg = r->fg, glyph_row = r->glyph_row;
    const menu_line_t *line = lines + r->line;
    const unsigned int x0 = line->x0, shift = line->shift, cols = line->cols;
    const uint8_t *text = line->text;
    const unsigned int word = glyph_row >> 2, byte = 8u * (glyph_row & 3u);
    /* A row without the bar has bar == bg: no bar, so no edge in the shimmer.
     * The same in every lane of the block. */
    const unsigned int width = bar != bg ? bar_w : 0u;
    volatile unsigned int *out = fb + y * MENU_W;

    for (unsigned int base = 0; base < MENU_W; base += gpgpu_block_dim()) {
        const unsigned int x = base + gpgpu_thread_idx();

        /* Background: the bar, or the row's color with a slow diagonal
         * shimmer (a triangle wave, 0..7 added to each channel). */
        const unsigned int in_bar = (unsigned int)mask_of(x - bar_x0 < width);
        const unsigned int t = (x + (y >> 1) + 3u * frame) & 0x1FFu;
        const unsigned int wave = ((t ^ (0u - (t >> 8))) & 0xFFu) >> 5;
        const unsigned int color = (bar & in_bar) | ((bg + wave * 0x010101u) & ~in_bar);

        /* Text: the glyph's bit for this pixel, 0 outside the line. */
        const unsigned int lx = x - x0;
        const unsigned int col = lx >> (3u + shift);
        const unsigned int inside = (unsigned int)mask_of(col < cols);
        const unsigned int ch = text[col & inside];
        const unsigned int bits = font[ch * 4u + word] >> byte;
        const unsigned int on = (bits >> (7u - ((lx >> shift) & 7u))) & 1u & inside;
        const unsigned int mask = (unsigned int)mask_of((int)on);

        out[x] = (fg & mask) | (color & ~mask);
    }
}

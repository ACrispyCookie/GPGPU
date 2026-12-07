#ifndef MENU_PROGRAM_H
#define MENU_PROGRAM_H

/* What the kernel (menu.c) and the host program (host.c) share. */

#include "gpgpu_types.h"

#define MENU_W     1280u
#define MENU_H     720u
#define MENU_COLS  128u  /* characters in a line: an info line is up to 95 (apps.txt) */
#define MENU_LINES 32u   /* line 0 is empty: the rows without text use it */

/* One row of the screen: its colors, and the line of text that crosses it. */
typedef struct {
    uint32_t bg;        /* 0x00RRGGBB, outside the selection bar */
    uint32_t bar;       /* inside the bar (bar_x0 .. bar_x0 + bar_w) */
    uint32_t fg;        /* the text */
    uint32_t line;      /* index into the lines */
    uint32_t glyph_row; /* row of the 8 x 16 glyphs, 0..15 */
} menu_row_t;

/* A line of text: 8 x 16 glyphs scaled by 1 << shift, from x0. */
typedef struct {
    uint32_t x0;
    uint32_t shift;
    uint32_t cols;
    uint32_t pad;
    uint8_t text[MENU_COLS];
} menu_line_t;

#endif /* MENU_PROGRAM_H */

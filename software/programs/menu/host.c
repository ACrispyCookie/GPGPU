/*
 * menu: the program menu of the SD card, drawn by the GPU.
 *
 * The monitor runs it at power-on with the programs of apps.txt
 * (software/host/xc7z020/gpgpu_sd.c) and runs the one it returns:
 *
 *   gpgpu_main(sel=<n> status=<s> "title|info" ...) [auto=<frames>]
 *
 *   returns 100 + n to run program n, 99 to leave for the UART monitor
 *
 * Keys on the console: up/down (arrows, w/s, k/j), Enter or space to run,
 * 1..9 to run that one, m for the monitor. auto=<frames> picks the selection
 * by itself after that many frames, for the simulator.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpgpu.h"
#include "menu.h"
#include "menu_kernels.h"

#define MAX_ITEMS    24
#define VISIBLE      7          /* items on the screen at once */
#define ITEM_TOP     176u       /* y of the first item */
#define ITEM_STEP    68u        /* pixels from one item to the next */
#define ITEM_HEIGHT  60u        /* the bar */
#define BAR_X0       96u
#define BAR_W        (MENU_W - 2u * BAR_X0)
#define TEXT_X       (BAR_X0 + 32u)

#define EXIT_MONITOR 99
#define EXIT_RUN     100

/* Colors: the project's yellow on near-black. */
#define C_BG_TOP     0x0E0E12u
#define C_BG_BOTTOM  0x1B1B24u
#define C_BAR        0x2B2A1Cu
#define C_ACCENT     0xF5C518u
#define C_TITLE_TOP  0xFFE066u
#define C_TITLE_BOT  0xF29E1Fu
#define C_TEXT       0xE9E9EEu
#define C_DIM        0x8A8A99u

static menu_row_t rows[MENU_H];
static menu_line_t lines[MENU_LINES];
static unsigned int line_count;

static char titles[MAX_ITEMS][96], infos[MAX_ITEMS][96];
static int items;
static gpgpu_properties_t menu_props_;

/* ---- Layout ------------------------------------------------------------ */

static unsigned int lerp_color(unsigned int a, unsigned int b, unsigned int t, unsigned int n)
{
    unsigned int c = 0;
    for (unsigned int s = 0; s < 24; s += 8) {
        int ca = (int)((a >> s) & 0xFFu), cb = (int)((b >> s) & 0xFFu);
        c |= (unsigned int)(ca + (cb - ca) * (int)t / (int)n) << s;
    }
    return c;
}

/* A line of text at y; x0 of ~0u centres it. Fills the rows it crosses, with
 * fg, or a gradient from fg to fg2 down the glyphs. */
static void text(unsigned int x0, unsigned int y, unsigned int shift, const char *s, unsigned int fg, unsigned int fg2)
{
    if (line_count == MENU_LINES)
        return;
    menu_line_t *line = &lines[line_count];
    unsigned int n = (unsigned int)strlen(s), max = (MENU_W >> (3u + shift));
    if (n > MENU_COLS)
        n = MENU_COLS;
    if (n > max)
        n = max;
    memset(line, 0, sizeof *line);
    for (unsigned int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        line->text[i] = c >= 32 && c < 127 ? c : '?';
    }
    line->cols = n;
    line->shift = shift;
    line->x0 = x0 != ~0u ? x0 : (MENU_W - (n << (3u + shift))) / 2u;
    for (unsigned int r = 0; r < (16u << shift) && y + r < MENU_H; r++) {
        rows[y + r].line = line_count;
        rows[y + r].glyph_row = r >> shift;
        rows[y + r].fg = lerp_color(fg, fg2, r >> shift, 15u);
    }
    line_count++;
}

/* The rows' backgrounds, and the bar from bar_y (none when ~0u). */
static void background(unsigned int bar_y)
{
    memset(lines, 0, sizeof lines);
    line_count = 1; /* line 0: no text */
    for (unsigned int y = 0; y < MENU_H; y++) {
        unsigned int bg = lerp_color(C_BG_TOP, C_BG_BOTTOM, y, MENU_H);
        rows[y] = (menu_row_t){.bg = bg, .bar = bg, .fg = C_TEXT, .line = 0, .glyph_row = 0};
        if (y >= 148u && y < 150u)
            rows[y].bg = rows[y].bar = lerp_color(bg, C_ACCENT, 1, 3);
        if (bar_y != ~0u && y >= bar_y && y < bar_y + ITEM_HEIGHT)
            rows[y].bar = y >= bar_y + ITEM_HEIGHT - 3u ? C_ACCENT : C_BAR;
    }
}

static void header(const gpgpu_properties_t *props)
{
    char subtitle[96];
    unsigned int khz = props->clock_khz;
    snprintf(subtitle, sizeof subtitle, "%u lanes  -  RV32IM  -  %u.%02u MHz  -  this menu is drawn by the GPU",
             (unsigned)props->lanes, khz / 1000u, (khz % 1000u) / 10u);
    text(~0u, 28u, 2u, "RISC-V GPGPU", C_TITLE_TOP, C_TITLE_BOT);
    text(~0u, 112u, 0u, subtitle, C_DIM, C_DIM);
}

static void layout(int selected, int first, unsigned int bar_y, unsigned int frame, int status)
{
    background(bar_y);
    header(&menu_props_);
    for (int i = first; i < items && i < first + VISIBLE; i++) {
        unsigned int y = ITEM_TOP + (unsigned int)(i - first) * ITEM_STEP;
        char label[100];
        snprintf(label, sizeof label, "%d  %s", i + 1, titles[i]);
        unsigned int fg = i == selected ? C_ACCENT : C_TEXT;
        text(TEXT_X, y + 6u, 1u, label, fg, fg);
        text(TEXT_X + 48u, y + 40u, 0u, infos[i], C_DIM, C_DIM);
    }
    if (first > 0)
        text(BAR_X0 + BAR_W - 48u, ITEM_TOP - 22u, 0u, "more", C_DIM, C_DIM);
    if (first + VISIBLE < items)
        text(BAR_X0 + BAR_W - 48u, ITEM_TOP + VISIBLE * ITEM_STEP - 4u, 0u, "more", C_DIM, C_DIM);

    char footer[120];
    if (status != 0)
        snprintf(footer, sizeof footer, "Up/Down choose   Enter run   m monitor        (the last program returned %d)",
                 status);
    else
        snprintf(footer, sizeof footer, "Up/Down choose   Enter run   m monitor");
    text(~0u, MENU_H - 40u, 0u, footer, (frame / 30u) & 1u ? C_DIM : lerp_color(C_DIM, C_TEXT, 1, 2), C_DIM);
}

/* ---- Drawing ----------------------------------------------------------- */

static gpgpu_error_t draw(int fb, unsigned int frame)
{
    gpgpu_error_t error = gpgpu_memcpy_to_symbol(menu_sym_menu_rows, rows, sizeof rows, 0);
    if (error == GPGPU_SUCCESS)
        error = gpgpu_memcpy_to_symbol(menu_sym_menu_lines, lines, sizeof lines, 0);
    if (error == GPGPU_SUCCESS)
        error = gpgpu_launch(menu_draw, gpgpu_dim3(1, MENU_H), gpgpu_framebuffer(fb),
                             (const menu_row_t *)gpgpu_symbol_address(menu_sym_menu_rows),
                             (const menu_line_t *)gpgpu_symbol_address(menu_sym_menu_lines),
                             (const uint32_t *)gpgpu_symbol_address(menu_sym_menu_font), frame, BAR_X0, BAR_W);
    if (error == GPGPU_SUCCESS)
        error = gpgpu_display(fb); /* waits for the kernel */
    return error;
}

/* The screen while the monitor loads the chosen program. */
static void loading(int n, unsigned int frame)
{
    char message[120];
    background(~0u);
    header(&menu_props_);
    snprintf(message, sizeof message, "Loading %s ...", titles[n]);
    text(~0u, 330u, 1u, message, C_ACCENT, C_ACCENT);
    text(~0u, 380u, 0u, "from the SD card", C_DIM, C_DIM);
    GPGPU_CHECK(draw((int)(frame & 1u), frame));
}

/* ---- Input ------------------------------------------------------------- */

enum { KEY_NONE, KEY_UP, KEY_DOWN, KEY_RUN, KEY_MONITOR };

/* Arrows arrive as ESC [ A and ESC [ B. */
static int read_key(int *direct)
{
    static int escape;
    int c = gpgpu_key();
    *direct = -1;
    if (c < 0)
        return KEY_NONE;
    if (escape == 1) {
        escape = c == '[' ? 2 : 0;
        return KEY_NONE;
    }
    if (escape == 2) {
        escape = 0;
        return c == 'A' ? KEY_UP : c == 'B' ? KEY_DOWN : KEY_NONE;
    }
    switch (c) {
    case 27: escape = 1; return KEY_NONE;
    case 'w': case 'k': case 'W': case 'K': return KEY_UP;
    case 's': case 'j': case 'S': case 'J': return KEY_DOWN;
    case '\r': case '\n': case ' ': return KEY_RUN;
    case 'm': case 'M': return KEY_MONITOR;
    default:
        if (c >= '1' && c <= '9') {
            *direct = c - '1';
            return KEY_RUN;
        }
        return KEY_NONE;
    }
}

/* ---- Main -------------------------------------------------------------- */

int gpgpu_main(int argc, char **argv)
{
    int selected = 0, status = 0;
    unsigned int auto_frames = 0;

    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "sel=", 4) == 0) {
            selected = atoi(argv[i] + 4);
        } else if (strncmp(argv[i], "status=", 7) == 0) {
            status = atoi(argv[i] + 7);
        } else if (strncmp(argv[i], "auto=", 5) == 0) {
            auto_frames = (unsigned int)strtoul(argv[i] + 5, NULL, 0);
        } else if (items < MAX_ITEMS) {
            const char *bar = strchr(argv[i], '|');
            size_t n = bar ? (size_t)(bar - argv[i]) : strlen(argv[i]);
            if (n >= sizeof titles[0])
                n = sizeof titles[0] - 1;
            memcpy(titles[items], argv[i], n);
            titles[items][n] = '\0';
            snprintf(infos[items], sizeof infos[0], "%s", bar ? bar + 1 : "");
            items++;
        }
    }
    if (items == 0) {
        gpgpu_printf("menu: no programs\n");
        return EXIT_MONITOR;
    }
    if (selected < 0 || selected >= items)
        selected = 0;

    GPGPU_CHECK(gpgpu_get_properties(&menu_props_));
    gpgpu_printf("menu: %d programs; keys: up/down, Enter, 1..9, m for the monitor\n", items);
    for (int i = 0; i < items; i++)
        gpgpu_printf("  %d  %s\n", i + 1, titles[i]);

    /* The bar slides to the selection: its y in 1/16 pixels. */
    int first = selected >= VISIBLE ? selected - VISIBLE + 1 : 0;
    int bar16 = (int)(ITEM_TOP + (unsigned int)(selected - first) * ITEM_STEP) * 16;
    unsigned int frame = 0;

    for (;;) {
        int direct, key = read_key(&direct);
        if (auto_frames != 0 && frame + 1u >= auto_frames)
            key = KEY_RUN, direct = -1;
        if (key == KEY_UP && selected > 0)
            selected--;
        if (key == KEY_DOWN && selected < items - 1)
            selected++;
        if (key == KEY_MONITOR) {
            gpgpu_printf("menu: to the monitor\n");
            return EXIT_MONITOR;
        }
        if (key == KEY_RUN) {
            if (direct >= 0 && direct >= items)
                continue;
            int n = direct >= 0 ? direct : selected;
            gpgpu_printf("menu: %s\n", titles[n]);
            loading(n, frame);
            return EXIT_RUN + n;
        }
        if (selected < first)
            first = selected;
        if (selected >= first + VISIBLE)
            first = selected - VISIBLE + 1;

        int target16 = (int)(ITEM_TOP + (unsigned int)(selected - first) * ITEM_STEP) * 16;
        bar16 += (target16 - bar16) / 3;
        if (bar16 - target16 < 16 && target16 - bar16 < 16)
            bar16 = target16;

        layout(selected, first, (unsigned int)(bar16 / 16), frame, status);
        gpgpu_error_t error = draw((int)((frame + 1u) & 1u), frame);
        if (error != GPGPU_SUCCESS) {
            gpgpu_printf("menu: frame %u: %s\n", frame, gpgpu_error_string(error));
            return 1;
        }
        frame++;
    }
}

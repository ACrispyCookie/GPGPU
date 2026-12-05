#ifndef SLIDES_DECK_H_TYPES
#define SLIDES_DECK_H_TYPES

/*
 * The deck as the host program reads it: the tables that generate.py writes
 * into slides_deck.h from slides.yaml. Host side only.
 *
 * Times are in milliseconds from the start of a slide, after its transition.
 * Offsets are in words from the start of the assets (slides_asset_data).
 */

#include <stdint.h>

enum { SLIDES_TEXT, SLIDES_IMAGE, SLIDES_RECT };                       /* kind */
enum { SLIDES_NONE, SLIDES_FADE, SLIDES_FLY, SLIDES_ZOOM };            /* effect */
enum { SLIDES_LEFT, SLIDES_RIGHT, SLIDES_TOP, SLIDES_BOTTOM };         /* from, for SLIDES_FLY */
enum { SLIDES_ROWS, SLIDES_PICTURE };                                  /* background */
enum { SLIDES_CUT, SLIDES_CROSSFADE };                                 /* transition */

typedef struct {
    uint8_t kind, effect, from, fade; /* fade: a fly also fades in */
    uint16_t step;                    /* its step on the slide: 0 is there from the start */
    uint16_t opacity;                 /* 0..256, once it is in */
    int32_t x, y;                     /* its origin on the screen */
    int32_t bx, by, bw, bh;           /* what it covers, from the origin */
    uint32_t color;                   /* text and rect */
    uint32_t data;                    /* image: its pixels; text: its glyph quads */
    uint32_t count;                   /* text: glyphs */
    uint32_t width, height;           /* image: its size; text: the largest glyph */
    uint32_t start_ms, duration_ms;   /* its entrance */
} slides_element_t;

typedef struct {
    uint8_t background;               /* SLIDES_ROWS or SLIDES_PICTURE */
    uint8_t transition;               /* how the slide comes in */
    uint16_t transition_ms;
    uint32_t backdrop;                /* 720 row colours, or a 1280 x 720 image */
    uint32_t first, count;            /* its elements, in drawing order */
    uint32_t length_ms;               /* until the next slide */
} slides_slide_t;

#endif /* SLIDES_DECK_H_TYPES */

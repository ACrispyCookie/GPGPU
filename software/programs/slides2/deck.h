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

enum { SLIDES_TEXT, SLIDES_IMAGE, SLIDES_RECT, SLIDES_BOARD };        /* kind */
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
    uint32_t data;                    /* image: its pixels, or its frames; text: its glyph quads; board: its pose */
    uint32_t count;                   /* text: glyphs; image: 0, or frames (data: count x {pixels, until ms}) */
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

/* ---- The 3D board (board_model_3d) ------------------------------------------- */

/* Where the board is on a slide: the centre of the PCB on the screen, the
 * length of its long side in pixels, and its orientation in degrees. yaw
 * turns it about its own up axis, tilt then leans its top towards the viewer
 * (0: edge on, 90: face on), and roll turns the picture in the screen. It
 * flies from where it was to this pose in fly_ms, then turns by spin degrees
 * a second. */
typedef struct {
    int32_t x, y, size;
    float yaw, tilt, roll, spin;
    uint32_t fly_ms;
} slides_pose_t;

/* A box of the board, in millimetres from the centre of the PCB. Faces: -x,
 * +x, -y, +y, -z, +z. A face takes its colours from texture tex[f] (0 the
 * top, 1 the bottom, by its x and z), or is color[f] when tex[f] is -1;
 * color[f] is the offset of that colour in the assets. */
typedef struct {
    float lo[3], hi[3];
    int8_t tex[6];
    uint32_t color[6];
} slides_box_t;

/* One mip level of a board texture: its pixels in the assets and its size. */
typedef struct {
    uint32_t data, width, height;
} slides_texture_t;

#endif /* SLIDES_DECK_H_TYPES */

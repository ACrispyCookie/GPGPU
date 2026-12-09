/*
 * slides: the host program. Plays the deck of slides.yaml (generate.py turns
 * it into slides_deck.h and slides_assets.h): every frame it works out where
 * each element is and redraws the rectangles that changed in the canvas
 * (slides2.c: the GPU cannot read a framebuffer). Then it copies to the hidden
 * framebuffer what changed since that one was last shown, and shows it.
 *
 *   slides [ms per frame] [loops] [keys]
 *
 * ms per frame 0 (the default) follows the clock, as on the board; a number
 * advances that many milliseconds a frame and skips the time in which nothing
 * moves, as for GPGPU_SIM_FRAMES in the simulator. loops 0 plays forever; the
 * default is once. keys 1 waits on every slide for a key on the console
 * instead of its hold time: space, enter, n or the right arrow for the next
 * slide, p, backspace or the left arrow for the one before, q to stop.
 *
 * The 3D board (board_model_3d.h) is an element too: every frame it may move, the
 * host turns it into spans and slides_board draws them.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gpgpu.h"
#include "slides2_kernels.h"
#include "slides_deck.h"
#include "slides_assets.h"
#include "board_model_3d.h"

#define MAX_RECTS 24

typedef struct {
    int visible;
    int x, y;            /* origin */
    int sc;              /* scale, Q16 */
    unsigned int alpha;  /* 0..256 */
    uint32_t pixels;     /* an image: the offset of the frame it shows */
    board_look_t board;  /* the board's pose; zero for the other elements */
} look_t;

typedef struct {
    int x0, y0, x1, y1;
} rect_t;

/* What the canvas shows: the slide and the look of its elements, or slide -1 */
typedef struct {
    int slide;
    look_t look[SLIDES_MAX_ELEMENTS];
} shown_t;

/* What a framebuffer lacks of the canvas: rectangles, or all of it (n < 0) */
typedef struct {
    int n;
    rect_t rect[MAX_RECTS];
} stale_t;

static struct {
    unsigned int frame_ms;   /* 0: the clock */
    uint32_t virtual_ms, start_ms;
    unsigned int frames;
    int front;
    shown_t canvas_shows;
    stale_t stale[2];
    unsigned int *fb[2];
    unsigned int *assets, *canvas, *old, *board_rows, *board_segs;
    int keys;                 /* 1: wait for a key on every slide */
    int has_last, has_from;   /* the board has been on a slide: */
    board_look_t last, from;  /* where it was last, and where it flies from on this slide */
} play;

static uint32_t now(void)
{
    return play.frame_ms ? play.virtual_ms : gpgpu_time_ms() - play.start_ms;
}

/* ---- Where everything is ------------------------------------------------ */

/* 1 - (1 - p)^3 for p in Q16: fast, then settling */
static int ease(int p)
{
    int64_t q = SLIDES_ONE - p;
    return SLIDES_ONE - (int)((q * q / SLIDES_ONE) * q / SLIDES_ONE);
}

/* a - b, from -180 to 180 degrees */
static float turn_between(float a, float b)
{
    float d = a - b;
    d -= 360.0f * (float)(int)(d / 360.0f);
    return d > 180.0f ? d - 360.0f : d < -180.0f ? d + 360.0f : d;
}

static board_look_t pose_of(const slides_element_t *e)
{
    const slides_pose_t *p = &slides_board_poses[e->data];
    board_look_t b = {p->x, p->y, p->size, p->yaw, p->tilt, p->roll};
    return b;
}

/* The board flies from play.from to its pose, then spins */
static look_t board_at(const slides_element_t *e, uint32_t t)
{
    const slides_pose_t *p = &slides_board_poses[e->data];
    board_look_t to = pose_of(e), b = to;
    look_t l = {1, e->x, e->y, SLIDES_ONE, SLIDES_OPAQUE, 0, {0}};
    if (play.has_from && t < p->fly_ms) {
        float k = (float)ease((int)((int64_t)t * SLIDES_ONE / p->fly_ms)) / (float)SLIDES_ONE;
        const board_look_t *f = &play.from;
        b.x = f->x + (int)((float)(to.x - f->x) * k);
        b.y = f->y + (int)((float)(to.y - f->y) * k);
        b.size = f->size + (int)((float)(to.size - f->size) * k);
        b.yaw = f->yaw + (to.yaw - f->yaw) * k;
        b.tilt = f->tilt + (to.tilt - f->tilt) * k;
        b.roll = f->roll + (to.roll - f->roll) * k;
    } else if (p->spin != 0.0f) {
        uint32_t since = play.has_from ? t - p->fly_ms : t;
        b.yaw += p->spin * (float)since / 1000.0f;
    }
    l.board = b;
    return l;
}

/* An animated image: its frames are {pixels, until} from e->data, until in ms
 * from the first frame; the last until is how long it takes, and then it loops */
static const uint32_t *frames_of(const slides_element_t *e) { return &slides_asset_data[e->data]; }

/* The frame of an image at time t, and when it ends (*until, in the slide's time) */
static uint32_t image_frame(const slides_element_t *e, uint32_t t, uint32_t *until)
{
    *until = UINT32_MAX;
    if (e->count == 0)
        return e->data;
    const uint32_t *f = frames_of(e);
    const uint32_t since = t > e->start_ms ? t - e->start_ms : 0u, loop = f[2 * e->count - 1];
    const uint32_t into = since % loop, base = t - into;
    uint32_t i = 0;
    while (f[2 * i + 1] <= into)
        i++;
    *until = base + f[2 * i + 1];
    return f[2 * i];
}

static look_t look_at(const slides_element_t *e, uint32_t t)
{
    if (e->kind == SLIDES_BOARD)
        return board_at(e, t);
    look_t l = {0, e->x, e->y, SLIDES_ONE, e->opacity, 0, {0}};
    if (t < e->start_ms)
        return l;
    l.visible = 1;
    if (e->kind == SLIDES_IMAGE) {
        uint32_t until;
        l.pixels = image_frame(e, t, &until);
    }
    if (e->effect == SLIDES_NONE || t >= e->start_ms + e->duration_ms)
        return l;
    int p = ease((int)((int64_t)(t - e->start_ms) * SLIDES_ONE / e->duration_ms));
    int fade = (int)((int64_t)e->opacity * p / SLIDES_ONE);
    if (e->effect == SLIDES_FADE) {
        l.alpha = (unsigned int)fade;
    } else if (e->effect == SLIDES_FLY) {
        /* from just off the screen */
        int left = e->x + e->bx, top = e->y + e->by;
        int distance = e->from == SLIDES_LEFT    ? -(left + e->bw)
                     : e->from == SLIDES_RIGHT   ? SLIDES_WIDTH - left
                     : e->from == SLIDES_TOP     ? -(top + e->bh)
                                                 : SLIDES_HEIGHT - top;
        int offset = (int)((int64_t)distance * (SLIDES_ONE - p) / SLIDES_ONE);
        if (e->from == SLIDES_LEFT || e->from == SLIDES_RIGHT)
            l.x += offset;
        else
            l.y += offset;
        if (e->fade)
            l.alpha = (unsigned int)fade;
    } else { /* zoom from 30 %, about the centre */
        l.sc = SLIDES_ONE * 3 / 10 + (int)((int64_t)p * 7 / 10);
        int cx = e->x + e->bx + e->bw / 2, cy = e->y + e->by + e->bh / 2;
        l.x = cx - (int)((int64_t)(cx - e->x) * l.sc / SLIDES_ONE);
        l.y = cy - (int)((int64_t)(cy - e->y) * l.sc / SLIDES_ONE);
        l.alpha = (unsigned int)fade;
    }
    if (l.alpha == 0)
        l.visible = 0;
    return l;
}

/* What an element covers on the screen, with a pixel to spare for rounding */
static rect_t cover(const slides_element_t *e, const look_t *l)
{
    if (e->kind == SLIDES_BOARD) {
        board_build(&l->board);
        rect_t b = {board.x0, board.y0, board.x1, board.y1};
        return b;
    }
    rect_t r = {l->x + (int)((int64_t)e->bx * l->sc / SLIDES_ONE) - 1,
                l->y + (int)((int64_t)e->by * l->sc / SLIDES_ONE) - 1, 0, 0};
    r.x1 = r.x0 + (int)(((int64_t)e->bw * l->sc + SLIDES_ONE - 1) / SLIDES_ONE) + 2;
    r.y1 = r.y0 + (int)(((int64_t)e->bh * l->sc + SLIDES_ONE - 1) / SLIDES_ONE) + 2;
    return r;
}

static rect_t clip(rect_t a, rect_t b)
{
    rect_t r = {a.x0 > b.x0 ? a.x0 : b.x0, a.y0 > b.y0 ? a.y0 : b.y0, a.x1 < b.x1 ? a.x1 : b.x1, a.y1 < b.y1 ? a.y1 : b.y1};
    return r;
}

static int empty(rect_t r) { return r.x0 >= r.x1 || r.y0 >= r.y1; }

static const rect_t screen = {0, 0, SLIDES_WIDTH, SLIDES_HEIGHT};

/* ---- Drawing ------------------------------------------------------------ */

static unsigned int *asset(uint32_t offset) { return play.assets + offset; }

static gpgpu_error_t draw_element(unsigned int *dst, const slides_element_t *e, const look_t *l, rect_t r)
{
    rect_t c = clip(r, cover(e, l));
    if (empty(c) || !l->visible)
        return GPGPU_SUCCESS;
    const unsigned int w = (unsigned int)(c.x1 - c.x0), h = (unsigned int)(c.y1 - c.y0);
    const int inv = (int)(((int64_t)SLIDES_ONE * SLIDES_ONE + l->sc / 2) / l->sc);
    switch (e->kind) {
    case SLIDES_RECT: {
        /* the rectangle itself, without the spare pixel */
        rect_t box = {l->x, l->y, l->x + (int)((int64_t)e->bw * l->sc / SLIDES_ONE),
                      l->y + (int)((int64_t)e->bh * l->sc / SLIDES_ONE)};
        c = clip(c, box);
        if (empty(c))
            return GPGPU_SUCCESS;
        return gpgpu_launch(slides_fill, gpgpu_dim3((unsigned int)(c.x1 - c.x0 + 31) / 32, (unsigned int)(c.y1 - c.y0)),
                            dst, c.x0, c.y0, c.x1 - c.x0, NULL, e->color, l->alpha);
    }
    case SLIDES_BOARD: {
        uint32_t words = board_spans(&l->board, c.x0, c.y0, c.x1, c.y1);
        gpgpu_error_t error = gpgpu_memcpy(play.board_rows, board.rows, h * 4u, GPGPU_HOST_TO_DEVICE);
        if (error == GPGPU_SUCCESS && words)
            error = gpgpu_memcpy(play.board_segs, board.segs, words * 4u, GPGPU_HOST_TO_DEVICE);
        if (error != GPGPU_SUCCESS)
            return error;
        return gpgpu_launch(slides_board, gpgpu_dim3(1u, h), dst, (const unsigned int *)play.board_rows,
                            (const unsigned int *)play.board_segs, (const unsigned int *)play.assets, c.x0, c.y0, (int)w);
    }
    case SLIDES_IMAGE:
        return gpgpu_launch(slides_blit, gpgpu_dim3((w + 31) / 32, h), dst, c.x0, c.y0, (int)w, asset(l->pixels),
                            (int)e->width, (int)e->height, l->x, l->y, inv, l->alpha);
    default: {
        unsigned int gw = (unsigned int)(((int64_t)e->width * l->sc + SLIDES_ONE - 1) / SLIDES_ONE);
        unsigned int gh = (unsigned int)(((int64_t)e->height * l->sc + SLIDES_ONE - 1) / SLIDES_ONE);
        return gpgpu_launch(slides_text, gpgpu_dim3((gw + 31) / 32 + 1, gh ? gh : 1, e->count), dst,
                            (const int *)asset(e->data), (const unsigned char *)play.assets, l->x, l->y, l->sc, inv,
                            e->color, l->alpha, c.x0, c.y0, c.x1, c.y1);
    }
    }
}

/* The slide inside r: its background, then its elements in order */
static gpgpu_error_t draw_rect(unsigned int *dst, const slides_slide_t *s, const look_t *look, rect_t r)
{
    r = clip(r, screen);
    if (empty(r))
        return GPGPU_SUCCESS;
    const unsigned int w = (unsigned int)(r.x1 - r.x0), h = (unsigned int)(r.y1 - r.y0);
    gpgpu_error_t error =
        s->background == SLIDES_ROWS
            ? gpgpu_launch(slides_fill, gpgpu_dim3((w + 31) / 32, h), dst, r.x0, r.y0, (int)w, asset(s->backdrop), 0u,
                           (unsigned int)SLIDES_OPAQUE)
            : gpgpu_launch(slides_blit, gpgpu_dim3((w + 31) / 32, h), dst, r.x0, r.y0, (int)w, asset(s->backdrop),
                           SLIDES_WIDTH, SLIDES_HEIGHT, 0, 0, SLIDES_ONE, (unsigned int)SLIDES_OPAQUE);
    for (uint32_t i = 0; i < s->count && error == GPGPU_SUCCESS; i++)
        error = draw_element(dst, &slides_elements[s->first + i], &look[i], r);
    return error;
}

static void looks(const slides_slide_t *s, uint32_t t, look_t *look)
{
    memset(look, 0, sizeof(look_t) * SLIDES_MAX_ELEMENTS);
    for (uint32_t i = 0; i < s->count; i++) {
        look[i] = look_at(&slides_elements[s->first + i], t);
        if (slides_elements[s->first + i].kind == SLIDES_BOARD) {
            play.last = look[i].board;
            play.has_last = 1;
        }
    }
}

/* Where the board flies from on a slide: where it was, turned the short way to its pose there */
static void board_start(const slides_slide_t *s)
{
    play.has_from = 0;
    for (uint32_t i = 0; i < s->count; i++) {
        const slides_element_t *e = &slides_elements[s->first + i];
        if (e->kind != SLIDES_BOARD || !play.has_last)
            continue;
        board_look_t to = pose_of(e);
        play.from = play.last;
        play.from.yaw = to.yaw + turn_between(play.last.yaw, to.yaw);
        play.from.tilt = to.tilt + turn_between(play.last.tilt, to.tilt);
        play.from.roll = to.roll + turn_between(play.last.roll, to.roll);
        play.has_from = 1;
    }
}

/* What a key asks for: 1 the next slide, -1 the one before, 2 stop, 0 nothing */
static int key_command(void)
{
    static int escape; /* 0, or how far into ESC [ C / ESC [ D */
    int key;
    while ((key = gpgpu_key()) >= 0) {
        if (escape == 1) {
            escape = key == '[' ? 2 : 0;
            continue;
        }
        if (escape == 2) {
            escape = 0;
            if (key == 'C')
                return 1;
            if (key == 'D')
                return -1;
            continue;
        }
        switch (key) {
        case 27:
            escape = 1;
            break;
        case ' ': case '\r': case '\n': case 'n': case 'N':
            return 1;
        case 'p': case 'P': case 8: case 127:
            return -1;
        case 'q': case 'Q':
            return 2;
        default:
            break;
        }
    }
    return 0;
}

/* The rectangles that differ between what a framebuffer shows and `look`; -1 for all of the screen */
static int changes(int slide, const look_t *look, const shown_t *shown, rect_t *rects)
{
    const slides_slide_t *s = &slides_deck[slide];
    int n = 0;
    long area = 0;
    if (shown->slide != slide)
        return -1;
    for (uint32_t i = 0; i < s->count; i++) {
        const look_t *a = &shown->look[i], *b = &look[i];
        if (memcmp(a, b, sizeof *a) == 0)
            continue;
        const slides_element_t *e = &slides_elements[s->first + i];
        rect_t pair[2] = {cover(e, a), cover(e, b)};
        for (int k = 0; k < 2; k++) {
            if (!(k ? b : a)->visible)
                continue;
            rect_t r = clip(pair[k], screen);
            if (empty(r))
                continue;
            if (n == MAX_RECTS)
                return -1;
            rects[n++] = r;
            area += (long)(r.x1 - r.x0) * (r.y1 - r.y0);
        }
    }
    return area > (long)SLIDES_PIXELS / 2 ? -1 : n;
}

static gpgpu_error_t show(int fb)
{
    gpgpu_error_t error = gpgpu_display(fb); /* waits for the frame's kernels */
    play.front = fb;
    play.frames++;
    play.virtual_ms += play.frame_ms;
    return error;
}

static void mark_stale(int n, const rect_t *rects)
{
    for (int fb = 0; fb < 2; fb++) {
        stale_t *st = &play.stale[fb];
        for (int i = 0; i < n && st->n >= 0; i++)
            if (st->n == MAX_RECTS)
                st->n = -1;
            else
                st->rect[st->n++] = rects[i];
        if (n < 0)
            st->n = -1;
    }
}

static gpgpu_error_t copy_rect(unsigned int *dst, rect_t r)
{
    const unsigned int w = (unsigned int)(r.x1 - r.x0);
    return gpgpu_launch(slides_copy, gpgpu_dim3((w + 31) / 32, (unsigned int)(r.y1 - r.y0)), dst, play.canvas, r.x0, r.y0,
                        (int)w);
}

/* Bring the hidden framebuffer up to the canvas and show it */
static gpgpu_error_t present_canvas(void)
{
    const int hidden = 1 - play.front;
    stale_t *st = &play.stale[hidden];
    gpgpu_error_t error = GPGPU_SUCCESS;
    if (st->n < 0)
        error = copy_rect(play.fb[hidden], screen);
    for (int i = 0; i < st->n && error == GPGPU_SUCCESS; i++)
        error = copy_rect(play.fb[hidden], st->rect[i]);
    st->n = 0;
    return error == GPGPU_SUCCESS ? show(hidden) : error;
}

/* Draw the slide as it is at time t and show it; 0 if nothing changed */
static int frame(int slide, uint32_t t, gpgpu_error_t *error)
{
    const slides_slide_t *s = &slides_deck[slide];
    static look_t look[SLIDES_MAX_ELEMENTS];
    static rect_t rects[MAX_RECTS];

    looks(s, t, look);
    int n = changes(slide, look, &play.canvas_shows, rects);
    if (n == 0)
        return 0; /* the canvas already shows it */
    *error = GPGPU_SUCCESS;
    if (n < 0)
        *error = draw_rect(play.canvas, s, look, screen);
    for (int i = 0; i < n && *error == GPGPU_SUCCESS; i++)
        *error = draw_rect(play.canvas, s, look, rects[i]);
    play.canvas_shows.slide = slide;
    memcpy(play.canvas_shows.look, look, sizeof look);
    mark_stale(n, rects);
    if (*error == GPGPU_SUCCESS)
        *error = present_canvas();
    return 1;
}

/* The next time after t at which something on the slide starts to move, or its end */
static uint32_t next_event(const slides_slide_t *s, uint32_t t)
{
    uint32_t next = s->length_ms;
    for (uint32_t i = 0; i < s->count; i++) {
        const slides_element_t *e = &slides_elements[s->first + i];
        if (e->kind == SLIDES_BOARD) {
            const slides_pose_t *p = &slides_board_poses[e->data];
            if (p->spin != 0.0f || (play.has_from && t < p->fly_ms))
                return t + 1; /* it moves in every frame */
        }
        uint32_t start = e->start_ms;
        if (start > t && start < next)
            next = start;
        if (e->kind == SLIDES_IMAGE && e->count && t >= start) { /* the next frame of an animated image */
            uint32_t until;
            image_frame(e, t, &until);
            if (until < next)
                next = until;
        }
    }
    return next;
}

static gpgpu_error_t crossfade(int slide)
{
    const slides_slide_t *s = &slides_deck[slide];
    static look_t look[SLIDES_MAX_ELEMENTS];
    gpgpu_error_t error;

    /* from the canvas as it is (black before the first slide) to the slide as it starts */
    if (play.frames)
        error = gpgpu_memcpy(play.old, play.canvas, (size_t)SLIDES_PIXELS * 4u, GPGPU_DEVICE_TO_DEVICE);
    else
        error = gpgpu_memset(play.old, 0, (size_t)SLIDES_PIXELS * 4u);
    looks(s, 0, look);
    if (error == GPGPU_SUCCESS)
        error = draw_rect(play.canvas, s, look, screen);
    play.canvas_shows.slide = slide;
    memcpy(play.canvas_shows.look, look, sizeof look);
    const uint32_t start = now();
    for (uint32_t t = 0; error == GPGPU_SUCCESS && t < s->transition_ms; t = now() - start) {
        unsigned int mix = (unsigned int)(((int64_t)ease((int)((int64_t)t * SLIDES_ONE / s->transition_ms)) * 256) >>
                                          16);
        error = gpgpu_launch(slides_crossfade, gpgpu_dim3(SLIDES_WIDTH / 32, SLIDES_HEIGHT), play.fb[1 - play.front],
                             play.old, play.canvas, mix);
        if (error == GPGPU_SUCCESS)
            error = show(1 - play.front);
    }
    mark_stale(-1, NULL); /* both framebuffers show a mix */
    if (error == GPGPU_SUCCESS)
        error = present_canvas();
    return error;
}

/* Play a slide; *command is what comes next: 1 the next slide, -1 the one before, 2 stop */
static gpgpu_error_t present(int slide, int *command)
{
    const slides_slide_t *s = &slides_deck[slide];
    gpgpu_error_t error = GPGPU_SUCCESS;

    *command = 1;
    board_start(s);
    if (s->transition == SLIDES_CROSSFADE)
        error = crossfade(slide);
    else
        play.canvas_shows.slide = -1; /* drawn in full */
    const uint32_t start = now();
    const unsigned int frames = play.frames;
    const uint32_t clock = gpgpu_time_ms();
    for (uint32_t t = 0; error == GPGPU_SUCCESS; t = now() - start) {
        if (play.keys) {
            int key = key_command();
            if (key) {
                *command = key;
                break;
            }
        } else if (t > s->length_ms) {
            t = s->length_ms;
        }
        if (!frame(slide, t, &error) && play.frame_ms)
            play.virtual_ms = start + next_event(s, t); /* nothing moves until then */
        if (!play.keys && t >= s->length_ms)
            break;
    }
    gpgpu_printf("slides2: slide %d: %u frames in %u ms\n", slide + 1, play.frames - frames,
                 (unsigned)(gpgpu_time_ms() - clock));
    return error;
}

int gpgpu_main(int argc, char **argv)
{
    play.frame_ms = argc > 1 ? (unsigned int)strtoul(argv[1], NULL, 0) : 0u;
    unsigned int loops = argc > 2 ? (unsigned int)strtoul(argv[2], NULL, 0) : 1u;
    play.keys = argc > 3 ? (int)strtol(argv[3], NULL, 0) : 0;

    play.fb[0] = gpgpu_framebuffer(0), play.fb[1] = gpgpu_framebuffer(1);
    play.assets = gpgpu_symbol_address(slides2_sym_slides_assets);
    play.canvas = gpgpu_symbol_address(slides2_sym_slides_canvas);
    play.old = gpgpu_symbol_address(slides2_sym_slides_old);
    play.board_rows = gpgpu_symbol_address(slides2_sym_slides_board_rows);
    play.board_segs = gpgpu_symbol_address(slides2_sym_slides_board_segs);
    play.canvas_shows.slide = -1;
    play.front = 1;
    GPGPU_CHECK(gpgpu_memcpy_to_symbol(slides2_sym_slides_assets, slides_asset_data, sizeof slides_asset_data, 0));

    play.start_ms = gpgpu_time_ms();
    const uint32_t started = gpgpu_time_ms();
    unsigned int loop = 0;
    for (int slide = 0, command = 1; command != 2;) {
        gpgpu_printf("slides2: slide %d of %d (%u frames so far)\n", slide + 1, SLIDES_COUNT, play.frames);
        gpgpu_error_t error = present(slide, &command);
        if (error != GPGPU_SUCCESS) {
            gpgpu_fault_t fault;
            gpgpu_printf("slides2: slide %d: %s\n", slide + 1, gpgpu_error_string(error));
            if (gpgpu_get_fault(&fault) == GPGPU_SUCCESS && fault.cause != GPGPU_CAUSE_NONE)
                gpgpu_printf("slides2: cause %d, pc 0x%x, lanes 0x%08x, kinds 0x%x %s\n", (int)fault.cause,
                             (unsigned)fault.pc, (unsigned)fault.lanes, (unsigned)fault.kinds, fault.detail);
            return 1;
        }
        if (command == -1) {
            slide = slide > 0 ? slide - 1 : 0;
        } else if (command == 1 && ++slide == SLIDES_COUNT) {
            slide = 0;
            if (loops != 0 && ++loop == loops)
                break;
        }
    }
    uint32_t elapsed = gpgpu_time_ms() - started;
    gpgpu_printf("slides2: %d slides, %u frames in %u ms\n", SLIDES_COUNT, play.frames, (unsigned)elapsed);
    return 0;
}

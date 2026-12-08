/*
 * nbody: the host program. Sets up 32 bodies, runs `steps` steps on the GPU,
 * `per_row` steps per launch, reading the positions back after each launch,
 * and checks them against the same steps computed here.
 *
 *   gpgpu_main([steps [per_row [csv]]])   default 100 steps, 1 per launch
 *
 * With a third argument "csv" it also prints the positions after each launch
 * as CSV (step,x0,y0,...,x31,y31), the input of visualize.py.
 *
 *   gpgpu_main("show" [frames])   the live view on the display, default 0:
 *                                 until a key arrives on the console
 *
 * The live view runs the same steps, one launch each, and checks them the
 * same way; between two steps it draws STEP_FRAMES frames that slide the
 * bodies from one position to the next. The GPU draws every frame
 * (nbody_draw): each body with a fading trail, seen by a camera that follows
 * the cluster (it drifts, and spreads out over time). It restarts from the
 * first positions every RESTART_STEPS steps.
 */
#include <stdlib.h>
#include <string.h>

#include "gpgpu.h"
#include "gpgpu_frames.h"
#include "nbody_kernels.h"

typedef struct {
    int x[NBODIES], y[NBODIES], vx[NBODIES], vy[NBODIES];
} bodies_t;

/* One step of all the bodies, as the GPU's lanes take it together. */
static void reference_step(bodies_t *b)
{
    int ax[NBODIES], ay[NBODIES];

    for (unsigned int i = 0; i < NBODIES; i++)
        nbody_accel(b->x[i], b->y[i], b->x, b->y, &ax[i], &ay[i]);
    for (unsigned int i = 0; i < NBODIES; i++) {
        b->vx[i] += ax[i] >> 2;
        b->vy[i] += ay[i] >> 2;
        b->x[i] += b->vx[i];
        b->y[i] += b->vy[i];
    }
}

/* ---- The live view ------------------------------------------------------ */

#define STEP_FRAMES   6    /* frames from one step to the next */
#define TRAIL         20   /* positions in a trail, the body's own included */
#define RESTART_STEPS 1200
#define FRAME_MS      16   /* at most about 60 frames/s */

typedef struct {
    bodies_t want;                   /* the same steps, computed here */
    float from_x[NBODIES], from_y[NBODIES], to_x[NBODIES], to_y[NBODIES];
    float trail_x[TRAIL][NBODIES], trail_y[TRAIL][NBODIES];
    unsigned int trail_head, trail_len;
    float cam_x, cam_y, scale;       /* world point at the screen's center, pixels per unit */
    int steps, wrong, camera_set;
    uint32_t last_ms;
    unsigned int shown[2][2 * NB_MAX_DISCS], shown_count[2]; /* what each framebuffer holds */
} view_t;

static view_t view;
static unsigned int list[2 * NB_MAX_DISCS];

/* A body's color by its mass (1..4), scaled by level/256. */
static unsigned int body_color(unsigned int i, unsigned int level)
{
    static const unsigned int palette[4] = {0x60C8FF, 0x7CFF9A, 0xFFB040, 0xFF70D0};
    unsigned int c = palette[(body_mass(i) - 1) & 3u], out = 0;
    for (unsigned int shift = 0; shift < 24; shift += 8)
        out |= (((c >> shift & 0xFFu) * level) >> 8) << shift;
    return out ? out : 0x010101u;
}

static gpgpu_error_t view_reset(void)
{
    gpgpu_error_t error;
    for (unsigned int i = 0; i < NBODIES; i++) {
        view.want.x[i] = init_x(i);
        view.want.y[i] = init_y(i);
        view.want.vx[i] = init_vx(i);
        view.want.vy[i] = init_vy(i);
        view.to_x[i] = (float)view.want.x[i];
        view.to_y[i] = (float)view.want.y[i];
    }
    view.steps = 0;
    view.trail_len = 0;
    view.camera_set = 0;
    if ((error = gpgpu_memcpy_to_symbol(nbody_sym_state_x, view.want.x, sizeof view.want.x, 0)) ||
        (error = gpgpu_memcpy_to_symbol(nbody_sym_state_y, view.want.y, sizeof view.want.y, 0)) ||
        (error = gpgpu_memcpy_to_symbol(nbody_sym_state_vx, view.want.vx, sizeof view.want.vx, 0)))
        return error;
    return gpgpu_memcpy_to_symbol(nbody_sym_state_vy, view.want.vy, sizeof view.want.vy, 0);
}

/* One step on the GPU, checked against the same step here. */
static gpgpu_error_t view_step(void)
{
    bodies_t got;
    gpgpu_error_t error;

    if (view.steps >= RESTART_STEPS && (error = view_reset()) != GPGPU_SUCCESS)
        return error;
    memcpy(view.from_x, view.to_x, sizeof view.from_x);
    memcpy(view.from_y, view.to_y, sizeof view.from_y);
    if ((error = gpgpu_launch(nbody, gpgpu_dim3(1), gpgpu_symbol_address(nbody_sym_state_x),
                              gpgpu_symbol_address(nbody_sym_state_y), gpgpu_symbol_address(nbody_sym_state_vx),
                              gpgpu_symbol_address(nbody_sym_state_vy), 1)) ||
        (error = gpgpu_memcpy_from_symbol(got.x, nbody_sym_state_x, sizeof got.x, 0)) ||
        (error = gpgpu_memcpy_from_symbol(got.y, nbody_sym_state_y, sizeof got.y, 0)))
        return error;
    reference_step(&view.want);
    view.steps++;
    for (unsigned int i = 0; i < NBODIES; i++) {
        if ((got.x[i] != view.want.x[i] || got.y[i] != view.want.y[i]) && view.wrong++ < 4)
            gpgpu_printf("  step %d: body %u at (%d, %d), expected (%d, %d)\n", view.steps, i, got.x[i], got.y[i],
                         view.want.x[i], view.want.y[i]);
        view.to_x[i] = (float)got.x[i];
        view.to_y[i] = (float)got.y[i];
    }
    return GPGPU_SUCCESS;
}

/* The camera: the cluster's center, and a scale that fits it with a margin
 * (zooming out at once, back in slowly). */
static void view_camera(const float *x, const float *y)
{
    float mx = 0, my = 0, span = 120.0f;
    for (unsigned int i = 0; i < NBODIES; i++) {
        mx += x[i];
        my += y[i];
    }
    mx /= NBODIES;
    my /= NBODIES;
    for (unsigned int i = 0; i < NBODIES; i++) {
        float dx = x[i] - mx, dy = (y[i] - my) * ((float)NB_W / NB_H);
        dx = dx < 0 ? -dx : dx;
        dy = dy < 0 ? -dy : dy;
        span = dx > span ? dx : span;
        span = dy > span ? dy : span;
    }
    float fit = (0.42f * NB_W) / span;
    if (!view.camera_set) {
        view.cam_x = mx;
        view.cam_y = my;
        view.scale = fit;
        view.camera_set = 1;
        return;
    }
    view.cam_x += (mx - view.cam_x) * 0.12f;
    view.cam_y += (my - view.cam_y) * 0.12f;
    view.scale = fit < view.scale ? fit : view.scale + (fit - view.scale) * 0.01f;
}

static gpgpu_error_t view_frame(unsigned int *fb, unsigned int frame, void *context)
{
    const unsigned int buffer = fb == gpgpu_framebuffer(0) ? 0u : 1u;
    const unsigned int sub = frame % STEP_FRAMES;
    unsigned int n = 0;
    gpgpu_error_t error;

    (void)context;
    if (sub == 0 && (error = view_step()) != GPGPU_SUCCESS)
        return error;

    /* This frame's positions, into the trail */
    const float t = (float)(sub + 1u) / STEP_FRAMES;
    view.trail_head = (view.trail_head + 1u) % TRAIL;
    for (unsigned int i = 0; i < NBODIES; i++) {
        view.trail_x[view.trail_head][i] = view.from_x[i] + (view.to_x[i] - view.from_x[i]) * t;
        view.trail_y[view.trail_head][i] = view.from_y[i] + (view.to_y[i] - view.from_y[i]) * t;
    }
    view.trail_len += view.trail_len < TRAIL;
    view_camera(view.trail_x[view.trail_head], view.trail_y[view.trail_head]);

    /* Erase what this framebuffer shows, then draw: the oldest first */
    for (unsigned int k = 0; k < view.shown_count[buffer]; k++) {
        list[2u * n] = view.shown[buffer][2u * k];
        list[2u * n + 1u] = view.shown[buffer][2u * k + 1u] & 0xFF000000u;
        n++;
    }
    const unsigned int first_new = n;
    for (unsigned int age = view.trail_len; age-- > 0;) {
        const unsigned int slot = (view.trail_head + TRAIL - age) % TRAIL;
        for (unsigned int i = 0; i < NBODIES; i++) {
            float sx = NB_W / 2 + (view.trail_x[slot][i] - view.cam_x) * view.scale;
            float sy = NB_H / 2 + (view.trail_y[slot][i] - view.cam_y) * view.scale;
            if (sx < -8 || sx > NB_W + 8 || sy < -8 || sy > NB_H + 8)
                continue;
            unsigned int r = age == 0 ? 2u + (body_mass(i) + 1u) / 2u : age < TRAIL / 3 ? 2u : 1u;
            unsigned int level = age == 0 ? 256u : 40u + 150u * (TRAIL - age) / TRAIL;
            list[2u * n] = nb_disc_xy((int)sx, (int)sy);
            list[2u * n + 1u] = nb_disc_cr(body_color(i, level), r);
            n++;
        }
    }
    memcpy(view.shown[buffer], list + 2u * first_new, 8u * (n - first_new));
    view.shown_count[buffer] = n - first_new;

    if ((error = gpgpu_memcpy_to_symbol(nbody_sym_discs, list, 8u * n, 0)) != GPGPU_SUCCESS)
        return error;

    /* At most one frame per FRAME_MS */
    while (gpgpu_time_ms() - view.last_ms < FRAME_MS)
        ;
    view.last_ms = gpgpu_time_ms();
    return gpgpu_launch(nbody_draw, gpgpu_dim3(1), fb, gpgpu_symbol_address(nbody_sym_discs), n,
                        gpgpu_symbol_address(nbody_sym_scratch));
}

static int show(unsigned int frames)
{
    for (int buffer = 0; buffer < 2; buffer++)
        GPGPU_CHECK(gpgpu_launch(nbody_clear, gpgpu_dim3(1, NB_H), gpgpu_framebuffer(buffer)));
    GPGPU_CHECK(gpgpu_synchronize());
    GPGPU_CHECK(view_reset());
    view.last_ms = gpgpu_time_ms();

    int failed = gpgpu_run_frames("nbody", frames, view_frame, NULL);
    gpgpu_printf("nbody: %d steps checked, %d positions wrong\n", view.steps, view.wrong);
    gpgpu_printf("%s\n", view.wrong || failed ? "FAIL" : "PASS");
    return view.wrong || failed ? 1 : 0;
}

int gpgpu_main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "show") == 0)
        return show(argc > 2 ? (unsigned int)strtoul(argv[2], NULL, 0) : 0u);

    int steps = argc > 1 ? atoi(argv[1]) : 100;
    int per_row = argc > 2 ? atoi(argv[2]) : 1;
    int csv = argc > 3 && strcmp(argv[3], "csv") == 0;
    bodies_t want, got;
    unsigned int wrong = 0;

    if (steps < 1 || per_row < 1) {
        gpgpu_printf("steps and per_row must be at least 1\n");
        return 1;
    }
    for (unsigned int i = 0; i < NBODIES; i++) {
        want.x[i] = init_x(i);
        want.y[i] = init_y(i);
        want.vx[i] = init_vx(i);
        want.vy[i] = init_vy(i);
    }
    GPGPU_CHECK(gpgpu_memcpy_to_symbol(nbody_sym_state_x, want.x, sizeof want.x, 0));
    GPGPU_CHECK(gpgpu_memcpy_to_symbol(nbody_sym_state_y, want.y, sizeof want.y, 0));
    GPGPU_CHECK(gpgpu_memcpy_to_symbol(nbody_sym_state_vx, want.vx, sizeof want.vx, 0));
    GPGPU_CHECK(gpgpu_memcpy_to_symbol(nbody_sym_state_vy, want.vy, sizeof want.vy, 0));

    if (csv) {
        gpgpu_printf("step");
        for (unsigned int i = 0; i < NBODIES; i++)
            gpgpu_printf(",x%u,y%u", i, i);
        gpgpu_printf("\n");
    }
    uint32_t start = gpgpu_time_ms();
    for (int step = 0; step < steps;) {
        int n = steps - step < per_row ? steps - step : per_row;

        GPGPU_CHECK(gpgpu_launch(nbody, gpgpu_dim3(1), gpgpu_symbol_address(nbody_sym_state_x),
                                 gpgpu_symbol_address(nbody_sym_state_y), gpgpu_symbol_address(nbody_sym_state_vx),
                                 gpgpu_symbol_address(nbody_sym_state_vy), n));
        GPGPU_CHECK(gpgpu_memcpy_from_symbol(got.x, nbody_sym_state_x, sizeof got.x, 0));
        GPGPU_CHECK(gpgpu_memcpy_from_symbol(got.y, nbody_sym_state_y, sizeof got.y, 0));
        for (int k = 0; k < n; k++)
            reference_step(&want);
        step += n;

        if (csv) {
            gpgpu_printf("%d", step);
            for (unsigned int i = 0; i < NBODIES; i++)
                gpgpu_printf(",%d,%d", got.x[i], got.y[i]);
            gpgpu_printf("\n");
        }
        for (unsigned int i = 0; i < NBODIES; i++)
            if ((got.x[i] != want.x[i] || got.y[i] != want.y[i]) && wrong++ < 4 && !csv)
                gpgpu_printf("  step %d: body %u at (%d, %d), expected (%d, %d)\n", step, i, got.x[i], got.y[i],
                             want.x[i], want.y[i]);
    }
    gpgpu_printf("nbody: %d steps of %u bodies in %u ms\n", steps, NBODIES, (unsigned)(gpgpu_time_ms() - start));
    gpgpu_printf("%s: %u positions wrong\n", wrong ? "FAIL" : "PASS", wrong);
    return wrong ? 1 : 0;
}

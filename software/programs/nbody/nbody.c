/*
 * nbody: `steps` steps of 32 bodies in 2D, one body per lane.
 *
 * The state is four arrays of NBODIES words in GMEM, which the host writes
 * and reads (host.c). Launch over gpgpu_dim3(1): the block copies the
 * positions into shared memory, where every lane reads all of them each
 * step, and writes the state back at the end.
 *
 * nbody_clear and nbody_draw draw the live view (host.c, `nbody show`).
 */
#include "gpgpu_device.h"
#include "gpgpu_math.h"
#include "nbody.h"

GPGPU_DEVICE int state_x[NBODIES], state_y[NBODIES], state_vx[NBODIES], state_vy[NBODIES];

GPGPU_SHARED volatile int pos_x[NBODIES];
GPGPU_SHARED volatile int pos_y[NBODIES];

GPGPU_GLOBAL void nbody(int *x, int *y, int *vx, int *vy, int steps)
{
    unsigned int i = gpgpu_thread_idx();
    int xi = x[i], yi = y[i], vxi = vx[i], vyi = vy[i];

    for (int step = 0; step < steps; step++) {
        int ax, ay;

        pos_x[i] = xi;
        pos_y[i] = yi;
        gpgpu_syncthreads();
        nbody_accel(xi, yi, pos_x, pos_y, &ax, &ay);
        gpgpu_syncthreads(); /* every lane has read the positions of this step */
        vxi += ax >> 2;
        vyi += ay >> 2;
        xi += vxi;
        yi += vyi;
    }
    x[i] = xi;
    y[i] = yi;
    vx[i] = vxi;
    vy[i] = vyi;
}

/* ---- The live view ------------------------------------------------------ */

GPGPU_DEVICE unsigned int discs[2 * NB_MAX_DISCS];
GPGPU_DEVICE unsigned int scratch[NBODIES];

/* The background over the whole frame: launch over gpgpu_dim3(1, NB_H). */
GPGPU_GLOBAL void nbody_clear(unsigned int *fb)
{
    const unsigned int y = gpgpu_block_idx_y();
    const unsigned int color = nb_background(y);
    volatile unsigned int *out = fb + y * NB_W;

    for (unsigned int base = 0; base < NB_W; base += gpgpu_block_dim())
        out[base + gpgpu_thread_idx()] = color;
}

/*
 * `count` discs, in order (later ones on top): launch over gpgpu_dim3(1).
 *
 * Everything about a disc is the same in every lane, so the loops agree. A
 * row of a disc is at most 9 pixels; lane L draws the one pixel of it in a
 * column that is L modulo 32 and, when there is none (or it is off the
 * screen), stores to its own scratch word instead: no two lanes ever store to
 * one pixel, and no lane branches on its own.
 */
GPGPU_GLOBAL void nbody_draw(unsigned int *fb, const unsigned int *list, unsigned int count, unsigned int *dummy)
{
    const unsigned int lane = gpgpu_thread_idx();
    const unsigned int spare = (unsigned int)(dummy + lane);

    for (unsigned int k = 0; k < count; k++) {
        const unsigned int xy = list[2u * k], cr = list[2u * k + 1u];
        const int cx = (int)(xy << 16) >> 16, cy = (int)xy >> 16;
        const int r = (int)(cr >> 24);
        const unsigned int color = cr & 0xFFFFFFu;

        for (int dy = -r; dy <= r; dy++) {
            const int q = r * r - dy * dy + r; /* a little over r^2: rounder small discs */
            int hw = 0;
            for (int i = 1; i <= r; i++)
                hw += i * i <= q;
            const int y = cy + dy;
            const int x0 = cx - hw;
            const unsigned int offset = (lane - (unsigned int)x0) & 31u;
            const unsigned int x = (unsigned int)x0 + offset;
            const unsigned int on = (unsigned int)mask_of(offset <= (unsigned int)(2 * hw)) &
                                    (unsigned int)mask_of(x < NB_W) & (unsigned int)mask_of((unsigned int)y < NB_H);
            const unsigned int row = (unsigned int)y & (unsigned int)mask_of((unsigned int)y < NB_H);
            const unsigned int paint = color ? color : nb_background(row);
            const unsigned int pixel = (unsigned int)(fb + row * NB_W) + 4u * x;

            *(volatile unsigned int *)((pixel & on) | (spare & ~on)) = paint;
        }
    }
}

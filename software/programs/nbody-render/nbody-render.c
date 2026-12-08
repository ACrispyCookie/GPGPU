/*
 * nbody-render: Newtonian N-body simulation and HDMI renderer, all on the
 * GPGPU. See nbody-render.h for the physics, the number formats and the
 * renderer, and host.c for how it is driven.
 *
 * nb_mem is the demo's word map (it was the old RTL's DMEM): the host
 * uploads the initial image, each launch works on a copy of it in shared
 * memory and writes it back at the end, and each launch of nbody_render_frame over
 * gpgpu_dim3(1) integrates G_SUB leapfrog steps and draws one frame into
 * `fb` (1280 x 720 at most, as args[1..2] of the map say).
 */

/* The kernel is written for GCC's -Os: it keeps loop headers from being
 * copied and invariants from being kept live across the long loops, so the
 * lanes' small stacks do not overflow. */
#pragma GCC optimize ("Os", "no-tree-ch", "no-move-loop-invariants", "no-tree-loop-im", \
                      "no-schedule-insns", "no-tree-pre", "no-gcse")

#include "gpgpu_device.h"
#include "nbody-render.h"

GPGPU_DEVICE int nb_mem[NB_WORDS];  /* the state between frames */
GPGPU_SHARED int nb_smem[NB_WORDS]; /* the frame works on this copy: BRAM, not DDR */

/* Lane l copies words l, l + 32, ... A loop in asm on scratch registers
 * only: in C it adds to the kernel's stack frame (a lane has 128 bytes, and
 * the frame needs most of them). The count is the same in every lane. */
#define COPY_WORDS(dst, src)                                                        \
    do {                                                                            \
        unsigned int off_ = 4u * gpgpu_thread_idx();                                \
        __asm__ volatile("li   t2, %[n]\n"                                          \
                         "add  t0, %[d], %[o]\n"                                    \
                         "add  t1, %[s], %[o]\n"                                    \
                         "1:\n"                                                     \
                         "lw   t3, 0(t1)\n"                                         \
                         "sw   t3, 0(t0)\n"                                         \
                         "addi t0, t0, %[step]\n"                                   \
                         "addi t1, t1, %[step]\n"                                   \
                         "addi t2, t2, -1\n"                                        \
                         "bnez t2, 1b\n"                                            \
                         :                                                          \
                         : [d] "r"(dst), [s] "r"(src), [o] "r"(off_), [n] "i"(NB_WORDS / NB), \
                           [step] "i"(4 * NB)                                       \
                         : "t0", "t1", "t2", "t3", "memory");                       \
    } while (0)

GPGPU_GLOBAL void nbody_render_frame(unsigned int *fb)
{
    COPY_WORDS(nb_smem, nb_mem);
    gpgpu_syncthreads();
    store_uniform(W_ARGS, (int)(uintptr_t)fb);
    run_frame();
    gpgpu_syncthreads();
    COPY_WORDS(nb_mem, nb_smem);
}

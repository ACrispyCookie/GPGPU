#ifndef NBODY_RENDER_H
#define NBODY_RENDER_H

/*
 * nbody-render: a Newtonian N-body simulation that the GPGPU both integrates
 * and renders to the HDMI framebuffer, one frame per kernel run.
 *
 * Ported to the runtime from the nbody-3d HUD demo, which ran on the old RTL
 * (DMEM, 2048 instructions of IMEM). Its "DMEM" is now nb_mem, 2048 words
 * of GMEM, which each launch copies into shared memory (BRAM, as DMEM was)
 * and back (nbody-render.c): the word map below is unchanged, so are the
 * physics and the renderer. The host program runs the init natively and
 * uploads the image; every launch of nbody_render_frame draws one frame.
 *
 * Physics (one body per lane, CORES = 32 bodies)
 * ----------------------------------------------
 * a_i = sum_j G m_j (r_j - r_i) / (|r_j - r_i|^2 + eps^2)^(3/2)
 *
 * integrated with the kick-drift-kick leapfrog (velocity Verlet), the
 * symplectic, time-reversible second-order scheme of production N-body codes.
 * Every number is an integer:
 *
 *   positions   64-bit fixed point Q32.32, in length units u (scene ~ 2^20 u)
 *   velocities  64-bit fixed point Q32.32, in u per step
 *   masses      integers 1..4095; G m = m * 2^G_EXP u^3 / step^2
 *
 * The GPU has no divider and its multiplier returns only the low 32 bits, so
 * the pair force is built from exact integer pieces: 32x32->64 products from
 * four 16-bit multiplies, a bit-by-bit square root, and two 64/32 restoring
 * divisions (shift and subtract), all branch-free so the 32 lanes stay in
 * lockstep. Each pair is normalized like a floating-point number (shared
 * shift for the separation vector, exponent for r^2), so every pair keeps
 * about 30 significant bits from the closest encounter to the far edge, more
 * than a float's 24, and the 64-bit state accumulates kicks without loss.
 * The x86 build runs the same integer code, so it is bit-exact with the GPU.
 *
 * Energy is conserved by the integrator up to its O(dt^2) oscillation; the
 * kernel computes the total energy (kinetic + pairwise potential, softened)
 * every frame and shows its drift from the first frame on the HUD.
 *
 * Rendering (1280 x 720, each pixel stored at most once per frame)
 * ------------------------------------------------------------------
 * A camera orbits the scene. Each lane projects its body (perspective, by
 * software division) into a glowing sprite: a white-hot core, a halo in the
 * body's color scaled by depth, and diffraction spikes on stars. Each lane
 * also keeps the last TRAIL_LEN positions of its body in 3D and projects
 * them into fading trail dots; the lanes sort all dots by screen row with a
 * parallel bitonic sort. The screen is drawn in bands of 8 rows and tiles of
 * 32 x 8 pixels, as the terrain kernel does: lane t lists the bodies and
 * dots that reach tile column t (a bit mask each) and decides what to do
 * with the tile; a lane paints its column of the tile in registers (two
 * halves of 4 pixels) and stores it row by row, one 32-word burst per row.
 * The display shows this one framebuffer, so tiles that were sky and are
 * sky are not stored again (stores, ~40 cycles each, bound the frame rate);
 * tiles that had content are cleared. Stars, a sky gradient and a HUD
 * (5x7 font in DMEM: title, method, step count, energy drift) complete it.
 *
 * The init (scenario, font, HUD text, tables) runs natively on the host
 * (host.c, on the A9 or with the simulator) and the image is uploaded.
 *
 * The GPU's rules: lanes branch together with lane 0, so every branch here
 * depends on values that are the same in every lane and per-lane choices are
 * masks; only word loads and stores; no AUIPC (all inlined); nothing in
 * .data/.rodata; state lives at fixed words of nb_mem.
 */

#include <stdint.h>
#include "gpgpu_config.h"
#include "gpgpu_math.h"

#if GPGPU_NUM_CORES != 32
#error "nbody-render simulates one body per lane and needs exactly 32 lanes"
#endif

#define NB        32            /* bodies = lanes */

/* ---- Physics constants -------------------------------------------------- */

#define G_EXP     29            /* G m = m << G_EXP  (u^3 / step^2) */
#define EPS_LOG   15            /* softening length eps = 2^15 u (scene 2^20) */
#define POS_LIMIT (1 << 28)     /* |position| is clamped below this (u) */
#define DEFAULT_SUBSTEPS 4      /* leapfrog steps per frame */

/* ---- Rendering constants ------------------------------------------------ */

#define TRAIL_LEN    8          /* trail points per body (power of 2) */
#define TRAIL_LOG    3
#define TRAIL_EVERY  8          /* a trail point every 8 frames (power of 2) */
#define TRAIL_EVLOG  3
#define ND           (NB * TRAIL_LEN) /* dots, a power of 2 for the bitonic sort */
#define ND_LOG       8

#define RSHIFT    6             /* render units = u >> 6 (scene radius 2^14) */
#define TSHIFT    11            /* trail units  = u >> 11 */
#define CAM_DIST  56000         /* camera distance, render units */
#define FOCAL     1000          /* pixels at distance 1 */
#define ZNEAR     6000
#define PITCH     80            /* camera elevation, phase units (TURN 1024): 28 deg */
#define TILE_W    32
#define TILE_H    8
#define MAX_TILES 40            /* width <= 1280 */
#define MAX_BANDS 90            /* height <= 720 */
#define HALO_MAX  (56 * 16)     /* halo radius limit, Q4 pixels */

#define HUD_X     24            /* HUD text origin, pixels */
#define HUD_Y     20
#define HUD_COLS  52            /* characters per line */
#define HUD_LINES 3
#define CHAR_W    12            /* 5x7 glyphs at 2x, 2 pixels apart */
#define LINE_H    18
#define HUD_W     (HUD_COLS * CHAR_W)
#define HUD_H     (HUD_LINES * LINE_H)

/* ---- DMEM map (word indices; byte address = 4 * index) ------------------ */

#define W_ARGS    16            /* GPGPU_ARGS: fb, width, height, frame | scenario << 24 */
#define W_G       20            /* globals */
#define G_HEAD    (W_G + 0)     /* trail ring head */
#define G_STEPS   (W_G + 1)     /* leapfrog steps since the start */
#define G_E0L     (W_G + 2)     /* 2E of the first frame, Q8, 64-bit */
#define G_E0H     (W_G + 3)
#define G_EL      (W_G + 4)     /* 2E now */
#define G_EH      (W_G + 5)
#define G_SUB     (W_G + 6)     /* substeps per frame (host may change) */
#define G_PPB     (W_G + 7)     /* (E - E0) / |E0| in parts per billion */
#define G_PX      (W_G + 8)     /* total momentum, x y z (diagnostic) */
#define W_DUMMY   64            /* 32: stores of lanes with nothing to store */
#define W_BODY    96            /* 14 arrays of NB words */
#define B_XL      0
#define B_XH      1
#define B_YL      2
#define B_YH      3
#define B_ZL      4
#define B_ZH      5
#define B_VXL     6
#define B_VXH     7
#define B_VYL     8
#define B_VYH     9
#define B_VZL     10
#define B_VZH     11
#define B_MASS    12            /* m | log2(m) << 12 | radius << 16 */
#define B_COL     13            /* 0x00RRGGBB */
#define W_SPR     (W_BODY + 14 * NB) /* 7 arrays of NB words: the projected sprites */
#define S_X       0             /* screen position, Q4 pixels */
#define S_Y       1
#define S_RH2     2             /* halo radius squared (Q8) | radius (Q4) << 20 | star << 31; 0: hidden */
#define S_INV     3             /* 2^31 / radius squared */
#define S_COL     4             /* halo color, depth-shaded */
#define S_BANDS   5             /* bands b0..b1 the halo reaches, b0 | b1 << 16 (signed); none: b0 > b1 */
#define S_TILES   6             /* tile columns t0..t1, the same way */
#define W_TILE    (W_SPR + 7 * NB)   /* 3 x MAX_TILES: a band's tile lists */
#define T_BODY    0
#define T_DOT     MAX_TILES
#define T_ACT     (2 * MAX_TILES)     /* what paint does with the tile: */
#define ACT_SKIP  0                   /*   sky now and last frame: leave it */
#define ACT_CLEAR 1                   /*   sky now, content last frame: clear it */
#define ACT_PAINT 2                   /*   content: paint it */
#define ACT_HUD   4                   /*   (with ACT_PAINT) and the HUD text */
#define W_ESUM    W_TILE             /* 2 x NB: per-body 2E (energy phase only) */
#define W_ACC     W_DOTS             /* 6 x NB: acceleration sums (physics only) */
#define W_Q       W_TILE             /* 3 x NB: scaled pair components (physics only; the
                                        energy sums replace them after each lane's pair loop) */
#define W_TRAIL   (W_TILE + 128)     /* NB x TRAIL_LEN: packed 3D trail points */
#define W_DOTS    (W_TRAIL + ND)     /* ND: projected dots, sorted by row */
#define W_TEXT    (W_DOTS + ND)      /* HUD_LINES x HUD_COLS glyph indices, 4 per word */
#define NGLYPH    47
#define W_FONT    (W_TEXT + HUD_LINES * HUD_COLS / 4)
#define W_CTZ     (W_FONT + 2 * NGLYPH)  /* 32: de Bruijn table for the lowest set bit */
#define W_MAGIC   (W_CTZ + 32)           /* NB_MAGIC once the init has run */
#define W_DRAWN   (W_MAGIC + 1)          /* 3 x MAX_TILES: per tile column, bands painted last frame */
#define W_END     (W_DRAWN + 3 * MAX_TILES)
#define NB_MAGIC  0x4E423344             /* "NB3D" */

/* The runtime gives each lane its own stack; nb_mem only holds the map. */
#define NB_WORDS     2048
#if W_END > NB_WORDS
#error "nbody-render's word map does not fit nb_mem"
#endif

#define BODY(f, b)  AT(W_BODY + NB * (f) + (b))
#define SPR(f, b)   AT(W_SPR + NB * (f) + (b))

#define TRAIL_NONE  ((int)0x80000000u)
#define DOT_NONE    ((int)0xFFFFFFFFu)

/* ---- Lane plumbing ------------------------------------------------------- */

#ifdef __riscv
extern int nb_smem[NB_WORDS]; /* shared memory, a copy of nb_mem for the launch: nbody-render.c */
#define AT(word) (((volatile int *)nb_smem)[(word)])
#define ADDR(word) ((volatile int *)nb_smem + (word))
#define LANE() ((int)gpgpu_thread_idx())
#else
extern int nb_dmem[NB_WORDS];
extern int nb_lane;
#define AT(word) (nb_dmem[(word)])
#define ADDR(word) ((volatile int *)(nb_dmem + (word)))
#define LANE() nb_lane
#endif

INLINE int opaque(int v)
{
    __asm__("" : "+r"(v));
    return v;
}

/* Comparisons of per-lane values as SLT/SLTU results. Written in C, GCC
 * may compute a condition with a branch (it did, at -Os), and a branch on a
 * lane's own value breaks lockstep; asm results cannot become branches. */
#ifdef __riscv
INLINE uint32_t ltu(uint32_t a, uint32_t b)
{
    uint32_t r;

    __asm__("sltu %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}

INLINE uint32_t lts(int a, int b)
{
    uint32_t r;

    __asm__("slt %0, %1, %2" : "=r"(r) : "r"(a), "r"(b));
    return r;
}
#else
INLINE uint32_t ltu(uint32_t a, uint32_t b) { return a < b; }
INLINE uint32_t lts(int a, int b) { return a < b; }
#endif
INLINE uint32_t equ(uint32_t a, uint32_t b) { return ltu(a ^ b, 1u); }

/* The same as masks: ~0 when true, else 0. */
INLINE int m_lt(int a, int b) { return -(int)lts(a, b); }
INLINE int m_ltu(uint32_t a, uint32_t b) { return -(int)ltu(a, b); }
INLINE int m_eq(int a, int b) { return -(int)equ((uint32_t)a, (uint32_t)b); }
INLINE int m_ne(int a, int b) { return ~m_eq(a, b); }

INLINE int min_int(int a, int b) { return select_mask(m_lt(a, b), a, b); }
INLINE int max_int(int a, int b) { return select_mask(m_lt(b, a), a, b); }
INLINE int clamp_int(int v, int lo, int hi) { return min_int(max_int(v, lo), hi); }
INLINE uint32_t minu(uint32_t a, uint32_t b) { return (uint32_t)select_mask(m_ltu(a, b), (int)a, (int)b); }

INLINE volatile int *select_ptr(int mask, volatile int *a, volatile int *b)
{
    intptr_t m = mask;

    return (volatile int *)((intptr_t)b ^ (((intptr_t)a ^ (intptr_t)b) & m));
}

/* A value every lane has: lane 0 stores it, the others store to their own
 * DUMMY word (the BRAM serializes stores to one word, not to different ones).
 * The native build runs the lanes one after another, so every lane stores. */
INLINE void store_uniform(int word, int value)
{
#ifdef __riscv
    *select_ptr(m_eq(LANE(), 0), ADDR(word), ADDR(W_DUMMY + LANE())) = value;
#else
    AT(word) = value;
#endif
}

/* A lane's store where `mask` is ~0, else to its DUMMY word. */
INLINE void store_if(int mask, int word, int value)
{
    *select_ptr(mask, ADDR(word), ADDR(W_DUMMY + LANE())) = value;
}

/* ---- 64-bit integers as word pairs ---------------------------------------
 * The core has no carry flag and 64-bit C on rv32 compiles to branches and
 * MULHU, so 64-bit values are explicit (lo, hi) pairs and every operation is
 * straight-line code. */

typedef struct {
    uint32_t lo, hi;
} w64;

INLINE w64 mk64(uint32_t hi, uint32_t lo) { w64 r = { lo, hi }; return r; }

INLINE w64 add64(w64 a, w64 b)
{
    w64 r;

    r.lo = a.lo + b.lo;
    r.hi = a.hi + b.hi + ltu(r.lo, a.lo);
    return r;
}

INLINE w64 sub64(w64 a, w64 b)
{
    w64 r;

    r.lo = a.lo - b.lo;
    r.hi = a.hi - b.hi - ltu(a.lo, b.lo);
    return r;
}

/* -a where m is ~0, a where m is 0. */
INLINE w64 cneg64(w64 a, uint32_t m)
{
    uint32_t inc = m & 1u;

    a.lo ^= m;
    a.hi ^= m;
    a.lo += inc;
    a.hi += ltu(a.lo, inc);
    return a;
}

/* a >> r, r in 0..31 (logical). */
INLINE w64 shr64(w64 a, uint32_t r)
{
    w64 o;

    o.lo = (a.lo >> r) | ((a.hi << 1) << (31u - r));
    o.hi = a.hi >> r;
    return o;
}

/* a >> r, r in 0..63 (logical). */
INLINE w64 shr64_any(w64 a, uint32_t r)
{
    uint32_t big = 0u - (r >> 5);             /* r < 64 */
    uint32_t s = r & 31u;
    uint32_t lo = (a.lo >> s) | ((a.hi << 1) << (31u - s));
    uint32_t hi = a.hi >> s;
    w64 o;

    o.lo = (uint32_t)select_mask((int)big, (int)hi, (int)lo);
    o.hi = hi & ~big;
    return o;
}

/* a << l, l in 0..31. */
INLINE w64 shl64(w64 a, uint32_t l)
{
    w64 o;

    o.hi = (a.hi << l) | ((a.lo >> 1) >> (31u - l));
    o.lo = a.lo << l;
    return o;
}

/* a * b, full 64-bit product, from four 16 x 16 multiplies. */
INLINE w64 umul64(uint32_t a, uint32_t b)
{
    uint32_t al = a & 0xFFFFu, ah = a >> 16, bl = b & 0xFFFFu, bh = b >> 16;
    uint32_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
    uint32_t mid = lh + hl;
    uint32_t mc = ltu(mid, lh) << 16;
    w64 r;

    r.lo = ll + (mid << 16);
    r.hi = hh + (mid >> 16) + mc + ltu(r.lo, ll);
    return r;
}

/* a * m for a 64-bit a and m < 2^16. */
INLINE w64 mul64_small(w64 a, uint32_t m)
{
    w64 r = umul64(a.lo, m);

    r.hi += a.hi * m;
    return r;
}

/* floor((nh:nl) / d) for nh < d: restoring division, one quotient bit per
 * step, the same 32 steps in every lane. */
INLINE uint32_t udiv64(uint32_t nh, uint32_t nl, uint32_t d)
{
#pragma GCC unroll 1
    for (int i = 0; i < 32; i++) {
        uint32_t top = nh >> 31;

        nh = (nh << 1) | (nl >> 31);
        nl <<= 1;
        uint32_t ge = top | (ltu(nh, d) ^ 1u);
        nh -= d & (0u - ge);
        nl |= ge;
    }
    return nl;
}

/* floor(sqrt(m * 2^32)): digit by digit, two radicand bits per step. The
 * first 16 steps take m's bits and keep the remainder in 32 bits; the last
 * 16 take zeros and keep it in 64. */
INLINE uint32_t isqrt_hi(uint32_t m)
{
    uint32_t root = 0, rem = 0;

#pragma GCC unroll 1
    for (int i = 0; i < 16; i++) {
        rem = (rem << 2) | (m >> 30);
        m <<= 2;
        uint32_t trial = (root << 2) | 1u;
        uint32_t ge = ltu(rem, trial) ^ 1u;
        rem -= trial & (0u - ge);
        root = (root << 1) | ge;
    }
    uint32_t rh = 0;
#pragma GCC unroll 1
    for (int i = 0; i < 16; i++) {
        rh = (rh << 2) | (rem >> 30);
        rem <<= 2;
        uint32_t th = root >> 30, tl = (root << 2) | 1u;
        uint32_t below = ltu(rem, tl);
        uint32_t ge = ltu(th, rh) | (equ(rh, th) & (below ^ 1u));
        uint32_t gm = 0u - ge;
        uint32_t borrow = below & ge;
        rem -= tl & gm;
        rh -= (th & gm) + borrow;
        root = (root << 1) | ge;
    }
    return root;
}

/* Leading zeros of x != 0. */
INLINE uint32_t clz32(uint32_t x)
{
    uint32_t n = 0, m;

    m = (uint32_t)mask_of(x < 0x10000u);    n += m & 16u; x = (uint32_t)select_mask((int)m, (int)(x << 16), (int)x);
    m = (uint32_t)mask_of(x < 0x1000000u);  n += m & 8u;  x = (uint32_t)select_mask((int)m, (int)(x << 8), (int)x);
    m = (uint32_t)mask_of(x < 0x10000000u); n += m & 4u;  x = (uint32_t)select_mask((int)m, (int)(x << 4), (int)x);
    m = (uint32_t)mask_of(x < 0x40000000u); n += m & 2u;  x = (uint32_t)select_mask((int)m, (int)(x << 2), (int)x);
    n += (x >> 31) ^ 1u;
    return n;
}

/* Bit length of x in 2^15 .. 2^29 (32 - clz): comparisons as values, no
 * masks, the same steps in every lane. */
INLINE uint32_t bitlen_15_29(uint32_t x)
{
    uint32_t n = 16, t;

    t = (ltu(x, 1u << 23) ^ 1u) << 3; n += t; x >>= t;   /* x < 2^23 after */
    t = (ltu(x, 1u << 19) ^ 1u) << 2; n += t; x >>= t;   /* x < 2^19 */
    t = (ltu(x, 1u << 17) ^ 1u) << 1; n += t; x >>= t;   /* x < 2^17 */
    t = ltu(x, 1u << 16) ^ 1u;        n += t;            /* x < 2^16 ... */
    return n;
}

/* Lowest set bit of a uniform m != 0, by a de Bruijn product and the table
 * the init stores at W_CTZ. */
INLINE int low_bit(uint32_t m)
{
    return AT(W_CTZ + (int)(((m & (0u - m)) * 0x077CB531u) >> 27));
}

/* a * c >> 14 for |a| < 2^17 and a Q14 c: 32-bit safe. */
INLINE int mulq14(int a, int c) { return (a * c) >> 14; }

INLINE uint32_t hash32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

/* ---- Bodies -------------------------------------------------------------- */

INLINE int mass_of(uint32_t mw) { return (int)(mw & 0xFFFu); }
INLINE int radius_of(uint32_t mw) { return (int)(mw >> 16); }

/*
 * Half of the acceleration of body i from all bodies, Q32.32 per component,
 * added to the body's velocity `kicks` times (1: a half kick, 2: two half
 * kicks merged). With `energy`, also stores 2E_i (kinetic minus potential,
 * Q8 of m u^2/step^2) for the energy phase.
 *
 * Per pair (d = r_j - r_i, |d| < 2^29 u):
 *   1. sh scales |d| (Q32.32) and eps down to < 2^30: ds = |d| >> sh.
 *   2. r2 = ds_x^2 + ds_y^2 + ds_z^2 + eps_s^2 in [2^58, 2^62);
 *      M = top 32 bits of r2 << z (z = 2 or 4): r2 = M 2^(32 - z), M >= 2^30.
 *   3. s = floor(sqrt(M 2^32)), q1 = floor(2^62 / s) (= 2^30 / sqrt(M)),
 *      Q = floor(q1 2^30 / M) = 2^92 / (M s), i.e. M^-3/2 up to scale.
 *   4. a = G m_j d / r^3 = m_j ds Q 2^(G_EXP + 1.5 z - 2 sh - 28) in Q32.32;
 *      with m_j = mm 2^(me - 11), W = mm Q >> 12: half a = W ds >> rs,
 *      rs = 28 + 2 sh - me - G_EXP - 1.5 z.
 *   5. m_j / r = mm q1 2^(me + z/2 - sh + 5) in Q46 (for the energy).
 * Magnitudes are shifted before the sign is applied, so the force of i on j
 * and of j on i round the same way.
 */
/* |r_j - r_i| along axis c, its sign mask in *m. */
INLINE w64 abs_delta(int c, int j, uint32_t *m)
{
    int f = W_BODY + NB * (2 * c);
    w64 e = sub64(mk64((uint32_t)AT(f + NB + j), (uint32_t)AT(f + j)),
                  mk64((uint32_t)AT(f + NB + LANE()), (uint32_t)AT(f + LANE())));

    *m = (uint32_t)((int)e.hi >> 31);
    return cneg64(e, *m);
}

INLINE void eval_kick(int kicks, int energy)
{
    w64 pot = { 0, 0 };

    /* The sums and the scaled components live in DMEM words of this lane:
     * the loop keeps few values in registers, so nothing spills. */
#pragma GCC unroll 1
    for (int c = 0; c < 6; c++)
        AT(W_ACC + NB * c + LANE()) = 0;

#pragma GCC unroll 1
    for (int j = 0; j < NB; j++) {
        uint32_t top = 1u << EPS_LOG, sg = 0, m;

        /* The scale: |d| of the largest component (and eps) below 2^30. */
#pragma GCC unroll 1
        for (int c = 0; c < 3; c++)
            top |= abs_delta(c, j, &m).hi;
        uint32_t sh = bitlen_15_29(top) + 2u;

        /* r^2 of the scaled components, normalized. eps_s^2 = 2^(2 (EPS_LOG
         * + 32 - sh)) >= 2^32. */
        w64 r2 = { 0, 1u << (2u * (EPS_LOG + 32u - sh) - 32u) };
#pragma GCC unroll 1
        for (int c = 0; c < 3; c++) {
            uint32_t q = shr64(abs_delta(c, j, &m), sh).lo;

            AT(W_Q + NB * c + LANE()) = (int)q;
            sg |= (m & 1u) << c;
            r2 = add64(r2, umul64(q, q));
        }
        uint32_t z = 2u + (ltu(r2.hi, 1u << 28) << 1);
        uint32_t mn = (r2.hi << z) | (r2.lo >> (32u - z));

        /* M^-3/2 by square root and two divisions. */
        uint32_t q1 = udiv64(1u << 30, 0, isqrt_hi(mn));
        uint32_t qq = udiv64(q1 >> 2, q1 << 30, mn);

        /* The half kick of this pair. */
        uint32_t mw = (uint32_t)BODY(B_MASS, j);
        uint32_t me = (mw >> 12) & 0xFu;
        uint32_t mm = (mw & 0xFFFu) << (11u - me);
        w64 wq = umul64(qq, mm);
        uint32_t w = (wq.hi << 20) | (wq.lo >> 12);
        uint32_t rs = 28u + 2u * sh - me - (uint32_t)G_EXP - z - (z >> 1);

#pragma GCC unroll 1
        for (int c = 0; c < 3; c++) {
            int f = W_ACC + NB * (2 * c) + LANE();
            w64 h = cneg64(shr64_any(umul64(w, (uint32_t)AT(W_Q + NB * c + LANE())), rs), 0u - ((sg >> c) & 1u));
            w64 acc = add64(mk64((uint32_t)AT(f + NB), (uint32_t)AT(f)), h);

            AT(f) = (int)acc.lo;
            AT(f + NB) = (int)acc.hi;
        }

        /* The potential, but not of the body on itself. */
        if (energy) {
            w64 t = shr64(umul64(q1, mm), sh - 5u - me - (z >> 1));
            uint32_t other = (uint32_t)m_ne(j, LANE());

            t.lo &= other;
            t.hi &= other;
            pot = add64(pot, t);
        }
    }

    /* Kick, and with `energy`, 2 KE = m |v|^2 (v in Q16, |v| < 2^15 u/step;
     * squares Q32, >> 24 to Q8). */
    w64 v2 = { 0, 0 };
#pragma GCC unroll 1
    for (int c = 0; c < 3; c++) {
        int f = W_BODY + NB * (6 + 2 * c) + LANE();
        int g = W_ACC + NB * (2 * c) + LANE();
        w64 a = mk64((uint32_t)AT(g + NB), (uint32_t)AT(g));

        if (kicks == 2)
            a = add64(a, a);
        w64 v = add64(mk64((uint32_t)AT(f + NB), (uint32_t)AT(f)), a);
        AT(f) = (int)v.lo;
        AT(f + NB) = (int)v.hi;
        uint32_t u = (uint32_t)abs_int((int)((v.hi << 16) | (v.lo >> 16)));
        v2 = add64(v2, umul64(u, u));
    }

    if (energy) {
        uint32_t mass = (uint32_t)mass_of((uint32_t)BODY(B_MASS, LANE()));
        w64 ke = mul64_small(shr64(v2, 24), mass);
        /* 2 PE = m_i sum_j m_j G / r = m_i S 2^(G_EXP + 8 - 46) in Q8. */
        w64 pe = mul64_small(shr64(pot, 38 - G_EXP), mass);
        w64 e = sub64(ke, pe);

        AT(W_ESUM + LANE()) = (int)e.lo;
        AT(W_ESUM + NB + LANE()) = (int)e.hi;
    }
}

/* The drift x += v, positions clamped inside the box. */
INLINE void drift(void)
{
    int i = LANE();

#pragma GCC unroll 1
    for (int c = 0; c < 3; c++) {
        int fl = W_BODY + NB * (2 * c) + i;
        w64 x = mk64((uint32_t)AT(fl + NB), (uint32_t)AT(fl));
        w64 v = mk64((uint32_t)AT(fl + 6 * NB + NB), (uint32_t)AT(fl + 6 * NB));

        x = add64(x, v);
        int out = m_ne(((int)x.hi + POS_LIMIT) >> 29, 0); /* outside -2^28..2^28 */
        int lim = select_mask((int)x.hi >> 31, -POS_LIMIT, POS_LIMIT - 1);
        x.hi = (uint32_t)select_mask(out, lim, (int)x.hi);
        x.lo &= ~(uint32_t)out;
        AT(fl) = (int)x.lo;
        AT(fl + NB) = (int)x.hi;
    }
}

/* Sum of the 2E_i of the energy phase: every lane computes the total. */
INLINE void energy_sum(int first)
{
    w64 e = { 0, 0 };

#pragma GCC unroll 1
    for (int j = 0; j < NB; j++)
        e = add64(e, mk64((uint32_t)AT(W_ESUM + NB + j), (uint32_t)AT(W_ESUM + j)));
    store_uniform(G_EL, (int)e.lo);
    store_uniform(G_EH, (int)e.hi);
    if (first) {
        store_uniform(G_E0L, (int)e.lo);
        store_uniform(G_E0H, (int)e.hi);
    }

    /* (E - E0) / |E0| in ppb: both shifted so that |E0| < 2^31, then a 64/32
     * division of |dE| * 10^9. */
    w64 e0 = mk64((uint32_t)AT(G_E0H), (uint32_t)AT(G_E0L));
    w64 de = sub64(e, e0);
    uint32_t s0 = (uint32_t)((int)e0.hi >> 31), sd = (uint32_t)((int)de.hi >> 31);

    e0 = cneg64(e0, s0);
    de = cneg64(de, sd);
#pragma GCC unroll 1
    while ((e0.hi | (e0.lo >> 31)) != 0) {
        e0 = shr64(e0, 1);
        de = shr64(de, 1);
    }
    uint32_t den = e0.lo, num = de.lo | (uint32_t)mask_of(de.hi != 0);
    int ppb = 0;
    if (den != 0) {
        w64 n = umul64(num, 1000000000u);
        ppb = (n.hi < den) ? (int)udiv64(n.hi, n.lo, den) : 0x7FFFFFFF;
    }
    store_uniform(G_PPB, sd ? -ppb : ppb);
}

#ifndef __riscv  /* the init runs natively only (IMEM) */
/* ---- Initial conditions --------------------------------------------------
 * Every lane builds its own body, the same steps in every lane; then the
 * center of mass is moved to rest at the origin. */

/* Q32.32 of a Q14 fraction of an integer: a * c / 2^14, |c| <= 2^14. */
INLINE w64 frac64(uint32_t a, int c)
{
    uint32_t s = (uint32_t)(c >> 31);
    w64 p = umul64(a, (uint32_t)abs_int(c));

    return cneg64(shl64(p, 18), s);
}

/* Q32.32 of v (Q16) times a Q14 c: v c 2^30 << 2. */
INLINE w64 vcomp(uint32_t v, int c)
{
    return cneg64(shl64(umul64(v, (uint32_t)abs_int(c)), 2), (uint32_t)(c >> 31));
}

/* sqrt(G M / r) in Q16 u/step. */
INLINE uint32_t circular_q16(uint32_t mass, uint32_t r)
{
    uint32_t v2 = udiv64(mass >> (32 - G_EXP), mass << G_EXP, r);

    return isqrt_hi(v2);
}

INLINE uint32_t icbrt(uint32_t m)
{
    uint32_t c = 0;

#pragma GCC unroll 1
    for (uint32_t k = 1; k <= 16; k++)
        c += (uint32_t)(k * k * k <= m);
    return c;
}

/* Colors (init only, so the table costs no IMEM): stars (m >= 100) from
 * warm white to blue-white by mass, small bodies from a palette by index. */
INLINE uint32_t body_color(int i, uint32_t mass)
{
    static const uint32_t palette[8] = { 0x50C8FF, 0xFFC850, 0xFF64C8, 0x96FF78,
                                         0xFF8C3C, 0xAA82FF, 0x40FFD8, 0xFF5050 };
    if (mass >= 1000u)
        return 0xC8DCFF;
    if (mass >= 100u)
        return (i & 1) ? 0xFFE6C8 : 0xDCE6FF;
    return palette[i & 7];
}

INLINE void store_body(int i, w64 x, w64 y, w64 z, w64 vx, w64 vy, w64 vz, uint32_t mass)
{
    /* A massless test particle (scenario 0's planets): log2 field 0, and
     * the sprite of a mass-1 body. */
    uint32_t c = mass ? icbrt(mass) : 1u;
    uint32_t me = mass ? 31u - clz32(mass) : 0u;

    BODY(B_XL, i) = (int)x.lo;   BODY(B_XH, i) = (int)x.hi;
    BODY(B_YL, i) = (int)y.lo;   BODY(B_YH, i) = (int)y.hi;
    BODY(B_ZL, i) = (int)z.lo;   BODY(B_ZH, i) = (int)z.hi;
    BODY(B_VXL, i) = (int)vx.lo; BODY(B_VXH, i) = (int)vx.hi;
    BODY(B_VYL, i) = (int)vy.lo; BODY(B_VYH, i) = (int)vy.hi;
    BODY(B_VZL, i) = (int)vz.lo; BODY(B_VZH, i) = (int)vz.hi;
    BODY(B_MASS, i) = (int)(mass | (me << 12) | ((80u + 30u * c) << 16));
    BODY(B_COL, i) = (int)body_color(i, mass);
}

/*
 * Scenario 0: a binary star with 30 planets on circumbinary orbits, built to
 * stay together for the whole run. A first version (planets of mass 1..8
 * against two 400s, the innermost at 2.4 binary separations, orbits 0.02 R
 * apart and +-6 % eccentric) fell apart: the planets scattered each other
 * onto the binary, which ejected 29 of 30 within ~10^5 steps. Thirty planets
 * that attract each other cannot be stable this tightly packed: their
 * spacing is below their mutual Hill radius even at the smallest integer
 * mass ratio, 1/4095 (mass-1 planets around two 4000s: ~5 of 30 lost in
 * 6 * 10^5 steps). So:
 *   - the planets are test particles (mass 0): they feel the exact
 *     Newtonian pull of both stars but do not pull back, the restricted
 *     N-body problem; the binary is an exact two-body Newtonian orbit and
 *     the energy diagnostic is the binary's;
 *   - the innermost orbit is at S0_RIN / S0_SEP = 3.75 binary separations,
 *     beyond the circumbinary stability limit of ~2.4 (Holman & Wiegert
 *     1999);
 *   - orbits are circular, radii geometric, and each speed is the circular
 *     speed of the actual softened force including the binary's quadrupole:
 *     v^2 = G M r^2 / (r^2 + eps^2)^(3/2) (1 + 3/16 (d / r)^2);
 *   - the binary's own speed includes the softening, so it is circular.
 * The state is computed natively in double precision and rounded to Q32.32;
 * from there everything is integer. Tested: 10^5 frames, every planet within
 * 1.01 R, energy within 0.04 ppm.
 */
#define R_SCENE (1 << 20)
#ifndef S0_MSTAR
#define S0_MSTAR 400            /* mass of each star */
#endif
#ifndef S0_MPLANET
#define S0_MPLANET 0            /* mass of each planet: test particles */
#endif
#ifndef S0_SEP
#define S0_SEP 0.12             /* binary separation / R */
#endif
#ifndef S0_RIN
#define S0_RIN 0.45             /* innermost planet / R */
#endif
#ifndef S0_ROUT
#define S0_ROUT 1.0             /* outermost planet / R */
#endif

static double nb_sqrt(double x)
{
    double s = x > 1.0 ? x : 1.0;

    for (int k = 0; k < 200 && x > 0.0; k++)
        s = 0.5 * (s + x / s);
    return x > 0.0 ? s : 0.0;
}

static w64 q32_of(double u)
{
    int64_t q = (int64_t)(u * 4294967296.0 + (u >= 0.0 ? 0.5 : -0.5));

    return mk64((uint32_t)((uint64_t)q >> 32), (uint32_t)q);
}

static void init_binary_system(int i, uint32_t h, uint32_t h2)
{
    const double R = R_SCENE, eps2 = (double)(1 << EPS_LOG) * (double)(1 << EPS_LOG);
    const double G = (double)(1u << G_EXP), d = S0_SEP * R;
    double x, y, z = 0.0, vx, vy, vz = 0.0;
    uint32_t mass;

    (void)h2;
    if (i < 2) {
        /* v^2 / (d / 2) = G m d / (d^2 + eps^2)^(3/2) */
        double v = nb_sqrt(G * S0_MSTAR * d * d / (2.0 * (d * d + eps2) * nb_sqrt(d * d + eps2)));
        double side = i ? -1.0 : 1.0;

        mass = S0_MSTAR;
        x = side * d / 2.0; y = 0.0;
        vx = 0.0; vy = side * v;
    } else {
        int k = i - 2, n = NB - 3;
        double lo = 1.0, hi = 2.0, ratio = S0_ROUT / S0_RIN;

        for (int it = 0; it < 100; it++) {         /* q^n = ROUT / RIN */
            double q = 0.5 * (lo + hi), p = 1.0;
            for (int j = 0; j < n; j++)
                p *= q;
            if (p < ratio) lo = q; else hi = q;
        }
        double r = S0_RIN * R;
        for (int j = 0; j < k; j++)
            r *= lo;
        r *= 1.0 + ((double)(h2 & 255u) - 128.0) / 128.0 * 0.15 * (lo - 1.0);  /* small jitter */

        double menc = 2.0 * S0_MSTAR + (double)S0_MPLANET * k, dr = d / r;
        double v = nb_sqrt(G * menc * r * r / ((r * r + eps2) * nb_sqrt(r * r + eps2)) * (1.0 + 3.0 / 16.0 * dr * dr));
        int ang = k * 391 + (int)(h & 63);
        double c = cosine_q14(ang) / 16384.0, s = sine_q14(ang) / 16384.0;
        double t = (double)((int)((h >> 8) & 511) - 256) / 16384.0;   /* +-1.6 % tilt */

        mass = S0_MPLANET;
        x = r * c; y = r * s; z = r * s * t;
        vx = -v * s; vy = v * c; vz = v * c * t;
    }
    store_body(i, q32_of(x), q32_of(y), q32_of(z), q32_of(vx), q32_of(vy), q32_of(vz), mass);
}

/*
 * Scenarios (args[3] >> 24 on the first frame):
 *   0: a binary star (2 x 400) with 30 test-particle planets on circumbinary orbits;
 *   1: a cold-ish star cluster of 32 bodies (masses 4..64), virialized;
 *   2: a star (3000) with 31 planets on near-circular orbits;
 *   3: two 16-body disk galaxies on a collision course.
 * Positions in u (scene radius R = 2^20), circular speeds from the masses
 * inside each orbit.
 */
INLINE void init_body(int scen)
{
    int i = LANE();
    uint32_t h = hash32((uint32_t)i * 0x9E3779B9u + (uint32_t)scen * 0x85EBCA6Bu + 12345u);
    uint32_t h2 = hash32(h + 0x632BE5ABu);
    int ang = i * 391 + (int)(h & 63);              /* golden-angle spacing */
    int tilt = (int)((h >> 8) & 511) - 256;         /* Q14: +-1.6% */
    uint32_t mass, r, menc;
    int core;                                       /* ~0: sits at the center */
    int spin = 0;                                   /* ~0: clockwise */
    w64 ox = { 0, 0 }, oy = { 0, 0 }, ovx = { 0, 0 }, ovy = { 0, 0 };

    if (scen == 1) {
        /* Cluster: radii spread as a cube root (uniform density), random
         * directions, isotropic speeds of 0.56 v_circ(enclosed ~ total). */
        mass = 4u + (h2 & 63u);
        r = (R_SCENE / 18u) * (1u + icbrt(h2 >> 20));
        int el = (int)((h2 >> 8) & 511) - 256;
        int ce = cosine_q14(el), se = sine_q14(el);
        int c = cosine_q14(ang), s = sine_q14(ang);
        uint32_t v = circular_q16(32u * 36u, r + (R_SCENE >> 2));
        int va = (int)(h2 & 1023), vb = (int)((h >> 16) & 511) - 256;
        int cvb = cosine_q14(vb);

        v = (v >> 5) * 18u;
        store_body(i, frac64(r, mulq14(c, ce)), frac64(r, mulq14(s, ce)), frac64(r, se),
                   vcomp(v, mulq14(cosine_q14(va), cvb)), vcomp(v, mulq14(sine_q14(va), cvb)),
                   vcomp(v, sine_q14(vb)), mass);
        return;
    }

    if (scen == 2) {
        /* A star and 31 planets from R/8 out to R. */
        core = mask_of(i == 0);
        mass = (uint32_t)select_mask(core, 3000, 1 + (int)(h2 & 3u));
        r = (uint32_t)(R_SCENE / 8) + (uint32_t)i * (uint32_t)(R_SCENE / 36) + (h2 >> 21);
        menc = 3000u;
    } else if (scen == 3) {
        /* Two galaxies, lanes 0..15 and 16..31, cores 0 and 16, counter-
         * rotating, tilted against each other, falling together. */
        int g = i >> 4, k = i & 15;
        int sg = -g;                                  /* ~0 for the second */
        uint32_t vg = (circular_q16(1200u, R_SCENE) * 11u) >> 5;  /* ~ v / 3 (init only) */

        core = mask_of(k == 0);
        mass = (uint32_t)select_mask(core, 600, 3);
        r = (uint32_t)(R_SCENE / 24) + (uint32_t)k * (uint32_t)(R_SCENE / 60);
        menc = 600u + 3u * (uint32_t)k;
        ang = k * 391 + g * 300;
        spin = sg;
        tilt = select_mask(sg, -4000, 4000);
        ox = cneg64(mk64((uint32_t)(R_SCENE / 2), 0), (uint32_t)sg);
        oy = cneg64(mk64((uint32_t)(R_SCENE / 6), 0), (uint32_t)sg);
        ovx = vcomp(vg, select_mask(sg, 16384, -16384));
    } else {
        init_binary_system(i, h, h2);
        return;
    }

    /* A circular orbit of radius r at angle ang (+-6% speed: some
     * eccentricity) in the plane tilted by `tilt` about the x axis, around a
     * center (ox, oy) moving at (ovx, ovy). Cores sit at the center. */
    int c = cosine_q14(ang), s = sine_q14(ang);
    uint32_t keep = ~(uint32_t)core;
    uint32_t v = circular_q16(menc, r);
    int dir = select_mask(spin, -1, 1);

    v += (uint32_t)(((int)(v >> 7) * ((int)((h >> 20) & 15) - 8)) >> 3);
    w64 px = frac64(r, c), py = frac64(r, s), pz = frac64(r, mulq14(s, tilt));
    w64 vx = vcomp(v, -s * dir), vy = vcomp(v, c * dir), vz = vcomp(v, mulq14(c * dir, tilt));

    px.lo &= keep; px.hi &= keep; py.lo &= keep; py.hi &= keep; pz.lo &= keep; pz.hi &= keep;
    vx.lo &= keep; vx.hi &= keep; vy.lo &= keep; vy.hi &= keep; vz.lo &= keep; vz.hi &= keep;
    store_body(i, add64(px, ox), add64(py, oy), pz, add64(vx, ovx), add64(vy, ovy), vz, mass);
}

/* Center of mass and momentum to zero, exactly: sum m q over the 64-bit
 * Q32.32 values in 128 bits, divide by the total mass (rounded) and subtract
 * from every body. What is left of the total momentum is the rounding,
 * |P| < M / 2 * 2^-32 per axis (~1e-7 mass u / step), and the same for the
 * center of mass. */
static void center_exact(void)
{
    /* sum m q = hi * 2^32 + lo, from q's signed high and unsigned low words:
     * no 128-bit type (the A9's GCC has none). total < 2^17, |hi| < 2^48. */
    int64_t total = 0;

    for (int j = 0; j < NB; j++)
        total += mass_of((uint32_t)BODY(B_MASS, j));
    for (int f = 0; f < 6; f++) {
        int64_t hi = 0;
        uint64_t lo = 0;

        for (int j = 0; j < NB; j++) {
            int64_t m = mass_of((uint32_t)BODY(B_MASS, j));
            hi += (int64_t)BODY(2 * f + 1, j) * m;
            lo += (uint64_t)(uint32_t)BODY(2 * f, j) * (uint64_t)m;
        }
        hi += (int64_t)(lo >> 32);
        lo &= 0xFFFFFFFFu;

        /* |sum| + total / 2, divided by total, with the sign of sum: what
         * (sum +- total / 2) / total is in C (truncating toward zero). */
        int neg = hi < 0;
        uint64_t ahi = (uint64_t)hi, alo = lo;
        if (neg) { /* -(hi * 2^32 + lo) */
            ahi = ~ahi;
            alo = (~alo + 1u) & 0xFFFFFFFFu;
            ahi += alo == 0;
        }
        alo += (uint64_t)(total / 2);
        ahi += alo >> 32;
        alo &= 0xFFFFFFFFu;
        uint64_t qhi = ahi / (uint64_t)total, r = ahi % (uint64_t)total;
        uint64_t qlo = ((r << 32) | alo) / (uint64_t)total;
        int64_t mean = (int64_t)((qhi << 32) + qlo);
        if (neg)
            mean = -mean;

        for (int j = 0; j < NB; j++) {
            int64_t q = (int64_t)(((uint64_t)(uint32_t)BODY(2 * f + 1, j) << 32) | (uint32_t)BODY(2 * f, j));
            q -= mean;
            BODY(2 * f, j) = (int)(uint32_t)q;
            BODY(2 * f + 1, j) = (int)(uint32_t)((uint64_t)q >> 32);
        }
    }
}

#endif /* !__riscv */

/* ---- Camera, sprites and trails ------------------------------------------ */

/* Each lane: its body's sprite, its trail (a point every TRAIL_EVERY
 * frames) and the trail's dots. Point p = -1 is the body itself, so one
 * projection serves all. */
INLINE void sprites_and_trail(void)
{
    int frame = AT(W_ARGS + 3) & 0xFFFFFF;
    int head = (frame >> TRAIL_EVLOG) & (TRAIL_LEN - 1);

    if ((frame & (TRAIL_EVERY - 1)) == 0) {
        int tx = BODY(B_XH, LANE()) >> TSHIFT, ty = BODY(B_YH, LANE()) >> TSHIFT, tz = BODY(B_ZH, LANE()) >> TSHIFT;
        int in = m_eq(((tx + 1024) | (ty + 1024)) >> 11 | (tz + 512) >> 10, 0);

        AT(W_TRAIL + LANE() * TRAIL_LEN + head) = select_mask(in, (tx & 2047) | ((ty & 2047) << 11) | (tz << 22),
                                                              TRAIL_NONE);
    }

#pragma GCC unroll 1
    for (int p = -1; p < TRAIL_LEN; p++) {
        int width = AT(W_ARGS + 1), height = AT(W_ARGS + 2);
        int rx, ry, rz, far, t = 0;

        if (p < 0) {
            /* Bodies beyond 2^15 render units (32 scene radii) are not drawn. */
            rx = BODY(B_XH, LANE()) >> RSHIFT;
            ry = BODY(B_YH, LANE()) >> RSHIFT;
            rz = BODY(B_ZH, LANE()) >> RSHIFT;
            far = m_ne(((rx + 32768) | (ry + 32768) | (rz + 32768)) >> 16, 0);
        } else {
            t = AT(W_TRAIL + LANE() * TRAIL_LEN + p);
            rx = ((t << 21) >> 21) << (TSHIFT - RSHIFT);
            ry = ((t << 10) >> 21) << (TSHIFT - RSHIFT);
            rz = (t >> 22) << (TSHIFT - RSHIFT);
            far = m_eq(t, TRAIL_NONE);
        }

        /* Yaw about z (a turn per 1024 frames), then the camera's elevation. */
        int cy = cosine_q14(frame), sy = sine_q14(frame);
        int x1 = mulq14(rx, cy) - mulq14(ry, sy);
        int y1 = mulq14(rx, sy) + mulq14(ry, cy);
        int up = mulq14(y1, sine_q14(PITCH)) + mulq14(rz, cosine_q14(PITCH));
        int depth = CAM_DIST + mulq14(y1, cosine_q14(PITCH)) - mulq14(rz, sine_q14(PITCH));
        int k = (int)udiv64(0, (uint32_t)FOCAL << 16, (uint32_t)max_int(depth, ZNEAR)) & ~m_lt(depth, ZNEAR) & ~far;
        int sx = width * 8 + ((x1 * k) >> 12);       /* Q4 pixels */
        int sy4 = height * 8 - ((up * k) >> 12);

        if (p < 0) {
            /* Core radius from the body's size and the scale; the halo is
             * 3.5 cores plus 4 pixels (Q4), 0 when hidden. Nearer bodies are
             * brighter. */
            int rc = max_int((radius_of((uint32_t)BODY(B_MASS, LANE())) * k) >> 12, 20);
            int rh = min_int(rc * 4 - (rc >> 1) + 64, HALO_MAX) & m_ne(k, 0);
            uint32_t bright = (uint32_t)min_int((k >> 3) + 110, 256);
            uint32_t col = (uint32_t)BODY(B_COL, LANE());
            int shown = m_ne(rh, 0);

            SPR(S_X, LANE()) = sx;
            SPR(S_Y, LANE()) = sy4;
            SPR(S_BANDS, LANE()) = select_mask(shown, (((sy4 - rh) >> 7) & 0xFFFF) | (((sy4 + rh) >> 7) << 16), 0x7FFF);
            SPR(S_TILES, LANE()) = (((sx - rh) >> 9) & 0xFFFF) | (((sx + rh) >> 9) << 16);
            SPR(S_RH2, LANE()) = rh * rh | (rh << 20) | (int)((uint32_t)m_lt(99, mass_of((uint32_t)BODY(B_MASS, LANE()))) << 31);
            SPR(S_INV, LANE()) = (int)udiv64(0, 1u << 31, (uint32_t)(rh * rh) | 1u);
            SPR(S_COL, LANE()) = (int)(((((col >> 16) & 255u) * bright >> 8) << 16) |
                                       ((((col >> 8) & 255u) * bright >> 8) << 8) | (((col & 255u) * bright) >> 8));
        } else {
            /* A dot: row << 20 | x << 9 | body << 4 | age; DOT_NONE when off
             * screen, unset, or the newest point (under the body). */
            int age = (head - p) & (TRAIL_LEN - 1);
            int px = sx >> 4, py = sy4 >> 4;
            int ok = m_ne(k, 0) & m_ne(age, 0) & m_ltu((uint32_t)px, (uint32_t)width) &
                     m_ltu((uint32_t)py, (uint32_t)height);

            AT(W_DOTS + LANE() * TRAIL_LEN + p) =
                select_mask(ok, (py << 20) | (px << 9) | (LANE() << 4) | age, DOT_NONE);
        }
    }
}

/* One stage of the bitonic sort of the ND dots (ascending, unsigned): the
 * pairs (a, a ^ j) of the stage are split among the lanes. */
INLINE void sort_stage(int k, int j)
{
#pragma GCC unroll 1
    for (int n = LANE(); n < ND / 2; n += NB) {
        int a = ((n & ~(j - 1)) << 1) | (n & (j - 1));
        int b = a | j;
        uint32_t va = (uint32_t)AT(W_DOTS + a), vb = (uint32_t)AT(W_DOTS + b);
        int up = m_eq(a & k, 0);
        int swap = m_ltu(vb, va) ^ ~up;      /* ascending where up */
        uint32_t lo = (uint32_t)select_mask(swap, (int)vb, (int)va);
        uint32_t hi = va ^ vb ^ lo;
        AT(W_DOTS + a) = (int)lo;
        AT(W_DOTS + b) = (int)hi;
    }
}

/* ---- HUD ----------------------------------------------------------------- */

/* Glyph indices: digits 0..9, letters A..Z 10..35, then punctuation. */
#define GL_SP   36
#define GL_DOT  37
#define GL_MIN  38
#define GL_PLUS 39
#define GL_COL  40
#define GL_SL   41
#define GL_EQ   42
#define GL_LP   43
#define GL_RP   44
#define GL_X    45      /* multiplication cross */
#define GL_CAR  46      /* ^ */

#define G_(ch) ((ch) >= '0' && (ch) <= '9' ? (ch) - '0' :            \
                (ch) >= 'A' && (ch) <= 'Z' ? (ch) - 'A' + 10 :        \
                (ch) == '.' ? GL_DOT : (ch) == '-' ? GL_MIN :          \
                (ch) == '+' ? GL_PLUS : (ch) == ':' ? GL_COL :         \
                (ch) == '/' ? GL_SL : (ch) == '=' ? GL_EQ :            \
                (ch) == '(' ? GL_LP : (ch) == ')' ? GL_RP :            \
                (ch) == '*' ? GL_X : (ch) == '^' ? GL_CAR : GL_SP)
#define PACK4(a, b, c, d) ((G_(a)) | (G_(b) << 8) | (G_(c) << 16) | (G_(d) << 24))

/* 5x7 glyphs: rows 0..3 in the first word (5 bits each, bit 4 = left),
 * rows 4..6 in the second. */

INLINE void init_font(void)
{
#define FONT_GLYPH(n, r0, r1, r2, r3, r4, r5, r6)                                        \
    do {                                                                                  \
        store_uniform(W_FONT + 2 * (n), (r0) | ((r1) << 5) | ((r2) << 10) | ((r3) << 15)); \
        store_uniform(W_FONT + 2 * (n) + 1, (r4) | ((r5) << 5) | ((r6) << 10));          \
    } while (0)
    FONT_GLYPH(0, 14, 17, 19, 21, 25, 17, 14);
    FONT_GLYPH(1, 4, 12, 4, 4, 4, 4, 14);
    FONT_GLYPH(2, 14, 17, 1, 2, 4, 8, 31);
    FONT_GLYPH(3, 31, 2, 4, 2, 1, 17, 14);
    FONT_GLYPH(4, 2, 6, 10, 18, 31, 2, 2);
    FONT_GLYPH(5, 31, 16, 30, 1, 1, 17, 14);
    FONT_GLYPH(6, 6, 8, 16, 30, 17, 17, 14);
    FONT_GLYPH(7, 31, 1, 2, 4, 8, 8, 8);
    FONT_GLYPH(8, 14, 17, 17, 14, 17, 17, 14);
    FONT_GLYPH(9, 14, 17, 17, 15, 1, 2, 12);
    FONT_GLYPH(10, 14, 17, 17, 31, 17, 17, 17);  /* A */
    FONT_GLYPH(11, 30, 17, 17, 30, 17, 17, 30);
    FONT_GLYPH(12, 14, 17, 16, 16, 16, 17, 14);
    FONT_GLYPH(13, 28, 18, 17, 17, 17, 18, 28);
    FONT_GLYPH(14, 31, 16, 16, 30, 16, 16, 31);
    FONT_GLYPH(15, 31, 16, 16, 30, 16, 16, 16);
    FONT_GLYPH(16, 14, 17, 16, 23, 17, 17, 15);
    FONT_GLYPH(17, 17, 17, 17, 31, 17, 17, 17);
    FONT_GLYPH(18, 14, 4, 4, 4, 4, 4, 14);
    FONT_GLYPH(19, 7, 2, 2, 2, 2, 18, 12);
    FONT_GLYPH(20, 17, 18, 20, 24, 20, 18, 17);
    FONT_GLYPH(21, 16, 16, 16, 16, 16, 16, 31);
    FONT_GLYPH(22, 17, 27, 21, 21, 17, 17, 17);
    FONT_GLYPH(23, 17, 17, 25, 21, 19, 17, 17);
    FONT_GLYPH(24, 14, 17, 17, 17, 17, 17, 14);
    FONT_GLYPH(25, 30, 17, 17, 30, 16, 16, 16);
    FONT_GLYPH(26, 14, 17, 17, 17, 21, 18, 13);
    FONT_GLYPH(27, 30, 17, 17, 30, 20, 18, 17);
    FONT_GLYPH(28, 15, 16, 16, 14, 1, 1, 30);
    FONT_GLYPH(29, 31, 4, 4, 4, 4, 4, 4);
    FONT_GLYPH(30, 17, 17, 17, 17, 17, 17, 14);
    FONT_GLYPH(31, 17, 17, 17, 17, 17, 10, 4);
    FONT_GLYPH(32, 17, 17, 17, 21, 21, 21, 10);
    FONT_GLYPH(33, 17, 17, 10, 4, 10, 17, 17);
    FONT_GLYPH(34, 17, 17, 10, 4, 4, 4, 4);
    FONT_GLYPH(35, 31, 1, 2, 4, 8, 16, 31);      /* Z */
    FONT_GLYPH(GL_SP, 0, 0, 0, 0, 0, 0, 0);
    FONT_GLYPH(GL_DOT, 0, 0, 0, 0, 0, 12, 12);
    FONT_GLYPH(GL_MIN, 0, 0, 0, 31, 0, 0, 0);
    FONT_GLYPH(GL_PLUS, 0, 4, 4, 31, 4, 4, 0);
    FONT_GLYPH(GL_COL, 0, 12, 12, 0, 12, 12, 0);
    FONT_GLYPH(GL_SL, 1, 1, 2, 4, 8, 16, 16);
    FONT_GLYPH(GL_EQ, 0, 0, 31, 0, 31, 0, 0);
    FONT_GLYPH(GL_LP, 2, 4, 8, 8, 8, 4, 2);
    FONT_GLYPH(GL_RP, 8, 4, 2, 2, 2, 4, 8);
    FONT_GLYPH(GL_X, 0, 17, 10, 4, 10, 17, 0);
    FONT_GLYPH(GL_CAR, 4, 10, 17, 0, 0, 0, 0);
}

#define TEXT_WORD(line, k) (W_TEXT + (((line) * HUD_COLS + (k)) >> 2))

/* The HUD's text (the init writes it; frames rewrite line 2's numbers).
 * 52 characters per line, 4 glyph indices per word. */
#define TEXT_LINE0 "N-BODY SIMULATION RUNNING ON THE GPGPU              "
#define TEXT_LINE1 "NEWTON GMM/R^2  LEAPFROG KDK  INT64 FIXED POINT     "
#define TEXT_LINE2 "STEP 000000000  DE/E0 +000000.000 PPM  SCN 0  DT/F 4"
#define HUD_STEP  5     /* line 2 fields: 9 digits */
#define HUD_PPM   23    /* 6 digits, '.', 3 digits */
#define HUD_SCN   43
#define HUD_SUB   51

INLINE void init_text(void)
{
    for (int k = 0; k < HUD_COLS; k++)
        for (int l = 0; l < HUD_LINES; l++) {
            const char *t = l == 0 ? TEXT_LINE0 : l == 1 ? TEXT_LINE1 : TEXT_LINE2;
            int w = TEXT_WORD(l, k), sh = (k & 3) * 8;

            store_uniform(w, (AT(w) & ~(0xFF << sh)) | (G_(t[k]) << sh));
        }
}

/* Line 2's numbers, written right to left as one stream of glyphs (one
 * division by 10 and one store in the code): the drift's 9 digits (3 after
 * the template's '.', then 6, with its leading zeros blank and its sign in
 * front, column HUD_PPM - 1 when all 6 count), then the step count's 9, the
 * scenario and the steps per frame. */
INLINE void hud_update(int scen)
{
    int ppb = AT(G_PPB);
    uint32_t n = minu((uint32_t)abs_int(ppb), 999999999u);
    int sign = ppb < 0 ? GL_MIN : GL_PLUS;

#pragma GCC unroll 1
    for (int d = 0; d < 22; d++) {
        int k, g;

        if (d == 10)
            n = (uint32_t)AT(G_STEPS);
        uint32_t q = udiv_uniform(n, 10u);
        g = (int)(n - q * 10u);
        if (d < 3) {
            k = HUD_PPM + 9 - d;                 /* thousandths */
        } else if (d < 10) {
            k = HUD_PPM + 8 - d;                 /* whole ppm, then the sign slot */
            if (d > 3 && n == 0) {
                g = sign;
                sign = GL_SP;
            }
        } else if (d < 19) {
            k = HUD_STEP + 18 - d;
        } else if (d == 19) {
            k = HUD_SCN;
            g = scen & 7;
        } else if (d == 20) {
            k = HUD_SUB;
            g = min_int(AT(G_SUB), 9);
        } else {
            break;
        }
        int w = TEXT_WORD(2, k), sh = (k & 3) * 8;
        store_uniform(w, (AT(w) & ~(0xFF << sh)) | (g << sh));
        n = q;
    }
}

/* ---- Drawing ------------------------------------------------------------- */

/* Packed half-unit color: R in bits 22..31 (10), G 11..21, B 0..10. */
#define PK(r, g, b) (((uint32_t)(r) << 22) + ((uint32_t)(g) << 11) + (uint32_t)(b))

INLINE uint32_t resolve(uint32_t p)
{
    int r = min255((int)(p >> 22) << 1);
    int g = min255((int)((p >> 11) & 2047u) << 1);
    int b = min255((int)(p & 2047u) << 1);

    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}


/* Per band, uniform: the dots that reach its rows (y0 - 1 .. y0 + 8, the dot
 * kernel is 3 x 3) are DOTS[G_DP .. G_DP + G_DN), G_DN <= 32 (sorted by row,
 * so the range only moves down; a crowded band drops its last dots), and the
 * band's sky color. */
#define G_DP      (W_G + 12)
#define G_DN      (W_G + 13)
#define G_BG      (W_G + 14)    /* packed, half units */

INLINE void band_setup(int band)
{
    int y0 = band * TILE_H;
    int dp = band == 0 ? 0 : AT(G_DP);
    uint32_t lo = (uint32_t)max_int(y0 - 1, 0) << 20, hi = (uint32_t)(y0 + TILE_H + 1) << 20;

#pragma GCC unroll 1
    while (dp < ND && (uint32_t)AT(W_DOTS + dp) < lo)
        dp++;
    int de = dp;
#pragma GCC unroll 1
    while (de < ND && de < dp + 32 && (uint32_t)AT(W_DOTS + de) < hi)
        de++;
    store_uniform(G_DP, dp);
    store_uniform(G_DN, de - dp);

    /* Sky from (16, 18, 34) at the top to (32, 22, 58) at the bottom (dark,
     * but above the 16 where limited-range HDMI sinks cut to black), in half
     * units; x / 89 as x * 737 >> 16 (GCC divides by constants with MULHU). */
    uint32_t ub = (uint32_t)band * 737u;
    uint32_t bg = PK(8u + ((ub * 8u) >> 16), 9u + ((ub * 2u) >> 16), 17u + ((ub * 12u) >> 16));

    store_uniform(G_BG, (int)bg);
}

/* What paint does with tile column t of the band (this lane's), from its
 * content now and the column's DRAWN bits (bands painted last frame; all
 * of them on the first frame), which it updates where `keep` is ~0. */
INLINE int tile_action(int band, int t, int content, int keep)
{
    int y0 = band * TILE_H;
    int hud = (int)(lts(y0, HUD_Y + HUD_H) & lts(HUD_Y, y0 + TILE_H) & lts(t * TILE_W, HUD_X + HUD_W) &
                    lts(HUD_X, t * TILE_W + TILE_W));
    int paint = m_ne(content, 0) | -hud;
    int w = W_DRAWN + 3 * t + (band >> 5);
    uint32_t bits = (uint32_t)AT(w), bit = 1u << (band & 31);
    int was = m_ne((int)(bits & bit), 0) | -(int)equ((uint32_t)AT(W_ARGS + 3) & 0xFFFFFFu, 0);

    store_if(keep, w, (int)((bits & ~bit) | (bit & (uint32_t)paint)));
    return select_mask(paint, ACT_PAINT | (hud << 2), was & ACT_CLEAR);
}

/* Lane l lists what reaches its tile columns l and l + 32: bodies (bit j)
 * and dots (bit k of DOTS[G_DP + k]), and what paint does with the tile. */
INLINE void tile_lists(int band)
{
#pragma GCC unroll 1
    for (int pass = 0; pass < 2; pass++) {
        int t = LANE() + 32 * pass;
        uint32_t bm = 0, dm = 0;

        /* Bodies whose halo reaches the band and the tile column. */
#pragma GCC unroll 1
        for (int j = 0; j < NB; j++) {
            int bands = SPR(S_BANDS, j), cols = SPR(S_TILES, j);

            bm |= (uint32_t)(~m_lt(band, (bands << 16) >> 16) & ~m_lt(bands >> 16, band) &
                             ~m_lt(t, (cols << 16) >> 16) & ~m_lt(cols >> 16, t)) & (1u << j);
        }
        /* Dots of the band's range whose 3 pixels reach the column. */
        int dn = AT(G_DN);
#pragma GCC unroll 1
        for (int k = 0; k < dn; k++) {
            int x = (AT(W_DOTS + AT(G_DP) + k) >> 9) & 2047;

            dm |= (uint32_t)(~m_lt(t, (x - 1) >> 5) & ~m_lt((x + 1) >> 5, t)) & (1u << k);
        }

        int keep = pass ? m_lt(t, AT(W_ARGS + 1) >> 5) : -1;
        store_if(keep, W_TILE + T_BODY + t, (int)bm);
        store_if(keep, W_TILE + T_DOT + t, (int)dm);
        store_if(keep, W_TILE + T_ACT + t, tile_action(band, t, (int)(bm | dm), keep));
    }
}

/* A lane paints its column of a tile, 8 rows, in two halves of 4 pixels
 * kept in registers (p0..p3). The row loops work on p0 and rotate, so their
 * code is not repeated (IMEM holds 2048 instructions); after 4 rotations
 * every pixel is back in place. */
#define ROTATE()                                                                  \
    do {                                                                          \
        uint32_t t_ = p0;                                                         \
        p0 = p1; p1 = p2; p2 = p3; p3 = t_;                                       \
    } while (0)

INLINE volatile uint32_t *fb_pixel(uint32_t addr)
{
#ifdef __riscv
    return (volatile uint32_t *)(uintptr_t)addr;
#else
    extern uint32_t *nb_fb;
    return (volatile uint32_t *)(nb_fb + ((addr - (uint32_t)AT(W_ARGS)) >> 2));
#endif
}

/* A tile's star, if it has one: x | row << 5 | level << 8, else -1. Three
 * tiles in 8, a fixed pattern on the sky. */
INLINE int tile_star(int t, int band)
{
    uint32_t h = hash32((uint32_t)t * 0x9E3779B1u + (uint32_t)band * 0x85EBCA77u + 7u);

    return (h >> 29) < 3u ? (int)(h & 0x3FFFu) : -1;
}

/* The band's tiles, left to right, as tile_lists decided: a tile is stored
 * when it has content (bodies, dots, HUD), or had content last frame (it is
 * cleared to sky), or on the first frame; a tile that was sky and is sky is
 * left as it is, since the display shows this one framebuffer. */
INLINE void paint_band(int band)
{
    /* Only band, t and half stay live through the loops; the rest is
     * derived where it is used, so the inner loops do not spill. */
#pragma GCC unroll 1
    for (int t = 0; t < (AT(W_ARGS + 1) >> 5); t++) {
        /* ACT_CLEAR tiles have empty lists: they are painted sky. */
        if (AT(W_TILE + T_ACT + t) == ACT_SKIP)
            continue;

#pragma GCC unroll 1
        for (int half = 0; half < 2; half++) {
            uint32_t p0 = (uint32_t)AT(G_BG), p1 = p0, p2 = p0, p3 = p0;

            /* Bodies: a halo (1 - d^2/R^2)^2 in the body's color and a core
             * of a quarter the radius in white, d from the pixel center. */
            uint32_t bm = (uint32_t)AT(W_TILE + T_BODY + t);
#pragma GCC unroll 1
            while (bm) {
                int j = low_bit(bm);
                int dy = (band * TILE_H + 4 * half) * 16 + 8 - SPR(S_Y, j);
                int dxq = clamp_int((t * TILE_W + LANE()) * 16 + 8 - SPR(S_X, j), -2047, 2047);
                uint32_t rw = (uint32_t)SPR(S_RH2, j);
                uint32_t inv = (uint32_t)SPR(S_INV, j), col = (uint32_t)SPR(S_COL, j);

                bm &= bm - 1u;
#pragma GCC unroll 1
                for (int r = 0; r < 4; r++) {
                    uint32_t rh2 = rw & 0xFFFFFu;
                    uint32_t d2 = (uint32_t)(dxq * dxq) + (uint32_t)(dy * dy);
                    uint32_t th = ((rh2 - minu(d2, rh2)) * inv) >> 19;
                    uint32_t tc = (((rh2 >> 4) - minu(d2, rh2 >> 4)) * (inv << 4)) >> 19;
                    uint32_t ih = (th * th) >> 12;
                    uint32_t w = (((tc * tc) >> 12) * 255u) >> 13;

                    /* Stars get diffraction spikes: a cross 1.5 pixels wide,
                     * (1 - d/R)^2 along it. */
                    if (rw >> 31) {
                        int rh = (int)((rw >> 20) & 1023u);
                        uint32_t ax = (uint32_t)abs_int(dxq), ay = (uint32_t)abs_int(dy);
                        uint32_t sx = (uint32_t)max0(rh - (int)ax) & (uint32_t)m_ltu(ay, 12u);
                        uint32_t sy = (uint32_t)max0(rh - (int)ay) & (uint32_t)m_ltu(ax, 12u);
                        w += (((sx * sx + sy * sy) * inv) >> 19) * 200u >> 12;
                    }

                    p0 += PK((((col >> 16) * ih) >> 13) + w, ((((col >> 8) & 255u) * ih) >> 13) + w,
                             (((col & 255u) * ih) >> 13) + w);
                    dy += 16;
                    ROTATE();
                }
            }

            /* Trail dots: weight 2 at the dot's pixel and 1 beside it, times
             * 2 on its row and 1 above and below; fading with age. */
            uint32_t dm = (uint32_t)AT(W_TILE + T_DOT + t);
#pragma GCC unroll 1
            while (dm) {
                int k = low_bit(dm);
                int key = AT(W_DOTS + AT(G_DP) + k);
                int dxp = ((key >> 9) & 2047) - (t * TILE_W + LANE());
                int dy = band * TILE_H + 4 * half - ((key >> 20) & 1023);
                uint32_t col = (uint32_t)SPR(S_COL, (key >> 4) & 31);
                uint32_t fade = (uint32_t)(TRAIL_LEN - (key & 15));
                uint32_t wx = (uint32_t)(m_eq(dxp, 0) & 2) | (uint32_t)(m_ltu((uint32_t)(dxp + 1), 3u) & 1);
                uint32_t dc = wx * PK(((col >> 16) * fade * 3u) >> 8, ((((col >> 8) & 255u) * fade * 3u) >> 8),
                                      ((col & 255u) * fade * 3u) >> 8);

                dm &= dm - 1u;
#pragma GCC unroll 1
                for (int r = 0; r < 4; r++) {
                    if (dy >= -1 && dy <= 1)
                        p0 += dc << (dy == 0);
                    dy++;
                    ROTATE();
                }
            }

            /* HUD text: 5x7 glyphs at 2x, a color per line. */
            if (AT(W_TILE + T_ACT + t) & ACT_HUD) {
                int col = t * TILE_W + LANE() - HUD_X;
                int hon = (int)ltu((uint32_t)col, (uint32_t)HUD_W);
                int hch = min_int(((col & ~(col >> 31)) * 5462) >> 16, HUD_COLS - 1); /* col / 12 */
                int hgx = (col - hch * CHAR_W) >> 1;

                hon &= (int)lts(hgx, 5);
                hgx = min_int(hgx, 4);
#pragma GCC unroll 1
                for (int r = 0; r < 4; r++) {
                    int yy = band * TILE_H + 4 * half + r - HUD_Y;

                    if (yy >= 0 && yy < HUD_H) {
                        int line = yy >= 2 * LINE_H ? 2 : yy >= LINE_H ? 1 : 0;
                        int gy = (yy - line * LINE_H) >> 1;

                        if (gy < 7) {
                            int ci = line * HUD_COLS + hch;
                            int g = (AT(W_TEXT + (ci >> 2)) >> ((ci & 3) * 8)) & 0xFF;
                            int fw = AT(W_FONT + 2 * g + (gy >> 2));
                            int bit = (fw >> ((gy & 3) * 5 + 4 - hgx)) & hon;
                            uint32_t tc = line == 0 ? PK(118, 122, 127) : line == 1 ? PK(60, 100, 127) : PK(127, 105, 60);

                            p0 = (uint32_t)select_mask(-bit, (int)tc, (int)p0);
                        }
                    }
                    ROTATE();
                }
            }

            /* Four stores, one burst of 32 words each; the tile's star on its row. */
            int star = tile_star(t, band);
            int srow = star < 0 ? -1 : (star >> 5) & 7;
            uint32_t stride = 4u * (uint32_t)AT(W_ARGS + 1);
            uint32_t addr = (uint32_t)AT(W_ARGS) + (uint32_t)(band * TILE_H + 4 * half) * stride +
                            4u * (uint32_t)(t * TILE_W + LANE());
#pragma GCC unroll 1
            for (int r = 0; r < 4; r++) {
                if (4 * half + r == srow) {
                    uint32_t lv = 24u + (((uint32_t)star >> 8) & 63u);
                    p0 += PK(lv, lv, lv + 8u) & (uint32_t)m_eq(star & 31, LANE());
                }
                *fb_pixel(addr) = resolve(p0);
                addr += stride;
                ROTATE();
            }
        }
    }
}

/* ---- The kernels ----------------------------------------------------------
 * PHASE(x) runs x in every lane: on the GPU the lanes run it together;
 * natively, one lane after the other, which is the same because a phase
 * never reads what another lane writes in that phase. ONCE(x) is uniform
 * work that updates a global from its old value: every GPU lane does it at
 * once, the native build once. */
#ifdef __riscv
#define PHASE(x) x
#define ONCE(x) x
#else
#define PHASE(x) for (nb_lane = 0; nb_lane < NB; nb_lane++) { x; }
#define ONCE(x) do { nb_lane = 0; x; } while (0)
#endif

#ifndef __riscv
/* The init: the scenario of args[3] >> 24, the font, the HUD's fixed
 * text and the tables; resets the frame number to 0. */
INLINE void run_init(void)
{
    PHASE(store_uniform(G_SUB, DEFAULT_SUBSTEPS));
    PHASE(store_uniform(G_STEPS, 0));
    PHASE(init_body((int)((uint32_t)AT(W_ARGS + 3) >> 24)));
    center_exact();
#pragma GCC unroll 1
    for (int p = 0; p < TRAIL_LEN; p++)
        PHASE(AT(W_TRAIL + LANE() * TRAIL_LEN + p) = TRAIL_NONE);
    PHASE(init_font());
    PHASE(init_text());
    /* The de Bruijn table of low_bit: entry (2^k * 0x077CB531) >> 27 is k. */
    PHASE(AT(W_CTZ + (int)(((1u << LANE()) * 0x077CB531u) >> 27)) = LANE());
    PHASE(store_uniform(W_MAGIC, NB_MAGIC));
    ONCE(store_uniform(W_ARGS + 3, (int)((uint32_t)AT(W_ARGS + 3) & 0xFF000000u)));
}
#endif

/* nbody-3d: one frame. */
INLINE void run_frame(void)
{
    /* Leapfrog, kick-drift-kick, with consecutive half kicks merged:
     * K(1/2) D K(1) D ... K(1) D K(1/2). The first evaluation recomputes the
     * acceleration the previous frame ended with (same positions, same
     * integers), so frames join into one continuous integration. */
    int sub = clamp_int(AT(G_SUB), 1, 15);
#pragma GCC unroll 1
    for (int s = 0; s <= sub; s++) {
        if (s > 0)
            PHASE(drift());
        PHASE(eval_kick(s == 0 || s == sub ? 1 : 2, s == sub));
    }
    ONCE(store_uniform(G_STEPS, AT(G_STEPS) + sub));
    PHASE(energy_sum((AT(W_ARGS + 3) & 0xFFFFFF) == 0));
    PHASE(hud_update((int)((uint32_t)AT(W_ARGS + 3) >> 24)));

    /* Sprites, trails, dots sorted by row, band lists, then the picture. */
    PHASE(sprites_and_trail());
#pragma GCC unroll 1
    for (int k = 2; k <= ND; k <<= 1) {
#pragma GCC unroll 1
        for (int j = k >> 1; j > 0; j >>= 1)
            PHASE(sort_stage(k, j));
    }
#pragma GCC unroll 1
    for (int band = 0; band < (AT(W_ARGS + 2) >> 3); band++) {
        PHASE(band_setup(band));
        PHASE(tile_lists(band));
        PHASE(paint_band(band));
    }
    ONCE(store_uniform(W_ARGS + 3, AT(W_ARGS + 3) + 1));
}

#endif /* NBODY_RENDER_H */

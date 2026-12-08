/*
 * nbody-render: the host program. Builds the scenario natively (the same
 * code as the GPU's, nbody-render.h), uploads the word map, then launches
 * one frame after another into framebuffer 0, which the display shows (the
 * renderer only stores the tiles that change, so it draws into one buffer).
 *
 *   gpgpu_main([scenario [frames [substeps [check]]]])
 *
 *   scenario  0 binary star with 30 planets (default), 1 star cluster,
 *             2 star with 31 planets, 3 two disk galaxies colliding
 *   frames    default 0: until a key arrives on the console; keys 0..3
 *             switch the scenario, any other key ends it
 *   substeps  leapfrog steps per frame, 1..15 (default 6)
 *   check     after the frames, run them again here and compare the word
 *             map and the picture with the GPU's (slow on the board: for
 *             the simulator)
 */
#include <stdlib.h>
#include <string.h>

#include "gpgpu.h"
#include "nbody-render_kernels.h"
#include "nbody-render.h"

#define WIDTH  1280
#define HEIGHT 720

int nb_dmem[NB_WORDS]; /* the native code's word map (nbody-render.h) */
int nb_lane;
uint32_t *nb_fb;

static unsigned int gpu_fb[WIDTH * HEIGHT];
static int gpu_mem[NB_WORDS];

static void build(int scenario, int substeps)
{
    memset(nb_dmem, 0, sizeof nb_dmem);
    AT(W_ARGS + 1) = WIDTH;
    AT(W_ARGS + 2) = HEIGHT;
    AT(W_ARGS + 3) = scenario << 24;
    run_init();
    AT(G_SUB) = substeps;
}

/* The frames run natively from the same image, against the GPU's. */
static int check(int scenario, int substeps, unsigned int frames)
{
    unsigned int wrong_words = 0, wrong_pixels = 0;

    GPGPU_CHECK(gpgpu_memcpy_from_symbol(gpu_mem, nbody_render_sym_nb_mem, sizeof gpu_mem, 0));
    GPGPU_CHECK(gpgpu_memcpy(gpu_fb, gpgpu_framebuffer(0), sizeof gpu_fb, GPGPU_DEVICE_TO_HOST));
    nb_fb = calloc(WIDTH * HEIGHT, sizeof *nb_fb);
    if (!nb_fb)
        return 1;
    build(scenario, substeps);
    AT(W_ARGS) = gpu_mem[W_ARGS];
    for (unsigned int f = 0; f < frames; f++)
        run_frame();
    for (int w = 0; w < NB_WORDS; w++)
        if (!(w >= W_DUMMY && w < W_DUMMY + NB) && gpu_mem[w] != AT(w) && wrong_words++ < 4)
            gpgpu_printf("  word %d: GPU 0x%08x, here 0x%08x\n", w, (unsigned)gpu_mem[w], (unsigned)AT(w));
    for (int k = 0; k < WIDTH * HEIGHT; k++)
        if (gpu_fb[k] != nb_fb[k] && wrong_pixels++ < 4)
            gpgpu_printf("  pixel (%d, %d): GPU 0x%06x, here 0x%06x\n", k % WIDTH, k / WIDTH, gpu_fb[k],
                         (unsigned)nb_fb[k]);
    free(nb_fb);
    gpgpu_printf("check: %u frames, %u words and %u pixels differ\n", frames, wrong_words, wrong_pixels);
    return wrong_words || wrong_pixels;
}

int gpgpu_main(int argc, char **argv)
{
    int scenario = argc > 1 ? atoi(argv[1]) & 3 : 0;
    unsigned int frames = argc > 2 ? (unsigned int)strtoul(argv[2], NULL, 0) : 0u;
    int substeps = argc > 3 ? atoi(argv[3]) : 6;
    int checking = argc > 4 && strcmp(argv[4], "check") == 0;
    unsigned int frame = 0;

    if (substeps < 1 || substeps > 15) {
        gpgpu_printf("substeps: 1..15\n");
        return 1;
    }
    build(scenario, substeps);
    GPGPU_CHECK(gpgpu_memcpy_to_symbol(nbody_render_sym_nb_mem, nb_dmem, sizeof nb_dmem, 0));
    GPGPU_CHECK(gpgpu_display(0));

    uint32_t start = gpgpu_time_ms();
    for (;;) {
        GPGPU_CHECK(gpgpu_launch(nbody_render_frame, gpgpu_dim3(1), gpgpu_framebuffer(0)));
        GPGPU_CHECK(gpgpu_display(0)); /* waits for the frame */
        frame++;
        if (frames && frame >= frames)
            break;
        int key = frames ? -1 : gpgpu_key();
        if (key >= '0' && key <= '3') {
            scenario = key - '0';
            build(scenario, substeps);
            GPGPU_CHECK(gpgpu_memcpy_to_symbol(nbody_render_sym_nb_mem, nb_dmem, sizeof nb_dmem, 0));
            gpgpu_printf("nbody-render: scenario %d\n", scenario);
        } else if (key >= 0) {
            break;
        }
    }
    uint32_t elapsed = gpgpu_time_ms() - start;
    unsigned int centi = elapsed ? (unsigned int)((frame * 100000ull) / elapsed) : 0u;
    gpgpu_printf("nbody-render: %u frames in %u ms, %u.%02u frames/s\n", frame, (unsigned)elapsed, centi / 100u,
                 centi % 100u);

    int failed = checking ? check(scenario, substeps, frame) : 0;
    gpgpu_printf("%s\n", failed ? "FAIL" : "PASS");
    return failed;
}

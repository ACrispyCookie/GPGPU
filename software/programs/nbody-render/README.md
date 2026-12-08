# nbody-render: Newtonian N-body simulation rendered by the GPGPU on HDMI

The GPGPU integrates 32 bodies (one per lane) with exact Newtonian gravity and
renders every frame itself into framebuffer 0, which the VDMA shows on HDMI.
The laptop renderer of the earlier demo is no longer needed.

This is the nbody-3d HUD demo, written for the old RTL (a 2048-instruction
IMEM, an 8 KiB DMEM, programs loaded through the VM), ported to the runtime:
the physics and the renderer are unchanged, and the native code is bit-exact
with the GPU's (`check` below).

## Physics

    a_i = Σ_j G m_j (r_j − r_i) / (|r_j − r_i|² + ε²)^(3/2)

integrated with the kick-drift-kick leapfrog (velocity Verlet): symplectic and
time reversible, so the energy error oscillates instead of drifting. Plummer
softening ε = 2^15 u (≈ 3 % of the scene radius) keeps close passages finite.

All arithmetic is integer, without a divider and with a multiplier that only
returns the low 32 bits:

| Quantity | Format |
| --- | --- |
| position | 64-bit fixed point Q32.32, length unit u, scene radius 2^20 u |
| velocity | 64-bit fixed point Q32.32, u per step |
| mass | integer 1..4095, G m = m · 2^29 u³/step² |

Per pair, the separation vector and ε share one shift that brings the largest
component below 2^30 (a float-like normalization, so every pair keeps ~30
significant bits from the closest encounter to the far edge); r² is a 64-bit
sum of 32×32→64 products built from four 16-bit multiplies; then

* `s = ⌊√(M·2^32)⌋` by a bit-by-bit square root (M = top 32 bits of r²),
* `q1 = ⌊2^62 / s⌋` and `Q = ⌊q1·2^30 / M⌋ = 2^92 / (M·s)` by two 64/32
  restoring (shift-and-subtract) divisions — the software division,
* the half kick `m_j d Q · 2^e` by a 64-bit shift, magnitudes before signs so
  the forces of i on j and j on i round the same way.

Everything is branch-free (masks, `slt`/`sltu` through inline asm), so the
lanes never diverge. The total energy (kinetic + softened pairwise potential)
is computed on the last step of every frame and its drift from frame 0 is
shown on the HUD in ppm.

### Accuracy

`reference.py` integrates the kernel's exact initial integers with the same
scheme in IEEE double precision. Scenario 0, 4 steps per frame:

| frame | steps | max \|Δr\| / R (integer vs float64) | dE/E float64 | dE/E integer |
| ---: | ---: | ---: | ---: | ---: |
| 0 | 4 | 6.6e-13 | 0 | 0 |
| 24 | 100 | 2.4e-10 | 3.4e-09 | 1.3e-08 |
| 99 | 400 | 1.8e-09 | 5.2e-11 | 2.7e-08 |
| 299 | 1200 | 5.4e-09 | 5.1e-10 | 2.7e-08 |

The trajectories agree to ~1e-12 of the scene per step. The integer energy
column is the diagnostic's own rounding (~2e-8), not the trajectory: the
binary's leapfrog energy error is below it.

### Initial conditions

The init runs on the host (`nbody-3d_x86 -m`) and its result is exact
integers. The center of mass and the total momentum are removed in 128-bit
arithmetic: what is left is the rounding, ~1e-7 mass·u/step (exactly 0 in
scenario 0).

Scenario 0 is built to stay together for the whole run (tested over 10^5
frames: every planet within 1.01 R, energy within 0.04 ppm). Thirty planets
that attract each other cannot be stable this tightly packed, even at the
smallest integer mass ratio (1/4095): they scatter each other onto the
binary, which ejects them. So the planets are test particles (mass 0) that
feel the exact pull of both stars (the restricted N-body problem), on
circular orbits from 3.75 binary separations (beyond the ~2.4 stability
limit) out to R, each with the circular speed of the actual softened force
including the binary's quadrupole. The `S0_*` macros in `nbody-3d.h` set the
masses and radii.

## Rendering

1280×720, at most one store per pixel per frame:

* a camera orbiting the scene (one turn per 1024 frames, 28° elevation),
  perspective by software division;
* bodies as glowing sprites: white-hot core, halo in the body's color scaled
  by depth, diffraction spikes on stars;
* trails: the last 8 positions of every body (one every 8 frames) in 3D,
  reprojected each frame as fading dots, sorted by row with a lane-parallel
  bitonic sort;
* sky gradient, a fixed star field, and a HUD (5×7 font) with the step count
  and the energy drift.

The screen is drawn in 8-row bands of 32×8 tiles (as `terrain` does): lane t
builds tile column t's lists (bit masks of bodies and dots) and decides the
tile's action; a lane paints its column of a tile in registers and stores one
32-word burst per row. Stores cost ~40 cycles each, so tiles that were sky and
are still sky are not stored again (the display shows this one buffer); tiles
that had content last frame are cleared.

### Performance on the old RTL (40 MHz, 32 lanes, DMEM)

| | ms / frame |
| --- | ---: |
| one force evaluation (32 × 32 pairs) | 2.6 |
| frame, 4 steps (5 evaluations) | 56 |
| frame, 6 steps (default) | 61 (16.3 fps) |
| first frame (full redraw) | 160 |

## On the runtime

* The old DMEM word map is `nb_mem`, 2048 words of GMEM. Each launch of
  `nbody_render_frame` copies it into shared memory (BRAM, as DMEM was, so
  the renderer's many reads stay on chip), runs one frame and copies it back.
* The init (scenario, font, HUD text, tables) runs natively on the host:
  the A9, or the PC with the simulator. Its 128-bit center-of-mass sums are
  written with 64-bit pieces (the A9's GCC has no `__int128`), with the same
  results.
* The kernel is built with `-Os` and a few loop options (the `#pragma` in
  `nbody-render.c`) to fit a lane's 128 bytes of stack; the runtime build
  checks it. The copy into shared memory is an asm loop on scratch
  registers for the same reason.
* It draws into framebuffer 0 only, as before: tiles that were sky and are
  still sky are not stored again, which needs the one buffer on display.

## Files

| File | |
| --- | --- |
| `nbody-render.h` | physics, init, projection, sort, tile lists, painter, HUD |
| `nbody-render.c` | the kernel: copy in, one frame, copy out |
| `host.c` | builds the scenario, uploads it, runs the frames; `check` |
| `reference.py` | float64 reference integrator |

## Running

    gpgpu_main([scenario [frames [substeps [check]]]])

Scenarios: 0 binary star with 30 circumbinary planets (test particles), 1
star cluster, 2 star with 31 planets, 3 two disk galaxies colliding. Frames
0 (the default) runs until a key: 0..3 switch the scenario, any other key
returns. Substeps: leapfrog steps per frame, 1..15 (default 6).

`check` runs the frames again natively afterwards and compares the word map
and the picture with the GPU's; in the simulator:

    ./gpgpu --set 'software.runtime.arguments=["3","40","6","check"]' software programs:nbody-render:sim

On the demo SD card it is "N-body gravity" (tools/sd/apps.txt).

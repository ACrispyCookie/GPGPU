# slides2

The group's presentation of the GPGPU, drawn by the GPU: the `slides`
program with another deck. `slides.yaml` is made from the Google Slides deck
by a converter, with the deck's own fonts, its pictures in `images/` and the
3D board where the deck has an "FPGA model" placeholder. `generate.py` turns
it, its images and its fonts into headers when the program is built.

What differs from `slides`: the kernels are in `slides2.c` and the header the
host and the kernels share is `slides2.h` (the build names both after the
program), and the fonts.

## Run it

In the simulator, writing every frame to a folder as a PPM file:

```bash
mkdir -p /tmp/frames
GPGPU_SIM_FRAMES=/tmp/frames ./gpgpu --set 'software.runtime.arguments=["40"]' software programs:slides2:sim
```

The arguments are `[ms per frame] [loops] [keys]`:

- **ms per frame** `0` (the default) follows the clock. A number advances the
  slides that many milliseconds a frame, and skips the time in which nothing
  moves. Use it in the simulator, which is slower than the board.
- **loops** `0` plays the deck forever. The default is once.
- **keys** `1` waits on every slide for a key on the console (the UART
  terminal) instead of its hold time: space, enter, `n` or the right arrow for
  the next slide, `p`, backspace or the left arrow for the one before, `q` to
  stop. For a talk:

  ```bash
  ./gpgpu --set 'software.runtime.arguments=["0","0","1"]' software programs:slides2:boot
  ```

On the board, build the program to run at boot and load it as in the
manual's getting-started pages:

```bash
./gpgpu --set 'software.runtime.arguments=["0","0"]' software programs:slides2:boot
```

The program prints a line on the console as each slide starts, and the
frames and milliseconds of each slide as it ends. The A9
executable carries the images, so it is a few MB: load it over JTAG rather
than through the UART monitor.

## The deck

```yaml
defaults:                          # optional; these are the defaults
  background: { gradient: ["#0b1026", "#1d1648"] }
  color: "#e8ecff"                 # text and rectangles
  style: body
  transition: { type: fade, duration: 600 }
  enter: { effect: none, duration: 500, delay: 0, from: left, fade: true }
  step_wait: 1200                  # ms between the end of a step and the next
  hold: 3000                       # ms after the last entrance, before the next slide

styles:                            # optional; title, subtitle, heading, body, small and code exist
  quote: { font: fonts/Inter-Regular.ttf, size: 40 }

slides:
  - background: { color: "#101030" }    # or gradient: [top, ..., bottom], or image: file
    transition: cut                     # or fade, or { type: fade, duration: 900 }
    hold: 4000
    elements:
      - text: "Title"
        style: title
        x: center                       # pixels, or center
        y: 80
      - bullets: ["One", "Two", "Three"]
        x: 100
        y: 200
        width: 1000                     # wraps the lines
        one_step_each: true             # each bullet in its own step (or stagger: ms)
        enter: { effect: fly, from: left }
      - image: images/diagram.png
        width: 500                      # and/or height; scaled when the program is built
        x: 700
        y: 200
        step: 1
        enter: zoom
      - rect: { width: 400, height: 200 }
        x: 680
        y: 180
        color: "#ffffff"                # or none, for a border alone
        opacity: 0.1
        border: { color: "#bdc1c6", width: 2, dash: 8 }   # dash: optional, pixels
      - text: ["GPGPU", { text: "32 lanes", style: small, color: "#ffffff" }]   # paragraphs
        x: 680
        y: 180
        width: 400
        height: 200                     # placed in a box of this height
        align: center
        valign: middle                  # top, middle or bottom
      - line: { from: [100, 600], to: [300, 600], width: 2.5, start: none, end: arrow }
        color: "#5f6368"
      - board: { size: 430, yaw: 0, tilt: 26, roll: 0, spin: 30, fly: 1200 }
        x: 340                          # the centre of the PCB
        y: 350
```

Elements are drawn in order, so a later one covers an earlier one.

| Key | Elements | What it does |
| --- | --- | --- |
| `x`, `y` | all | Top-left corner in pixels, or `center` |
| `style` | text, bullets | A style from `styles` |
| `width` | text, bullets | Wrap the lines to this width; with `align` (`left`, `center`, `right`) |
| `line_spacing` | text, bullets | Lines apart, in font heights (1.25) |
| `marker`, `gap`, `stagger`, `one_step_each` | bullets | The bullet character, the pixels between bullets, a delay between them, or a step each |
| `width`, `height`, `frame` | image | The size it is drawn at, and one frame of an animated GIF; without `frame`, the GIF plays |
| `color`, `opacity` | text, bullets, rect | `"#rrggbb"`, and 0 to 1 |
| `height`, `valign` | text | The height of the box the text is in, and where in it (`top`, `middle`, `bottom`) |
| `border` | rect | A border inside the rectangle: `color`, `width` and `dash` (the length of a dash; 0 is solid) |
| `line` | line | `from` and `to` (`[x, y]`), `width`, and `start` and `end`: `none` or `arrow` |
| `board` | board | The 3D board: see below |
| `step` | all | When it comes in: step 0 at the start of the slide, each next step `step_wait` after the previous one ends |
| `enter` | all | `none`, `fade`, `fly` or `zoom`, or a mapping with `effect`, `duration`, `delay`, `from` (`left`, `right`, `top`, `bottom`) and `fade` |

The text is UTF-8: the glyphs it uses go into the program, so Greek works
like English. An image that is missing becomes a placeholder with its name,
and the build says so.

An animated GIF plays from when it comes in, at the times of its frames, and
loops. Every frame goes into the program as it is, 4 bytes a pixel (a frame
that repeats goes in once), so keep animations small. `render_gifs.py` draws
the two of the "1 worker vs 32 workers" slide from `images/cube-full.png`.

A text can be a list of paragraphs, each a string or a mapping with `text`,
`style` and `color`, one under the other. A paragraph with `runs` instead of
`text` changes color inside a line, in one font: each run is a string, in the
paragraph's color, or a mapping with `text` and `color`:

```yaml
      - text: [{ runs: ["out[i] = ", { text: "in[i] + k", color: "#147a6a" }, ";"] }]
        style: code
```

### The board

A `board` element draws the Smart Zynq SL in 3D (`board_model_3d`, and the textures
in `images/`). `x` and `y` are the centre of the PCB, `size` the length of its
long side in pixels. `yaw` turns it about its own up axis, `tilt` then leans
its top towards the viewer (0 edge on, 90 face on), `roll` turns the picture
in the screen; all in degrees. On each slide the board flies from where it
was to its pose there in `fly` milliseconds (`defaults: board: { fly: ... }`),
then turns by `spin` degrees a second.

The textures are the site's model (riscv-gpgpu.github.io), seen straight
down and straight up: `u` is the board's x to the right and `v` its z down,
over `TEXTURE_RECT` of `board_model_3d`.

The fonts are Inter, Space Grotesk and JetBrains Mono, the deck's own, under
the SIL Open Font License (`fonts/OFL.txt`).

## How it works

`generate.py` lays out the text, renders each glyph that the deck uses into
an 8-bit coverage map, and scales the images. It writes the slides, the
elements and their timeline into `slides_deck.h`, and every pixel into
`slides_assets.h`. The host copies the assets into GMEM when it starts.

The GPU cannot read a framebuffer, so the kernels of `slides2.c` draw into a
canvas in GMEM. For every frame, the host works out where each element is:
its position, scale and opacity, with an ease-out curve. It redraws in the
canvas only the rectangles where something changed: the background first,
then every element that overlaps. Then `slides_copy` copies to the hidden
framebuffer whatever changed since that framebuffer was last shown, and the
host shows it. A fade transition mixes a copy of the old canvas with the new
slide (`slides_crossfade`).

Lines and dashed borders are drawn into images by `generate.py`; a solid
border is four rectangles.

The board (`board_model_3d.h`) splits the work like a GPU pipeline. The A9 does the
geometry of a frame: it turns and projects the boxes of the model, keeps the
faces that look at the viewer and orders them back to front (the painter's
algorithm: a depth buffer would double the DDR traffic, and the boxes are
convex and do not cross). It fills each face's pixels in a map, and turns
each row of the map into spans: runs of pixels of one face, with the texel at
both ends exact for the perspective. `slides_board` draws the pixels: a block
takes a row, copies its spans into shared memory, and for 32 pixels at a time
looks up the texture of the span each lane is in and lights it.

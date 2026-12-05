# slides

A presentation that the GPU draws: text, images and rectangles, with
animations and transitions between slides. The deck is `slides.yaml`.
`generate.py` turns it, its images and its fonts into headers when the
program is built.

## Run it

In the simulator, writing every frame to a folder as a PPM file:

```bash
mkdir -p /tmp/frames
GPGPU_SIM_FRAMES=/tmp/frames ./gpgpu --set 'software.runtime.arguments=["40"]' software programs:slides:sim
```

The arguments are `[ms per frame] [loops]`:

- **ms per frame** `0` (the default) follows the clock. A number advances the
  slides that many milliseconds a frame, and skips the time in which nothing
  moves. Use it in the simulator, which is slower than the board.
- **loops** `0` plays the deck forever. The default is once.

On the board, build the program to run at boot and load it as in the
manual's getting-started pages:

```bash
./gpgpu --set 'software.runtime.arguments=["0","0"]' software programs:slides:boot
```

The program prints a line on the console as each slide starts. The A9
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
  quote: { font: fonts/NotoSans-Regular.ttf, size: 40 }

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
        color: "#ffffff"
        opacity: 0.1
```

Elements are drawn in order, so a later one covers an earlier one.

| Key | Elements | What it does |
| --- | --- | --- |
| `x`, `y` | all | Top-left corner in pixels, or `center` |
| `style` | text, bullets | A style from `styles` |
| `width` | text, bullets | Wrap the lines to this width; with `align` (`left`, `center`, `right`) |
| `line_spacing` | text, bullets | Lines apart, in font heights (1.25) |
| `marker`, `gap`, `stagger`, `one_step_each` | bullets | The bullet character, the pixels between bullets, a delay between them, or a step each |
| `width`, `height`, `frame` | image | The size it is drawn at, and the frame of an animated GIF |
| `color`, `opacity` | text, bullets, rect | `"#rrggbb"`, and 0 to 1 |
| `step` | all | When it comes in: step 0 at the start of the slide, each next step `step_wait` after the previous one ends |
| `enter` | all | `none`, `fade`, `fly` or `zoom`, or a mapping with `effect`, `duration`, `delay`, `from` (`left`, `right`, `top`, `bottom`) and `fade` |

The text is UTF-8: the glyphs it uses go into the program, so Greek works
like English. An image that is missing becomes a placeholder with its name,
and the build says so.

The fonts are Noto Sans and Noto Sans Mono, under the SIL Open Font License
(`fonts/OFL.txt`).

## How it works

`generate.py` lays out the text, renders each glyph that the deck uses into
an 8-bit coverage map, and scales the images. It writes the slides, the
elements and their timeline into `slides_deck.h`, and every pixel into
`slides_assets.h`. The host copies the assets into GMEM when it starts.

The GPU cannot read a framebuffer, so the kernels of `slides.c` draw into a
canvas in GMEM. For every frame, the host works out where each element is:
its position, scale and opacity, with an ease-out curve. It redraws in the
canvas only the rectangles where something changed: the background first,
then every element that overlaps. Then `slides_copy` copies to the hidden
framebuffer whatever changed since that framebuffer was last shown, and the
host shows it. A fade transition mixes a copy of the old canvas with the new
slide (`slides_crossfade`).

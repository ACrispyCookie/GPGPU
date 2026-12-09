#!/usr/bin/env python3
"""Draw the two GIFs of the "CPU or GPU" slide: the cube of images/cube-full.png
rendered one tile at a time (the CPU) and 32 tiles at a time (the GPU).

  render_gifs.py

A tile of 20 x 20 pixels stands for one pixel. Both start at the tile in the
top-left corner of the picture and go on in row order; every step
takes a second, so after 8 s the GPU is done and the CPU has drawn 8 tiles. The
tiles of the step are outlined. The two GIFs last as long, so they stay in step
when they loop. Writes images/render-cpu.gif and images/render-gpu.gif.
"""
from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
CROP = (339, 51, 899, 611)      # the cube in the 1280 x 720 frame
SIZE = 320                      # the GIFs are SIZE x SIZE
GRID = 16                       # tiles a side
TILE = SIZE // GRID
LANES = 32
STEPS = 12                      # the steps shown, a second each
STEP_MS = 1000
HOLD_MS = 3000                  # on the last step, before it starts again
EMPTY = (238, 240, 243)
LINE = (255, 255, 255)
MARK = (20, 122, 106)           # the deck's teal
START = 0                       # the top-left tile


def order() -> list[int]:
    return [(START + i) % (GRID * GRID) for i in range(GRID * GRID)]


def frame(picture: Image.Image, step: int, per_step: int) -> Image.Image:
    """The picture after `step` steps, the tiles of that step outlined."""
    tiles, n = order(), GRID * GRID
    done = min(step * per_step, n)
    out = Image.new("RGB", (SIZE, SIZE), EMPTY)
    draw = ImageDraw.Draw(out)
    for t in range(n):
        x, y = t % GRID * TILE, t // GRID * TILE
        draw.rectangle((x, y, x + TILE - 1, y + TILE - 1), outline=LINE)
    for t in tiles[:done]:
        x, y = t % GRID * TILE, t // GRID * TILE
        out.paste(picture.crop((x, y, x + TILE, y + TILE)), (x, y))
    for t in tiles[(step - 1) * per_step:done] if step else []:
        x, y = t % GRID * TILE, t // GRID * TILE
        draw.rectangle((x, y, x + TILE - 1, y + TILE - 1), outline=MARK, width=2)
    return out


def gif(picture: Image.Image, per_step: int, name: str) -> None:
    frames: list[Image.Image] = []
    durations: list[int] = []
    for step in range(STEPS + 1):
        image = frame(picture, step, per_step)
        if frames and image.tobytes() == frames[-1].tobytes():
            durations[-1] += STEP_MS  # nothing new: the last picture stays a second longer
        else:
            frames.append(image)
            durations.append(STEP_MS)
    durations[-1] += HOLD_MS
    assert sum(durations) == (STEPS + 1) * STEP_MS + HOLD_MS
    frames[0].save(HERE / "images" / name, save_all=True, append_images=frames[1:], duration=durations, loop=0)


def main() -> None:
    picture = Image.open(HERE / "images" / "cube-full.png").convert("RGB").crop(CROP)
    picture = picture.resize((SIZE, SIZE), Image.LANCZOS)
    gif(picture, 1, "render-cpu.gif")
    gif(picture, LANES, "render-gpu.gif")


if __name__ == "__main__":
    main()

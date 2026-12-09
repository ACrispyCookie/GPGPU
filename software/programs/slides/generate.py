#!/usr/bin/env python3
"""Turn slides.yaml, its images and its fonts into the headers of the slides program.

  generate.py <output directory>

The build runs it from this folder (software:programs:slides:generate). It writes:

  slides_generated.h  the size of the assets, for the kernels and the host
  slides_deck.h       the slides and their elements (deck.h), for the host
  slides_assets.h     the assets: images, glyph coverage, glyph quads, gradients

The format of slides.yaml is in README.md.
"""
from __future__ import annotations

import math
import struct
import sys
from pathlib import Path

import yaml
from PIL import Image, ImageDraw, ImageFont

WIDTH, HEIGHT = 1280, 720
QUAD_WORDS = 5
KINDS = {"text": 0, "image": 1, "rect": 2, "board": 3}
EFFECTS = {"none": 0, "fade": 1, "fly": 2, "zoom": 3}
SIDES = {"left": 0, "right": 1, "top": 2, "bottom": 3}
TRANSITIONS = {"cut": 0, "fade": 1}
VALIGN = {"top": 0.0, "middle": 0.5, "bottom": 1.0}
LINE_ENDS = ("none", "arrow")
SUPERSAMPLE = 4  # lines and dashed borders are drawn this much larger, then scaled down

DEFAULTS = {
    "background": {"gradient": ["#0b1026", "#1d1648"]},
    "color": "#e8ecff",
    "style": "body",
    "align": "left",
    "line_spacing": 1.25,
    "transition": {"type": "fade", "duration": 600},
    "enter": {"effect": "none", "duration": 500, "delay": 0, "from": "left", "fade": True},
    "step_wait": 1200,
    "hold": 3000,
    "board": {"fly": 1200},
}
STYLES = {
    "title": {"font": "fonts/NotoSans-Bold.ttf", "size": 64},
    "subtitle": {"font": "fonts/NotoSans-Regular.ttf", "size": 36},
    "heading": {"font": "fonts/NotoSans-Bold.ttf", "size": 48},
    "body": {"font": "fonts/NotoSans-Regular.ttf", "size": 32},
    "small": {"font": "fonts/NotoSans-Regular.ttf", "size": 22},
    "code": {"font": "fonts/NotoSansMono-Regular.ttf", "size": 24},
}


class DeckError(Exception):
    pass


def color(value, where: str) -> int:
    text = str(value).strip()
    if text.startswith("#") and len(text) == 7:
        try:
            return int(text[1:], 16)
        except ValueError:
            pass
    raise DeckError(f"{where}: a colour is \"#rrggbb\", not {value!r}")


def fill(value, where: str) -> int | None:
    """A colour, or None for "none"."""
    return None if str(value).strip() == "none" else color(value, where)


def number(value, where: str, low: float | None = None) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise DeckError(f"{where}: {value!r} is not a number")
    if low is not None and value < low:
        raise DeckError(f"{where}: {value} is less than {low}")
    return value


class Assets:
    """The words the host copies into slides_assets; everything is addressed by word offset."""

    def __init__(self) -> None:
        self.words: list[int] = []
        self._rows: dict[tuple[int, ...], int] = {}

    def add_words(self, words: list[int]) -> int:
        offset = len(self.words)
        self.words.extend(words)
        return offset

    def add_bytes(self, data: bytes) -> int:
        data += bytes(-len(data) % 4)
        return self.add_words(list(struct.unpack(f"<{len(data) // 4}I", data)))

    def add_rows(self, rows: list[int]) -> int:
        key = tuple(rows)
        if key not in self._rows:
            self._rows[key] = self.add_words(rows)
        return self._rows[key]


class Font:
    """A style: a TTF at one size, and the glyphs of it that the deck uses."""

    def __init__(self, path: Path, size: int, assets: Assets) -> None:
        self.font = ImageFont.truetype(str(path), size)
        ascent, descent = self.font.getmetrics()
        self.line = ascent + descent
        self.assets = assets
        self.glyphs: dict[str, tuple[int, int, int, int, int] | None] = {}  # char: (dx, dy, w, h, byte offset)

    def glyph(self, char: str):
        if char not in self.glyphs:
            left, top, right, bottom = self.font.getbbox(char, anchor="la")
            if right <= left or bottom <= top:
                self.glyphs[char] = None
            else:
                image = Image.new("L", (right - left, bottom - top), 0)
                ImageDraw.Draw(image).text((-left, -top), char, font=self.font, fill=255, anchor="la")
                box = image.getbbox()
                if box is None:
                    self.glyphs[char] = None
                else:
                    image = image.crop(box)
                    offset = 4 * self.assets.add_bytes(image.tobytes())
                    self.glyphs[char] = (left + box[0], top + box[1], image.width, image.height, offset)
        return self.glyphs[char]

    def width(self, text: str) -> float:
        return self.font.getlength(text)

    def wrap(self, text: str, width: float | None) -> list[str]:
        lines: list[str] = []
        for paragraph in text.split("\n"):
            if width is None:
                lines.append(paragraph)
                continue
            indent = paragraph[:len(paragraph) - len(paragraph.lstrip(" "))]  # code keeps its indentation
            paragraph = paragraph.lstrip(" ")
            line = indent
            for word in paragraph.split(" "):
                candidate = f"{line} {word}" if line.strip() else line + word
                if line.strip() and self.width(candidate) > width:
                    lines.append(line)
                    line = word
                else:
                    line = candidate
            lines.append(line)
        return lines


def layout_text(font: Font, text: str, width: float | None, align: str, spacing: float, indent: float = 0.0,
                colors: list | None = None, quad_colors: list | None = None):
    """The quads of a text, from its top-left, and the box the layout fills. With `colors`, one per
    character of `text`, `quad_colors` gets the color of each quad."""
    lines = font.wrap(text, None if width is None else width - indent)
    line_colors = []
    if colors is not None:  # wrapping only drops spaces and newlines: match the rest in order
        source = 0
        for line in lines:
            row = []
            for char in line:
                while source < len(text) and text[source] != char:
                    source += 1
                row.append(colors[min(source, len(colors) - 1)])
                source += 1
            line_colors.append(row)
    widths = [font.width(line) for line in lines]
    box = width if width is not None else (max(widths, default=0) + indent)
    step = round(font.line * spacing)
    quads = []
    for row, (line, line_width) in enumerate(zip(lines, widths)):
        start = indent + {"left": 0, "center": (box - indent - line_width) / 2, "right": box - indent - line_width}[align]
        for i, char in enumerate(line):
            glyph = font.glyph(char)
            if glyph is None:
                continue
            dx, dy, w, h, offset = glyph
            quads.append((round(start + font.width(line[:i])) + dx, row * step + dy, w, h, offset))
            if colors is not None and quad_colors is not None:
                quad_colors.append(line_colors[row][i])
    height = step * (len(lines) - 1) + font.line
    return quads, round(box), height


def bounds(quads, width: int, height: int):
    if not quads:
        return 0, 0, max(width, 1), max(height, 1)
    x0 = min(0, *(q[0] for q in quads))
    y0 = min(0, *(q[1] for q in quads))
    x1 = max(width, *(q[0] + q[2] for q in quads))
    y1 = max(height, *(q[1] + q[3] for q in quads))
    return x0, y0, x1 - x0, y1 - y0


def placeholder(name: str, width: int, height: int) -> Image.Image:
    image = Image.new("RGBA", (width, height), (40, 44, 80, 255))
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, width - 1, height - 1), outline=(120, 130, 190, 255), width=3)
    draw.line((0, 0, width - 1, height - 1), fill=(70, 76, 120, 255), width=2)
    draw.line((0, height - 1, width - 1, 0), fill=(70, 76, 120, 255), width=2)
    font = ImageFont.truetype(str(Path("fonts/NotoSans-Regular.ttf")), 20)
    draw.text((width / 2, height / 2), name, font=font, fill=(220, 225, 255, 255), anchor="mm")
    return image


def load_image(name: str, width, height, where: str, frame: int = 0) -> Image.Image:
    path = Path(name)
    if not path.is_file():
        print(f"generate.py: {where}: {name} not found, drawing a placeholder", file=sys.stderr)
        return placeholder(name, int(width or 400), int(height or 300))
    image = Image.open(path)
    if frame:
        if frame >= getattr(image, "n_frames", 1):
            raise DeckError(f"{where}: {name} has no frame {frame}")
        image.seek(frame)
    image = image.convert("RGBA")
    if width and height:
        size = (int(width), int(height))
    elif width:
        size = (int(width), max(1, round(image.height * width / image.width)))
    elif height:
        size = (max(1, round(image.width * height / image.height)), int(height))
    else:
        size = image.size
    return image.resize(size, Image.LANCZOS) if size != image.size else image


def load_frames(name: str, width, height, where: str) -> list[tuple[Image.Image, int]]:
    """The frames of an image and how long each shows, in ms: one frame, for 0 ms, unless it is animated."""
    path = Path(name)
    frames = getattr(Image.open(path), "n_frames", 1) if path.exists() else 1
    if frames == 1:
        return [(load_image(name, width, height, where), 0)]
    out = []
    for frame in range(frames):
        with Image.open(path) as image:
            image.seek(frame)
            ms = int(image.info.get("duration", 100)) or 100
        out.append((load_image(name, width, height, where, frame), ms))
    return out


def image_words(image: Image.Image) -> list[int]:
    data = image.convert("RGBA").tobytes()
    return [data[i + 3] << 24 | data[i] << 16 | data[i + 1] << 8 | data[i + 2] for i in range(0, len(data), 4)]


def gradient(stops: list[int]) -> list[int]:
    if len(stops) == 1:
        return stops * HEIGHT
    rows = []
    for y in range(HEIGHT):
        t = y * (len(stops) - 1) / (HEIGHT - 1)
        i = min(int(t), len(stops) - 2)
        f = t - i
        a, b = stops[i], stops[i + 1]
        rows.append(sum(round(((a >> s) & 255) * (1 - f) + ((b >> s) & 255) * f) << s for s in (16, 8, 0)))
    return rows


def cover(image: Image.Image) -> Image.Image:
    """Scale and crop an image to fill the screen."""
    scale = max(WIDTH / image.width, HEIGHT / image.height)
    size = (math.ceil(image.width * scale), math.ceil(image.height * scale))
    image = image.resize(size, Image.LANCZOS)
    left, top = (size[0] - WIDTH) // 2, (size[1] - HEIGHT) // 2
    return image.crop((left, top, left + WIDTH, top + HEIGHT))


def coverage(width: int, height: int, draw) -> Image.Image:
    """An 8-bit coverage map: draw(ImageDraw, scale) at SUPERSAMPLE times the size, then scaled down."""
    image = Image.new("L", (width * SUPERSAMPLE, height * SUPERSAMPLE), 0)
    draw(ImageDraw.Draw(image), SUPERSAMPLE)
    return image.resize((width, height), Image.LANCZOS)


def tinted(alpha: Image.Image, rgb: int) -> Image.Image:
    image = Image.new("RGBA", alpha.size, (rgb >> 16, (rgb >> 8) & 255, rgb & 255, 255))
    image.putalpha(alpha)
    return image


def draw_line(p0, p1, width: float, rgb: int, start: str, end: str):
    """A line from p0 to p1 with an arrowhead at either end: the image and its top-left on the screen."""
    head_length, head_half = max(8.0, 3.6 * width), max(4.0, 1.9 * width)
    margin = head_half + width + 2
    x0, y0 = math.floor(min(p0[0], p1[0]) - margin), math.floor(min(p0[1], p1[1]) - margin)
    x1, y1 = math.ceil(max(p0[0], p1[0]) + margin), math.ceil(max(p0[1], p1[1]) + margin)
    length = math.hypot(p1[0] - p0[0], p1[1] - p0[1]) or 1.0
    ux, uy = (p1[0] - p0[0]) / length, (p1[1] - p0[1]) / length

    def draw(d: ImageDraw.ImageDraw, k: int) -> None:
        def at(x, y):
            return ((x - x0) * k, (y - y0) * k)
        a, b = list(p0), list(p1)
        for tip, sign, kind in ((p0, 1, start), (p1, -1, end)):
            if kind != "arrow":
                continue
            bx, by = tip[0] + sign * ux * head_length, tip[1] + sign * uy * head_length
            d.polygon([at(*tip), at(bx - uy * head_half, by + ux * head_half), at(bx + uy * head_half, by - ux * head_half)],
                      fill=255)
            inner = (tip[0] + sign * ux * head_length * 0.8, tip[1] + sign * uy * head_length * 0.8)
            if tip is p0:
                a = list(inner)
            else:
                b = list(inner)
        d.line([at(*a), at(*b)], fill=255, width=max(1, round(width * k)))

    return tinted(coverage(x1 - x0, y1 - y0, draw), rgb), x0, y0


def draw_dashed_border(w: int, h: int, width: float, dash: float, rgb: int) -> Image.Image:
    """The dashed outline of a w x h box, inside it."""
    def draw(d: ImageDraw.ImageDraw, k: int) -> None:
        half = width * k / 2
        corners = [(half, half), (w * k - half, half), (w * k - half, h * k - half), (half, h * k - half)]
        for (ax, ay), (bx, by) in zip(corners, corners[1:] + corners[:1]):
            length = math.hypot(bx - ax, by - ay)
            n = max(1, round(length / (2 * dash * k)))
            step = length / n
            for i in range(n):
                f0, f1 = i * step / length, (i * step + step / 2) / length
                d.line([(ax + (bx - ax) * f0, ay + (by - ay) * f0), (ax + (bx - ax) * f1, ay + (by - ay) * f1)],
                       fill=255, width=max(1, round(width * k)))
    return tinted(coverage(w, h, draw), rgb)


class Deck:
    def __init__(self, source: dict) -> None:
        if not isinstance(source, dict) or not isinstance(source.get("slides"), list) or not source["slides"]:
            raise DeckError("slides.yaml: a mapping with a list of slides")
        given = source.get("defaults") or {}
        self.defaults = {**DEFAULTS, **given}
        for key in ("enter", "transition", "board"):  # mappings: what is given replaces only its keys
            if isinstance(given.get(key), dict):
                self.defaults[key] = {**DEFAULTS[key], **given[key]}
        self.assets = Assets()
        self.fonts: dict[str, Font] = {}
        self.styles = {**STYLES, **(source.get("styles") or {})}
        self.slides: list[dict] = []
        self.elements: list[dict] = []
        self.poses: list[dict] = []
        self.board: dict | None = None  # the model, once an element uses it
        self.colors: dict[int, int] = {}
        for index, slide in enumerate(source["slides"], 1):
            self.add_slide(slide, f"slide {index}")

    def font(self, name: str, where: str) -> Font:
        if name not in self.styles:
            raise DeckError(f"{where}: no style {name!r} (styles: {', '.join(self.styles)})")
        if name not in self.fonts:
            style = self.styles[name]
            path = Path(style.get("font", "fonts/NotoSans-Regular.ttf"))
            if not path.is_file():
                raise DeckError(f"{where}: style {name!r}: no font {path}")
            self.fonts[name] = Font(path, int(number(style.get("size", 32), f"style {name}: size", 4)), self.assets)
        return self.fonts[name]

    def background(self, value, where: str) -> tuple[int, int]:
        if isinstance(value, str):
            value = {"color": value}
        if not isinstance(value, dict) or len(value) != 1:
            raise DeckError(f"{where}: background is one of color, gradient or image")
        (kind, spec), = value.items()
        if kind == "color":
            return 0, self.assets.add_rows(gradient([color(spec, where)]))
        if kind == "gradient":
            if not isinstance(spec, list) or not spec:
                raise DeckError(f"{where}: gradient is a list of colours, from top to bottom")
            return 0, self.assets.add_rows(gradient([color(c, where) for c in spec]))
        if kind == "image":
            image = cover(load_image(str(spec), None, None, where)).convert("RGBA")
            return 1, self.assets.add_words(image_words(image))
        raise DeckError(f"{where}: unknown background {kind!r}")

    def enter(self, value, where: str) -> dict:
        base = dict(self.defaults["enter"])
        if value is None:
            return {**base, "effect": "none"}
        if isinstance(value, str):
            value = {"effect": value}
        if not isinstance(value, dict):
            raise DeckError(f"{where}: enter is an effect name or a mapping")
        spec = {**base, **value}
        if spec["effect"] not in EFFECTS:
            raise DeckError(f"{where}: effect is one of {', '.join(EFFECTS)}")
        if spec["from"] not in SIDES:
            raise DeckError(f"{where}: from is one of {', '.join(SIDES)}")
        number(spec["duration"], f"{where}: duration", 1)
        number(spec["delay"], f"{where}: delay", 0)
        return spec

    def place(self, value, size: int, screen: int, where: str) -> int:
        if value == "center":
            return (screen - size) // 2
        return int(number(value if value is not None else 0, where))

    def add_slide(self, slide: dict, where: str) -> None:
        if not isinstance(slide, dict):
            raise DeckError(f"{where}: a slide is a mapping")
        background, backdrop = self.background(slide.get("background", self.defaults["background"]), where)
        transition = slide.get("transition", self.defaults["transition"])
        if isinstance(transition, str):
            transition = {"type": transition}
        transition = {**self.defaults["transition"], **transition}
        if transition["type"] not in TRANSITIONS:
            raise DeckError(f"{where}: transition is one of {', '.join(TRANSITIONS)}")
        first = len(self.elements)
        for index, element in enumerate(slide.get("elements") or [], 1):
            self.add_element(element, f"{where}, element {index}")
        elements = self.elements[first:]

        # The timeline: step k starts step_wait after the last entrance of step k - 1 ends
        step_wait = int(number(slide.get("step_wait", self.defaults["step_wait"]), f"{where}: step_wait", 0))
        start, end = 0, 0
        for step in sorted({e["step"] for e in elements}):
            if step:
                start = end + step_wait
            for e in (e for e in elements if e["step"] == step):
                e["start_ms"] = start + e["delay"]
                end = max(end, e["start_ms"] + (e["duration_ms"] if e["effect"] else 0))
        hold = int(number(slide.get("hold", self.defaults["hold"]), f"{where}: hold", 0))
        self.slides.append({"background": background, "backdrop": backdrop,
                            "transition": TRANSITIONS[transition["type"]],
                            "transition_ms": int(number(transition["duration"], f"{where}: transition duration", 1)),
                            "first": first, "count": len(elements), "length_ms": end + hold})

    def add_element(self, element: dict, where: str) -> None:
        if not isinstance(element, dict):
            raise DeckError(f"{where}: an element is a mapping")
        kinds = [kind for kind in ("text", "bullets", "image", "rect", "line", "board") if kind in element]
        if len(kinds) != 1:
            raise DeckError(f"{where}: an element has one of text, bullets, image, rect, line or board")
        kind = kinds[0]
        enter = self.enter(element.get("enter"), where)
        step = int(number(element.get("step", 0), f"{where}: step", 0))
        opacity = number(element.get("opacity", 1.0), f"{where}: opacity", 0)
        common = {"effect": EFFECTS[enter["effect"]], "from": SIDES[enter["from"]], "fade": int(bool(enter["fade"])),
                  "step": step, "opacity": min(256, round(256 * opacity)), "delay": int(enter["delay"]),
                  "duration_ms": int(enter["duration"]), "color": 0, "data": 0, "count": 0, "width": 0, "height": 0}
        paint = fill(element.get("color", self.defaults["color"]), where)
        if paint is not None:
            common["color"] = paint

        if kind in ("text", "bullets"):
            style = element.get("style", self.defaults["style"])
            font = self.font(style, where)
            width = element.get("width")
            width = None if width is None else number(width, f"{where}: width", 1)
            align = element.get("align", self.defaults["align"])
            if align not in ("left", "center", "right"):
                raise DeckError(f"{where}: align is left, center or right")
            spacing = number(element.get("line_spacing", self.defaults["line_spacing"]), f"{where}: line_spacing", 0.5)
            if kind == "text":
                # one paragraph, or a list of them: a string, or {text, style, color}
                paragraphs = element["text"] if isinstance(element["text"], list) else [element["text"]]
                items = []
                for paragraph in paragraphs:
                    spec = paragraph if isinstance(paragraph, dict) else {"text": paragraph}
                    base = fill(spec.get("color", element.get("color", self.defaults["color"])), where)
                    if "runs" in spec:  # one font, a color per run
                        text, colors = "", []
                        for run in spec["runs"] or []:
                            run = run if isinstance(run, dict) else {"text": run}
                            part = str(run.get("text", ""))
                            text += part
                            colors += [fill(run["color"], where) if "color" in run else base] * len(part)
                        items.append((text, 0.0, None, self.font(spec.get("style", style), where), base, colors))
                    else:
                        items.append((str(spec.get("text", "")), 0.0, None, self.font(spec.get("style", style), where),
                                      base, None))
                default_gap = 0
            else:
                marker = str(element.get("marker", "•"))
                indent = font.width(marker + " ")
                items = [(str(item), indent, marker, font, common["color"], None) for item in element["bullets"] or []]
                default_gap = round(font.line * 0.4)
            gap = number(element.get("gap", default_gap), f"{where}: gap", 0)
            stagger = int(number(element.get("stagger", 0), f"{where}: stagger", 0))
            each_step = bool(element.get("one_step_each", False))
            laid = []
            for text, indent, marker, item_font, item_color, colors in items:
                quad_colors: list = []
                quads, box, height = layout_text(item_font, text, width, align, spacing, indent, colors, quad_colors)
                if marker:
                    marker_quads, _, _ = layout_text(item_font, marker, None, "left", spacing)
                    quads = marker_quads + quads
                if colors is None:
                    groups = [(quads, item_color)]
                else:  # an element per color, all at the paragraph's place
                    groups = [([q for q, c in zip(quads, quad_colors) if c == paint], paint)
                              for paint in dict.fromkeys(quad_colors)]
                laid.append((groups, box, height))
            total = sum(h for _, _, h in laid) + gap * (len(laid) - 1)
            box_width = max((b for _, b, _ in laid), default=1)
            x = self.place(element.get("x"), box_width, WIDTH, f"{where}: x")
            y = self.place(element.get("y"), round(total), HEIGHT, f"{where}: y")
            if element.get("height") is not None:  # placed inside a box of this height
                valign = element.get("valign", "top")
                if valign not in VALIGN:
                    raise DeckError(f"{where}: valign is top, middle or bottom")
                y += (number(element["height"], f"{where}: height", 0) - total) * VALIGN[valign]
            for n, (groups, box, height) in enumerate(laid):
                for quads, item_color in groups:
                    x0, y0, bw, bh = bounds(quads, box, height)
                    words = [w & 0xFFFFFFFF for q in quads for w in q]
                    self.elements.append({**common, "kind": KINDS["text"], "x": x, "y": round(y), "bx": x0, "by": y0,
                                          "color": item_color if item_color is not None else 0,
                                          "bw": bw, "bh": bh, "data": self.assets.add_words(words), "count": len(quads),
                                          "width": max((q[2] for q in quads), default=1),
                                          "height": max((q[3] for q in quads), default=1),
                                          "step": step + (n if each_step else 0),
                                          "delay": common["delay"] + (0 if each_step else n * stagger)})
                y += height + gap
            return

        if kind == "image":
            name, width, height = str(element["image"]), element.get("width"), element.get("height")
            if "frame" in element:  # one frame of an animated GIF
                frame = int(number(element["frame"], f"{where}: frame", 0))
                frames = [(load_image(name, width, height, where, frame), 0)]
            else:
                frames = load_frames(name, width, height, where)
            image = frames[0][0]
            x = self.place(element.get("x"), image.width, WIDTH, f"{where}: x")
            y = self.place(element.get("y"), image.height, HEIGHT, f"{where}: y")
            if len(frames) == 1:
                data, count = self.assets.add_words(image_words(image)), 0
            else:  # count frames: a table of (pixels, until), until in ms from the first frame, then the pixels
                pixels: dict[bytes, int] = {}
                table, until = [], 0
                for picture, ms in frames:
                    key = picture.tobytes()
                    if key not in pixels:
                        pixels[key] = self.assets.add_words(image_words(picture))
                    until += ms
                    table += [pixels[key], until]
                data, count = self.assets.add_words(table), len(frames)
            self.elements.append({**common, "kind": KINDS["image"], "x": x, "y": y, "bx": 0, "by": 0,
                                  "bw": image.width, "bh": image.height, "data": data, "count": count,
                                  "width": image.width, "height": image.height})
            return

        if kind == "line":
            line = element["line"] or {}
            ends = [line.get(end, "none") for end in ("start", "end")]
            if any(end not in LINE_ENDS for end in ends):
                raise DeckError(f"{where}: start and end are none or arrow")
            points = []
            for key in ("from", "to"):
                point = line.get(key)
                if not isinstance(point, list) or len(point) != 2:
                    raise DeckError(f"{where}: line {key} is [x, y]")
                points.append([number(v, f"{where}: line {key}") for v in point])
            image, x, y = draw_line(*points, number(line.get("width", 2), f"{where}: line width", 0.5), common["color"],
                                    *ends)
            self.add_image(common, image, x, y)
            return

        if kind == "board":
            self.add_board(element, common, where)
            return

        rect = element["rect"] or {}
        w = int(number(rect.get("width", 100), f"{where}: rect width", 1))
        h = int(number(rect.get("height", 100), f"{where}: rect height", 1))
        x = self.place(element.get("x"), w, WIDTH, f"{where}: x")
        y = self.place(element.get("y"), h, HEIGHT, f"{where}: y")
        if paint is not None:
            self.elements.append({**common, "kind": KINDS["rect"], "x": x, "y": y, "bx": 0, "by": 0, "bw": w, "bh": h})
        border = element.get("border")
        if border is None:
            return
        if not isinstance(border, dict):
            raise DeckError(f"{where}: border is a mapping with color, width and dash")
        line = color(border.get("color", self.defaults["color"]), f"{where}: border")
        bw = number(border.get("width", 1), f"{where}: border width", 0.5)
        dash = number(border.get("dash", 0), f"{where}: border dash", 0)
        if dash:
            self.add_image(common, draw_dashed_border(w, h, bw, dash, line), x, y)
            return
        t = max(1, round(bw))
        for bx, by, bwidth, bheight in ((x, y, w, t), (x, y + h - t, w, t), (x, y, t, h), (x + w - t, y, t, h)):
            self.elements.append({**common, "kind": KINDS["rect"], "color": line, "x": bx, "y": by, "bx": 0, "by": 0,
                                  "bw": bwidth, "bh": bheight})

    def add_image(self, common: dict, image: Image.Image, x: int, y: int) -> None:
        self.elements.append({**common, "kind": KINDS["image"], "x": x, "y": y, "bx": 0, "by": 0,
                              "bw": image.width, "bh": image.height, "data": self.assets.add_words(image_words(image)),
                              "width": image.width, "height": image.height})

    def color_word(self, rgb: int) -> int:
        """The offset of an opaque colour in the assets, for a board face."""
        if rgb not in self.colors:
            self.colors[rgb] = self.assets.add_words([0xFF000000 | rgb])
        return self.colors[rgb]

    def load_board(self) -> dict:
        import board_model_3d as model

        textures = []
        for path, levels in zip(model.TEXTURES, model.LEVELS):
            image = Image.open(path).convert("RGBA")
            mips = []
            for level in range(max(model.LEVELS)):
                if 0 < level < levels:
                    image = image.resize((max(1, image.width // 2), max(1, image.height // 2)), Image.LANCZOS)
                if level < levels:
                    entry = (self.assets.add_words(image_words(image)), image.width, image.height)
                mips.append(entry)  # past its last level, a texture repeats it
            textures.append(mips)
        cx, cy, cz = model.CENTRE
        boxes = []
        for name, lo, hi, side, faces in model.BOXES:
            tex = [0 if face == "+y" else 1 if (name == "pcb" and face == "-y") else -1 for face in model.FACES]
            colors = [self.color_word(color(faces.get(face, side), f"board_model_3d: {name}")) for face in model.FACES]
            boxes.append({"lo": (lo[0] - cx, lo[1] - cy, lo[2] - cz), "hi": (hi[0] - cx, hi[1] - cy, hi[2] - cz),
                          "tex": tex, "color": colors})
        x0, x1, z0, z1 = model.TEXTURE_RECT
        return {"textures": textures, "boxes": boxes, "rect": (x0 - cx, x1 - cx, z0 - cz, z1 - cz),
                "levels": max(model.LEVELS)}

    def add_board(self, element: dict, common: dict, where: str) -> None:
        if self.board is None:
            self.board = self.load_board()
        spec = element["board"] or {}
        if not isinstance(spec, dict):
            raise DeckError(f"{where}: board is a mapping: size, yaw, tilt, roll, spin, fly")
        fly = self.defaults["board"].get("fly", 1200)
        pose = {"x": self.place(element.get("x", "center"), 0, WIDTH, f"{where}: x"),
                "y": self.place(element.get("y", "center"), 0, HEIGHT, f"{where}: y"),
                "size": int(number(spec.get("size", 400), f"{where}: board size", 1)),
                **{key: float(number(spec.get(key, 0), f"{where}: board {key}")) for key in ("yaw", "tilt", "roll", "spin")},
                "fly_ms": int(number(spec.get("fly", fly), f"{where}: board fly", 0))}
        self.poses.append(pose)
        self.elements.append({**common, "kind": KINDS["board"], "effect": EFFECTS["none"], "x": pose["x"],
                              "y": pose["y"], "bx": 0, "by": 0, "bw": 0, "bh": 0, "data": len(self.poses) - 1})


def c_words(words: list[int]) -> str:
    lines = []
    for i in range(0, len(words), 8):
        lines.append("    " + ", ".join(f"0x{w:08x}u" for w in words[i:i + 8]) + ",")
    return "\n".join(lines)


def c_float(value: float) -> str:
    return f"{float(value)!r}f"


def board_tables(deck: Deck) -> list[str]:
    """The poses of the board elements, and the board's boxes and textures (deck.h)."""
    board = deck.board or {"boxes": [{"lo": (0, 0, 0), "hi": (0, 0, 0), "tex": [-1] * 6, "color": [0] * 6}],
                           "textures": [[(0, 1, 1)], [(0, 1, 1)]], "rect": (0, 1, 0, 1)}
    poses = deck.poses or [{"x": 0, "y": 0, "size": 1, "yaw": 0, "tilt": 0, "roll": 0, "spin": 0, "fly_ms": 0}]
    lines = [f"static const slides_pose_t slides_board_poses[{len(poses)}] = {{"]
    lines += [f"    {{{p['x']}, {p['y']}, {p['size']}, " + ", ".join(c_float(p[k]) for k in ("yaw", "tilt", "roll", "spin"))
              + f", {p['fly_ms']}u}}," for p in poses]
    lines += ["};", "", f"static const slides_box_t slides_board_boxes[{len(board['boxes'])}] = {{"]
    for b in board["boxes"]:
        lines.append("    {{" + ", ".join(map(c_float, b["lo"])) + "}, {" + ", ".join(map(c_float, b["hi"])) + "}, {"
                     + ", ".join(map(str, b["tex"])) + "}, {" + ", ".join(f"{c}u" for c in b["color"]) + "}},")
    lines += ["};", "", f"static const slides_texture_t slides_board_textures[2][{len(board['textures'][0])}] = {{"]
    lines += ["    {" + ", ".join(f"{{{d}u, {w}u, {h}u}}" for d, w, h in mips) + "}," for mips in board["textures"]]
    lines += ["};", "", "/* x0, x1, z0, z1 of the board textures, in mm from the centre of the PCB */",
              "static const float slides_board_rect[4] = {" + ", ".join(map(c_float, board["rect"])) + "};", ""]
    return lines


def write(deck: Deck, output: Path) -> None:
    words = deck.assets.words or [0]
    output.mkdir(parents=True, exist_ok=True)
    (output / "slides_generated.h").write_text(
        "/* Generated by generate.py from slides.yaml. */\n"
        "#ifndef SLIDES_GENERATED_H\n#define SLIDES_GENERATED_H\n"
        f"#define SLIDES_ASSET_WORDS {len(words)}\n"
        f"#define SLIDES_COUNT {len(deck.slides)}\n"
        f"#define SLIDES_MAX_ELEMENTS {max(max(s['count'] for s in deck.slides), 1)}\n"
        f"#define SLIDES_BOARD_BOXES {len(deck.board['boxes']) if deck.board else 0}\n"
        f"#define SLIDES_BOARD_LEVELS {deck.board['levels'] if deck.board else 1}\n"
        "#endif\n", encoding="utf-8")

    element_fields = ("kind", "effect", "from", "fade", "step", "opacity", "x", "y", "bx", "by", "bw", "bh", "color",
                      "data", "count", "width", "height", "start_ms", "duration_ms")
    slide_fields = ("background", "transition", "transition_ms", "backdrop", "first", "count", "length_ms")
    elements = [e for e in deck.elements] or [{f: 0 for f in element_fields}]
    lines = ["/* Generated by generate.py from slides.yaml. */", '#include "deck.h"', "",
             "static const slides_slide_t slides_deck[SLIDES_COUNT] = {"]
    lines += ["    {" + ", ".join(str(s[f]) for f in slide_fields) + "}," for s in deck.slides]
    lines += ["};", "", f"static const slides_element_t slides_elements[{len(elements)}] = {{"]
    lines += ["    {" + ", ".join(f"{e[f]}u" if f == "color" else str(e[f]) for f in element_fields) + "}," for e in elements]
    lines += ["};", ""]
    lines += board_tables(deck)
    (output / "slides_deck.h").write_text("\n".join(lines), encoding="utf-8")

    (output / "slides_assets.h").write_text(
        "/* Generated by generate.py: images, glyph coverage, glyph quads and gradients. */\n"
        "static const uint32_t slides_asset_data[SLIDES_ASSET_WORDS] = {\n" + c_words(words) + "\n};\n",
        encoding="utf-8")
    glyphs = sum(sum(g is not None for g in f.glyphs.values()) for f in deck.fonts.values())
    print(f"generate.py: {len(deck.slides)} slides, {len(deck.elements)} elements, {glyphs} glyphs, "
          f"{4 * len(words) / 1e6:.1f} MB of assets")


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    try:
        source = yaml.safe_load(Path("slides.yaml").read_text(encoding="utf-8"))
        write(Deck(source), Path(sys.argv[1]))
    except (DeckError, yaml.YAMLError) as error:
        raise SystemExit(f"generate.py: {error}")


if __name__ == "__main__":
    main()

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
KINDS = {"text": 0, "image": 1, "rect": 2}
EFFECTS = {"none": 0, "fade": 1, "fly": 2, "zoom": 3}
SIDES = {"left": 0, "right": 1, "top": 2, "bottom": 3}
TRANSITIONS = {"cut": 0, "fade": 1}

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
            line = ""
            for word in paragraph.split(" "):
                candidate = f"{line} {word}" if line else word
                if line and self.width(candidate) > width:
                    lines.append(line)
                    line = word
                else:
                    line = candidate
            lines.append(line)
        return lines


def layout_text(font: Font, text: str, width: float | None, align: str, spacing: float, indent: float = 0.0):
    """The quads of a text, from its top-left, and the box the layout fills."""
    lines = font.wrap(text, None if width is None else width - indent)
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


class Deck:
    def __init__(self, source: dict) -> None:
        if not isinstance(source, dict) or not isinstance(source.get("slides"), list) or not source["slides"]:
            raise DeckError("slides.yaml: a mapping with a list of slides")
        given = source.get("defaults") or {}
        self.defaults = {**DEFAULTS, **given}
        for key in ("enter", "transition"):  # mappings: what is given replaces only its keys
            if isinstance(given.get(key), dict):
                self.defaults[key] = {**DEFAULTS[key], **given[key]}
        self.assets = Assets()
        self.fonts: dict[str, Font] = {}
        self.styles = {**STYLES, **(source.get("styles") or {})}
        self.slides: list[dict] = []
        self.elements: list[dict] = []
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
        kinds = [kind for kind in ("text", "bullets", "image", "rect") if kind in element]
        if len(kinds) != 1:
            raise DeckError(f"{where}: an element has one of text, bullets, image or rect")
        kind = kinds[0]
        enter = self.enter(element.get("enter"), where)
        step = int(number(element.get("step", 0), f"{where}: step", 0))
        opacity = number(element.get("opacity", 1.0), f"{where}: opacity", 0)
        common = {"effect": EFFECTS[enter["effect"]], "from": SIDES[enter["from"]], "fade": int(bool(enter["fade"])),
                  "step": step, "opacity": min(256, round(256 * opacity)), "delay": int(enter["delay"]),
                  "duration_ms": int(enter["duration"]), "color": color(element.get("color", self.defaults["color"]), where),
                  "data": 0, "count": 0, "width": 0, "height": 0}

        if kind in ("text", "bullets"):
            font = self.font(element.get("style", self.defaults["style"]), where)
            width = element.get("width")
            width = None if width is None else number(width, f"{where}: width", 1)
            align = element.get("align", self.defaults["align"])
            if align not in ("left", "center", "right"):
                raise DeckError(f"{where}: align is left, center or right")
            spacing = number(element.get("line_spacing", self.defaults["line_spacing"]), f"{where}: line_spacing", 0.5)
            if kind == "text":
                items = [(str(element["text"]), 0.0, None)]
            else:
                marker = str(element.get("marker", "•"))
                indent = font.width(marker + " ")
                items = [(str(item), indent, marker) for item in element["bullets"] or []]
            gap = number(element.get("gap", round(font.line * 0.4)), f"{where}: gap", 0)
            stagger = int(number(element.get("stagger", 0), f"{where}: stagger", 0))
            each_step = bool(element.get("one_step_each", False))
            laid = []
            for text, indent, marker in items:
                quads, box, height = layout_text(font, text, width, align, spacing, indent)
                if marker:
                    marker_quads, _, _ = layout_text(font, marker, None, "left", spacing)
                    quads = marker_quads + quads
                laid.append((quads, box, height))
            total = sum(h for _, _, h in laid) + gap * (len(laid) - 1)
            box_width = max((b for _, b, _ in laid), default=1)
            x = self.place(element.get("x"), box_width, WIDTH, f"{where}: x")
            y = self.place(element.get("y"), round(total), HEIGHT, f"{where}: y")
            for n, (quads, box, height) in enumerate(laid):
                x0, y0, bw, bh = bounds(quads, box, height)
                words = [w & 0xFFFFFFFF for q in quads for w in q]
                self.elements.append({**common, "kind": KINDS["text"], "x": x, "y": round(y), "bx": x0, "by": y0,
                                      "bw": bw, "bh": bh, "data": self.assets.add_words(words), "count": len(quads),
                                      "width": max((q[2] for q in quads), default=1),
                                      "height": max((q[3] for q in quads), default=1),
                                      "step": step + (n if each_step else 0),
                                      "delay": common["delay"] + (0 if each_step else n * stagger)})
                y += height + gap
            return

        if kind == "image":
            frame = int(number(element.get("frame", 0), f"{where}: frame", 0))
            image = load_image(str(element["image"]), element.get("width"), element.get("height"), where, frame)
            x = self.place(element.get("x"), image.width, WIDTH, f"{where}: x")
            y = self.place(element.get("y"), image.height, HEIGHT, f"{where}: y")
            self.elements.append({**common, "kind": KINDS["image"], "x": x, "y": y, "bx": 0, "by": 0,
                                  "bw": image.width, "bh": image.height, "data": self.assets.add_words(image_words(image)),
                                  "width": image.width, "height": image.height})
            return

        rect = element["rect"] or {}
        w = int(number(rect.get("width", 100), f"{where}: rect width", 1))
        h = int(number(rect.get("height", 100), f"{where}: rect height", 1))
        x = self.place(element.get("x"), w, WIDTH, f"{where}: x")
        y = self.place(element.get("y"), h, HEIGHT, f"{where}: y")
        self.elements.append({**common, "kind": KINDS["rect"], "x": x, "y": y, "bx": 0, "by": 0, "bw": w, "bh": h})


def c_words(words: list[int]) -> str:
    lines = []
    for i in range(0, len(words), 8):
        lines.append("    " + ", ".join(f"0x{w:08x}u" for w in words[i:i + 8]) + ",")
    return "\n".join(lines)


def write(deck: Deck, output: Path) -> None:
    words = deck.assets.words or [0]
    output.mkdir(parents=True, exist_ok=True)
    (output / "slides_generated.h").write_text(
        "/* Generated by generate.py from slides.yaml. */\n"
        "#ifndef SLIDES_GENERATED_H\n#define SLIDES_GENERATED_H\n"
        f"#define SLIDES_ASSET_WORDS {len(words)}\n"
        f"#define SLIDES_COUNT {len(deck.slides)}\n"
        f"#define SLIDES_MAX_ELEMENTS {max(max(s['count'] for s in deck.slides), 1)}\n"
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

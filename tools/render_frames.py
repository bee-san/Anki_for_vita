#!/usr/bin/env python3
"""Draws the app's recorded frames (host/tests/render_pages.c's JSON lines) as 960 x 544 pictures, and a
contact sheet of them at half size, with a desktop font: the layout as the host draws it, not the
console's picture (the Vita's PVF font, its widths and its rendering differ).

    tools/render_frames.py FRAMES.jsonl OUT_DIR [--font TTF]

Needs Pillow (not a build dependency).
"""
import argparse
import json
from pathlib import Path
import sys

from PIL import Image, ImageDraw, ImageFont


def rgba(value):
    """libvita2d's RGBA8 (a << 24 | b << 16 | g << 8 | r)."""
    return (value & 0xFF, value >> 8 & 0xFF, value >> 16 & 0xFF)


def draw(frame, font_path):
    image = Image.new("RGB", (960, 544), (9, 15, 23))
    canvas = ImageDraw.Draw(image)
    fonts = {}
    for x, y, w, h, color in frame["rects"]:
        canvas.rectangle([x, y, x + w - 1, y + h - 1], fill=rgba(color))
    for x, y, color, px, clipped, top, bottom, text in frame["texts"]:
        size = max(8, round(px * 0.85))  # the em target: a desktop font's em is larger than its glyphs
        font = fonts.get(size) or fonts.setdefault(size, ImageFont.truetype(font_path, size))
        layer = Image.new("RGBA", (960, 544), (0, 0, 0, 0))
        ImageDraw.Draw(layer).text((x, y), text, font=font, fill=rgba(color) + (255,), anchor="ls")
        if clipped:
            mask = Image.new("L", (960, 544), 0)
            ImageDraw.Draw(mask).rectangle([0, top, 959, bottom - 1], fill=255)
            layer.putalpha(Image.composite(layer.getchannel("A"), mask, mask).point(lambda v: v))
        image.paste(layer, (0, 0), layer)
    return image


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("frames", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--font", default="/usr/share/fonts/google-noto-vf/NotoSans[wght].ttf")
    args = parser.parse_args(argv)
    args.out.mkdir(parents=True, exist_ok=True)
    frames = [json.loads(line) for line in args.frames.read_text().splitlines() if line.strip()]
    pictures = []
    for i, frame in enumerate(frames):
        picture = draw(frame, args.font)
        picture.save(args.out / f"{i:02d}.png")
        pictures.append((frame["name"], picture))
        print(f"{i:02d}.png: {frame['name']}")
    columns, scale = 2, 0.5
    w, h = int(960 * scale), int(544 * scale)
    rows = (len(pictures) + columns - 1) // columns
    sheet = Image.new("RGB", (columns * w + (columns - 1) * 8, rows * (h + 26)), (255, 255, 255))
    label = ImageFont.truetype(args.font, 18)
    for i, (name, picture) in enumerate(pictures):
        x, y = (i % columns) * (w + 8), (i // columns) * (h + 26)
        sheet.paste(picture.resize((w, h), Image.LANCZOS), (x, y + 24))
        ImageDraw.Draw(sheet).text((x + 2, y + 2), f"{i:02d} {name}", font=label, fill=(0, 0, 0))
    sheet.save(args.out / "sheet.png")
    print(f"sheet.png: {sheet.size[0]} x {sheet.size[1]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Anki for Vita's LiveArea placeholder art, drawn from code, with no dependencies.

    tools/make_placeholder_art.py [--out DIR]     (default: assets/)

Writes icon0.png (128 x 128), pic0.png (960 x 544), bg.png (840 x 500) and startup.png (280 x 158):
two cards, the front one framed in the accent colour, with a sync ring, on the app's background (the
colours of src/app/draw.h). Each is what the Vita's promoter takes (tools/check_app_assets.py, the
rules of Rubi_for_vita's tools/check_settings_assets.py): an 8-bit indexed, non-interlaced, opaque
PNG with no text chunk, icon0.png at most 32 KiB and pic0.png at most 600 KiB. The pixels are a pure
function of the size; the compressed bytes depend on the zlib that writes them, so the test compares
the decoded pixels (tools/tests/test_app_assets.py).
"""
import argparse
import math
from pathlib import Path
import struct
import sys
import zlib

ROOT = Path(__file__).resolve().parents[1]
PALETTE = [(9, 15, 23), (21, 31, 44), (35, 56, 70), (91, 220, 207), (238, 244, 255), (193, 207, 222)]
BG, CARD, SELECTED, ACCENT, WHITE, DIM = range(len(PALETTE))
SIZES = {"icon0.png": (128, 128), "pic0.png": (960, 544), "bg.png": (840, 500), "startup.png": (280, 158)}


def in_rounded(x, y, x0, y0, x1, y1, r):
    """(x, y) inside the rectangle x0..x1, y0..y1 with corners of radius r."""
    if x < x0 or x >= x1 or y < y0 or y >= y1:
        return False
    cx = min(max(x, x0 + r), x1 - r)
    cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def pixels(width, height):
    """The image's rows of palette indices: the motif in the centred square of the shorter side."""
    s = min(width, height)
    ox, oy = (width - s) / 2, (height - s) / 2
    border = max(2.0, 0.03 * s)
    rows = []
    for py in range(height):
        row = bytearray(width)
        for px in range(width):
            x, y = (px + 0.5 - ox) / s, (py + 0.5 - oy) / s
            c = BG
            if in_rounded(x, y, 0.30, 0.14, 0.86, 0.60, 0.06):  # the card behind
                c = SELECTED
            if in_rounded(x, y, 0.14, 0.28, 0.70, 0.74, 0.06):  # the card in front, framed
                c = ACCENT
                if in_rounded(x, y, 0.14 + border / s, 0.28 + border / s, 0.70 - border / s, 0.74 - border / s, 0.05):
                    c = CARD
                    if 0.22 <= x < 0.56 and 0.40 <= y < 0.45:
                        c = WHITE
                    elif 0.22 <= x < 0.62 and 0.51 <= y < 0.555:
                        c = DIM
                    elif 0.22 <= x < 0.48 and 0.61 <= y < 0.655:
                        c = DIM
            # the sync ring: an annulus with two gaps, over the front card's corner
            dx, dy = x - 0.72, y - 0.72
            d = math.hypot(dx, dy)
            if 0.115 <= d <= 0.175:
                angle = math.degrees(math.atan2(dy, dx)) % 360
                if not (35 <= angle < 70 or 215 <= angle < 250):
                    c = ACCENT
            elif d < 0.115 and c != BG:
                c = BG
            row[px] = c
        rows.append(bytes(row))
    return rows


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)


def png(width, height):
    raw = b"".join(b"\0" + row for row in pixels(width, height))  # filter 0 on every row
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 3, 0, 0, 0))
            + chunk(b"PLTE", b"".join(bytes(c) for c in PALETTE))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=Path, default=ROOT / "assets")
    args = parser.parse_args(argv)
    args.out.mkdir(parents=True, exist_ok=True)
    for name, (width, height) in SIZES.items():
        data = png(width, height)
        (args.out / name).write_bytes(data)
        print(f"{name}: {width} x {height}, {len(data)} B")
    return 0


if __name__ == "__main__":
    sys.exit(main())

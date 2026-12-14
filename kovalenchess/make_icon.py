#!/usr/bin/env python3
"""make_icon.py - KovalenChess's icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

Two cards fanned out (a guard card and a move card, their faces cream
with a coloured stripe) on the navy of the cards' backs, a white knight
in front: 48x48, 32-bit BMP with alpha, drawn 4x larger and shrunk.
Needs Pillow.
"""
import math
import struct
import sys

from PIL import Image, ImageDraw, ImageFilter

ICON = 48           # final icon size
SS = 4              # supersampling factor
BIG = ICON * SS


def write_bmp_alpha(image, path):
    """A 32-bit BMP with a V4 header and an alpha mask (bottom-up rows)."""
    image = image.convert("RGBA")
    w, h = image.size
    stride = w * 4
    offset = 14 + 108
    total = offset + stride * h
    out = bytearray()
    out += b"BM" + struct.pack("<IHHI", total, 0, 0, offset)
    out += struct.pack("<IiiHHIIiiII", 108, w, h, 1, 32, 3, stride * h, 2835, 2835, 0, 0)
    out += struct.pack("<IIII", 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
    out += struct.pack("<I", 0x73524742)            # "sRGB"
    out += b"\0" * 48                                # endpoints and gamma: unused
    pixels = image.load()
    for y in reversed(range(h)):
        for x in range(w):
            r, g, b, a = pixels[x, y]
            out += bytes((b, g, r, a))
    with open(path, "wb") as f:
        f.write(out)


def canvas():
    return Image.new("RGBA", (BIG, BIG), (0, 0, 0, 0))


def s(v):
    """Icon coordinates are given for 48x48; scale them to the big canvas."""
    return int(round(v * SS))


def finish(image, path):
    # A soft drop shadow under the shape, then shrink with a good filter.
    alpha = image.getchannel("A")
    shadow = Image.new("RGBA", image.size, (0, 0, 0, 0))
    shadow.putalpha(alpha.point(lambda a: a * 70 // 255))
    shadow = shadow.filter(ImageFilter.GaussianBlur(SS * 1.2))
    base = Image.new("RGBA", image.size, (0, 0, 0, 0))
    base.alpha_composite(shadow, (0, s(1)))
    base.alpha_composite(image)
    write_bmp_alpha(base.resize((ICON, ICON), Image.LANCZOS), path)


def vertical_gradient(size, top, bottom):
    w, h = size
    g = Image.new("RGBA", size)
    px = g.load()
    for y in range(h):
        t = y / max(h - 1, 1)
        c = tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(4))
        for x in range(w):
            px[x, y] = c
    return g


def masked(fill, mask):
    out = Image.new("RGBA", fill.size, (0, 0, 0, 0))
    out.paste(fill, (0, 0), mask)
    return out


# The knight from src/art.c (its 100x100 box), placed in the icon.
KNIGHT = [(26, 81), (74, 81), (72, 62), (70, 44), (64, 30), (56, 22), (50, 10), (46, 21),
          (38, 25), (28, 35), (18, 50), (18, 58), (24, 63), (32, 58), (40, 54), (46, 52),
          (36, 66), (28, 73)]
BASE = [(18, 94), (82, 94), (82, 86), (76, 80), (24, 80), (18, 86)]


def card(d, cx, cy, angle, stripe):
    """A card 16x22 (icon units) centred at (cx, cy), turned by angle degrees."""
    def turn(points):
        a = math.radians(angle)
        return [(s(cx + x * math.cos(a) - y * math.sin(a)), s(cy + x * math.sin(a) + y * math.cos(a)))
                for x, y in points]
    d.polygon(turn([(-8.6, -11.6), (8.6, -11.6), (8.6, 11.6), (-8.6, 11.6)]), fill=(20, 30, 50, 255))
    d.polygon(turn([(-8, -11), (8, -11), (8, 11), (-8, 11)]), fill=(243, 237, 224, 255))
    d.polygon(turn([(-8, -11), (8, -11), (8, -4), (-8, -4)]), fill=stripe)
    for y in (0, 3.5, 7):
        d.polygon(turn([(-5.5, y - 0.6), (5.5, y - 0.6), (5.5, y + 0.6), (-5.5, y + 0.6)]),
                  fill=(160, 150, 135, 255))


def kovalenchess(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(4), s(4), s(44), s(44)], radius=s(8), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (44, 72, 116, 255), (24, 40, 70, 255)), shape))
    d = ImageDraw.Draw(img)
    card(d, 19, 22, -16, (45, 125, 210, 255))
    card(d, 29, 21, 14, (138, 92, 208, 255))

    def place(points):
        return [(s(12 + x * 0.27), s(17 + y * 0.28)) for x, y in points]
    outline = (30, 30, 30, 255)
    fill = (246, 243, 234, 255)
    for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (1, 1), (-1, 1), (1, -1)):
        for poly in (KNIGHT, BASE):
            d.polygon([(x + dx * SS * 0.8, y + dy * SS * 0.8) for x, y in place(poly)], fill=outline)
    for poly in (KNIGHT, BASE):
        d.polygon(place(poly), fill=fill)
    ex, ey = place([(45, 35)])[0]
    d.ellipse([ex - s(1), ey - s(1), ex + s(1), ey + s(1)], fill=outline)
    finish(img, path)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    kovalenchess(sys.argv[1])


if __name__ == "__main__":
    main()

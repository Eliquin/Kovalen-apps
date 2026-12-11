#!/usr/bin/env python3
"""make_icon.py - Chess's icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

A white knight on a board of two wood colours, in a rounded square:
48x48, 32-bit BMP with alpha, drawn 4x larger and shrunk. Needs Pillow.
"""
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


def kovi(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(4), s(4), s(44), s(44)], radius=s(9), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (120, 190, 250, 255),
                                                 (70, 120, 210, 255)), shape))
    d = ImageDraw.Draw(img)

# The knight from chess/src/art.c (its 100x100 box), placed in the icon.
KNIGHT = [(26, 81), (74, 81), (72, 62), (70, 44), (64, 30), (56, 22), (50, 10), (46, 21),
          (38, 25), (28, 35), (18, 50), (18, 58), (24, 63), (32, 58), (40, 54), (46, 52),
          (36, 66), (28, 73)]
BASE = [(18, 94), (82, 94), (82, 86), (76, 80), (24, 80), (18, 86)]


def chess(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(4), s(4), s(44), s(44)], radius=s(8), fill=255)
    board = Image.new("RGBA", img.size, (236, 217, 182, 255))
    bd = ImageDraw.Draw(board)
    for row in range(4):
        for col in range(4):
            if (row + col) % 2:
                bd.rectangle([s(4 + col * 10), s(4 + row * 10), s(14 + col * 10) - 1,
                              s(14 + row * 10) - 1], fill=(174, 130, 94, 255))
    img.alpha_composite(masked(board, shape))
    d = ImageDraw.Draw(img)

    def place(points):
        return [(s(8 + x * 0.32), s(7 + y * 0.34)) for x, y in points]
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
    chess(sys.argv[1])


if __name__ == "__main__":
    main()

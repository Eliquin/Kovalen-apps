#!/usr/bin/env python3
"""make_icon.py - Space Invaders' icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

A cyan pixel alien over a green cannon on a night-sky rounded square:
48x48, 32-bit BMP with alpha, drawn 4x larger and shrunk (the same way
as video/make_icon.py). Needs Pillow.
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


def invaders(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(5), s(5), s(43), s(43)], radius=s(9), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (40, 36, 72, 255),
                                                 (14, 12, 28, 255)), shape))
    d = ImageDraw.Draw(img)
    # Stars.
    for x, y in [(11, 11), (36, 9), (30, 23), (9, 26), (39, 30)]:
        d.ellipse([s(x - 0.6), s(y - 0.6), s(x + 0.6), s(y + 0.6)], fill=(200, 200, 230, 255))
    # The alien: a classic pixel crab, 11x8 pixels of 2 icon units each.
    alien = ["  X     X  ",
             "   X   X   ",
             "  XXXXXXX  ",
             " XX XXX XX ",
             "XXXXXXXXXXX",
             "X XXXXXXX X",
             "X X     X X",
             "   XX XX   "]
    x0, y0, px = 13, 10, 2
    for row, line in enumerate(alien):
        for col, ch in enumerate(line):
            if ch == "X":
                d.rectangle([s(x0 + col * px), s(y0 + row * px),
                             s(x0 + (col + 1) * px) - 1, s(y0 + (row + 1) * px) - 1],
                            fill=(120, 230, 240, 255))
    # The shot and the cannon.
    d.rectangle([s(23.2), s(29), s(24.8), s(33)], fill=(255, 255, 255, 255))
    green = (90, 220, 90, 255)
    d.rectangle([s(16), s(38), s(32), s(41)], fill=green)
    d.rectangle([s(19), s(36), s(29), s(38)], fill=green)
    d.rectangle([s(22.5), s(34), s(25.5), s(36)], fill=green)
    finish(img, path)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    invaders(sys.argv[1])


if __name__ == "__main__":
    main()

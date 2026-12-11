#!/usr/bin/env python3
"""make_icon.py - Chomp's icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

A green one-eyed chomper after a row of dots, a purple ghost behind, on dark blue:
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


def chomp(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(4), s(4), s(44), s(44)], radius=s(9), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (30, 40, 110, 255),
                                                 (12, 14, 50, 255)), shape))
    d = ImageDraw.Draw(img)
    # The maze's edge.
    d.rounded_rectangle([s(7), s(7), s(41), s(41)], radius=s(6), outline=(70, 110, 255, 255),
                        width=s(1.5))
    # The chomper, mouth open to the right, and its dots.
    d.pieslice([s(9), s(17), s(25), s(33)], 35, 325, fill=(110, 220, 90, 255))
    d.ellipse([s(15), s(19.5), s(18.5), s(23)], fill=(255, 255, 255, 255))
    d.ellipse([s(16.3), s(20.5), s(18), s(22.3)], fill=(20, 30, 20, 255))
    for x in (29, 35):
        d.ellipse([s(x - 1.5), s(23.5), s(x + 1.5), s(26.5)], fill=(255, 240, 210, 255))
    # A ghost in the corner.
    gx, gy = 31, 10
    d.pieslice([s(gx), s(gy), s(gx + 9), s(gy + 9)], 180, 360, fill=(170, 90, 230, 255))
    d.rectangle([s(gx), s(gy + 4.5), s(gx + 9), s(gy + 10)], fill=(170, 90, 230, 255))
    for k in range(3):
        d.polygon([(s(gx + 3 * k), s(gy + 10)), (s(gx + 3 * k + 1.5), s(gy + 11.5)),
                   (s(gx + 3 * k + 3), s(gy + 10))], fill=(170, 90, 230, 255))
    for ex in (gx + 2, gx + 5.5):
        d.ellipse([s(ex), s(gy + 3), s(ex + 2), s(gy + 5.5)], fill=(255, 255, 255, 255))
    finish(img, path)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    chomp(sys.argv[1])


if __name__ == "__main__":
    main()

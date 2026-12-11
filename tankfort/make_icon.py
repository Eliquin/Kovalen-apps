#!/usr/bin/env python3
"""make_icon.py - Tank Fort's icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

A green tank facing up beside a blue crystal beacon, behind a brick wall,
on a dark rounded square: 48x48, 32-bit BMP with alpha, drawn 4x larger
and shrunk (the same way as video/make_icon.py). Needs Pillow.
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


def tankfort(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(4), s(4), s(44), s(44)], radius=s(9), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (60, 66, 84, 255),
                                                 (24, 26, 36, 255)), shape))
    d = ImageDraw.Draw(img)
    # A brick wall along the bottom.
    brick, mortar = (180, 84, 46, 255), (210, 196, 176, 255)
    d.rectangle([s(5), s(34), s(43), s(43)], fill=mortar)
    for row in range(3):
        y0 = 34 + row * 3
        off = 0 if row % 2 == 0 else 3
        for x in range(5 - off, 44, 6):
            d.rectangle([s(max(x, 5)), s(y0), s(min(x + 5, 43)) - 1, s(y0 + 2.4)], fill=brick)
    # The tank: treads, hull, turret, gun.
    tread, hull, light, dark = (30, 70, 50, 255), (70, 190, 120, 255), (170, 250, 190, 255), (30, 90, 60, 255)
    d.rectangle([s(8), s(14), s(13), s(33)], fill=tread)
    d.rectangle([s(25), s(14), s(30), s(33)], fill=tread)
    for y in range(15, 33, 3):
        d.rectangle([s(8), s(y), s(13), s(y + 0.8)], fill=(90, 140, 110, 255))
        d.rectangle([s(25), s(y), s(30), s(y + 0.8)], fill=(90, 140, 110, 255))
    d.rectangle([s(13), s(16), s(25), s(32)], fill=hull)
    d.rectangle([s(13), s(16), s(25), s(17)], fill=light)
    d.rectangle([s(15), s(20), s(23), s(28)], fill=dark)
    d.rectangle([s(17), s(22), s(21), s(26)], fill=(255, 224, 96, 255))
    d.rectangle([s(17.5), s(6), s(20.5), s(21)], fill=(200, 240, 210, 255))
    # The beacon: a crystal on a stand.
    d.polygon([(s(37), s(14)), (s(42), s(21)), (s(37), s(28)), (s(32), s(21))],
              fill=(110, 220, 255, 255))
    d.polygon([(s(37), s(14)), (s(37), s(28)), (s(32), s(21))], fill=(170, 240, 255, 255))
    d.polygon([(s(33), s(33)), (s(35), s(29)), (s(39), s(29)), (s(41), s(33))],
              fill=(150, 140, 130, 255))
    finish(img, path)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    tankfort(sys.argv[1])


if __name__ == "__main__":
    main()

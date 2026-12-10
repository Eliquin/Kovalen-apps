#!/usr/bin/env python3
"""make_icon.py - Snake's icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

A green snake winding across a dark rounded square towards a red apple:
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


def snake(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(5), s(5), s(43), s(43)], radius=s(9), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (60, 66, 80, 255),
                                                 (28, 30, 38, 255)), shape))
    d = ImageDraw.Draw(img)
    green = (90, 210, 90, 255)
    # The body: a path of square-ish segments on a grid, like the game.
    path_cells = [(12, 33), (12, 27), (12, 21), (18, 21), (24, 21), (24, 15), (30, 15)]
    for (x0, y0), (x1, y1) in zip(path_cells, path_cells[1:]):
        d.line([(s(x0), s(y0)), (s(x1), s(y1))], fill=green, width=s(5))
    for x, y in path_cells:
        d.rounded_rectangle([s(x - 2.5), s(y - 2.5), s(x + 2.5), s(y + 2.5)], radius=s(1),
                            fill=green)
    hx, hy = path_cells[-1]
    d.rounded_rectangle([s(hx - 3), s(hy - 3), s(hx + 3), s(hy + 3)], radius=s(1.5),
                        fill=(140, 240, 120, 255))
    d.ellipse([s(hx + 0.5), s(hy - 2), s(hx + 2), s(hy - 0.5)], fill=(20, 20, 20, 255))
    # The apple.
    d.ellipse([s(31), s(29), s(39), s(37)], fill=(230, 60, 60, 255))
    d.line([(s(35), s(29)), (s(36), s(26.5))], fill=(120, 80, 40, 255), width=s(1))
    finish(img, path)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    snake(sys.argv[1])


if __name__ == "__main__":
    main()

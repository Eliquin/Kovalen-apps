#!/usr/bin/env python3
"""make_icon.py - Breakout's icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

Rows of bricks, a ball and a paddle, on a dark rounded square:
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


def breakout(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(5), s(5), s(43), s(43)], radius=s(9), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (40, 52, 76, 255),
                                                 (16, 20, 30, 255)), shape))
    d = ImageDraw.Draw(img)
    # Three rows of bricks with a gap knocked out, the ball, the paddle.
    rows = [(225, 80, 200, 255), (90, 215, 90, 255), (90, 215, 90, 255)]
    for r, colour in enumerate(rows):
        for c in range(4):
            if (r, c) in ((2, 1), (1, 2)):
                continue
            x, y = 10 + c * 7.2, 11 + r * 4.5
            d.rectangle([s(x), s(y), s(x + 6.4), s(y + 3.6)], fill=colour)
    d.ellipse([s(27), s(27), s(31), s(31)], fill=(250, 220, 70, 255))
    d.line([(s(29), s(29)), (s(22), s(37))], fill=(250, 220, 70, 90), width=s(1))
    d.rounded_rectangle([s(14), s(36), s(30), s(39)], radius=s(1.5), fill=(70, 210, 230, 255))
    finish(img, path)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    breakout(sys.argv[1])


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""make_icon.py - 2048's icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

Four coloured tiles, three marked 2, 4 and 8, on a dark rounded square:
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


def g2048(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(4), s(4), s(44), s(44)], radius=s(9), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (70, 62, 56, 255),
                                                 (36, 32, 30, 255)), shape))
    d = ImageDraw.Draw(img)
    colours = [(238, 228, 218, 255), (242, 177, 121, 255), (246, 124, 95, 255),
               (237, 194, 46, 255)]
    for i, c in enumerate(colours):
        x0, y0 = 8 + (i % 2) * 17, 8 + (i // 2) * 17
        d.rounded_rectangle([s(x0), s(y0), s(x0 + 15), s(y0 + 15)], radius=s(2.5), fill=c)
    # A large digit on each of the first three tiles: 2, 4, 8.
    digits = {
        "2": ["111", "001", "111", "100", "111"], "4": ["101", "101", "111", "001", "001"],
        "8": ["111", "101", "111", "101", "111"],
    }
    px = 2
    for i, ch in enumerate("248"):
        ox, oy = 8 + (i % 2) * 17 + 4.5, 8 + (i // 2) * 17 + 2.5
        ink = (110, 96, 86, 255) if i == 0 else (255, 255, 255, 255)
        for row, bits in enumerate(digits[ch]):
            for col, b in enumerate(bits):
                if b == "1":
                    x, y = ox + col * px, oy + row * px
                    d.rectangle([s(x), s(y), s(x + px) - 1, s(y + px) - 1], fill=ink)
    finish(img, path)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    g2048(sys.argv[1])


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""make_icon.py - Kovi's Quest's icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

Kovi's hooded head (fox ears) over a sky-blue rounded square, a gem beside:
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


def kovi(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(4), s(4), s(44), s(44)], radius=s(9), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (120, 190, 250, 255),
                                                 (70, 120, 210, 255)), shape))
    d = ImageDraw.Draw(img)
    # Grass along the bottom.
    d.rectangle([s(5), s(36), s(43), s(43)], fill=(80, 170, 70, 255))
    hood = (235, 120, 40, 255)
    dark = (60, 40, 30, 255)
    # Ears, the hood, the face.
    d.polygon([(s(12), s(16)), (s(15), s(5)), (s(20), s(13))], fill=hood)
    d.polygon([(s(28), s(13)), (s(33), s(5)), (s(36), s(16))], fill=hood)
    d.polygon([(s(14), s(14)), (s(15), s(8)), (s(18), s(13))], fill=(255, 210, 170, 255))
    d.polygon([(s(30), s(13)), (s(33), s(8)), (s(34), s(14))], fill=(255, 210, 170, 255))
    d.ellipse([s(10), s(10), s(38), s(38)], fill=hood)
    d.ellipse([s(15), s(17), s(33), s(35)], fill=(255, 224, 190, 255))
    d.ellipse([s(19), s(22), s(22), s(27)], fill=dark)
    d.ellipse([s(26), s(22), s(29), s(27)], fill=dark)
    d.arc([s(20), s(26), s(28), s(32)], 20, 160, fill=dark, width=s(1))
    # A gem.
    d.polygon([(s(39), s(30)), (s(42), s(33)), (s(39), s(38)), (s(36), s(33))],
              fill=(90, 240, 220, 255))
    finish(img, path)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    kovi(sys.argv[1])


if __name__ == "__main__":
    main()

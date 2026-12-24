#!/usr/bin/env python3
"""make_icon.py - WordCraft (command line)'s icon, icon.bmp in its app folder.

    make_icon.py OUT.bmp

A white page with lines of text and a blue prompt on a dark rounded square: 48x48, 32-bit BMP with alpha, drawn 4x larger and shrunk (the
same way as tcc/make_icon.py). Needs Pillow.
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

def icon(path):
    img = canvas()
    shape = Image.new("L", img.size, 0)
    ImageDraw.Draw(shape).rounded_rectangle([s(4), s(4), s(44), s(44)], radius=s(9), fill=255)
    img.alpha_composite(masked(vertical_gradient(img.size, (34, 40, 58, 255),
                                                 (14, 16, 26, 255)), shape))
    d = ImageDraw.Draw(img)
    # The page, its corner folded.
    d.polygon([(s(13), s(9)), (s(30), s(9)), (s(36), s(15)), (s(36), s(39)), (s(13), s(39))],
              fill=(244, 246, 250, 255))
    d.polygon([(s(30), s(9)), (s(30), s(15)), (s(36), s(15))], fill=(190, 198, 214, 255))
    # A heading and lines of text.
    d.rectangle([s(16), s(14), s(27), s(16)], fill=(60, 90, 170, 255))
    for y in (20, 24, 28):
        d.rectangle([s(16), s(y), s(33), s(y + 1.2)], fill=(120, 128, 146, 255))
    # A prompt at the foot: ">" and a cursor bar.
    d.line([s(16), s(31.5), s(19), s(33.5), s(16), s(35.5)], fill=(90, 170, 255, 255), width=s(1.6))
    d.rectangle([s(21), s(34.2), s(27), s(35.5)], fill=(90, 170, 255, 255))
    finish(img, path)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    icon(sys.argv[1])


if __name__ == "__main__":
    main()

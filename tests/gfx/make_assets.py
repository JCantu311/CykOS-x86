#!/usr/bin/env python3
"""Writes the reference images that /USR/BIN/TESTS/GFXTEST.BIN decodes.

The lossless files hold patterns that gfxtest computes itself (see pattern()
there); lossy JPEGs come with the pixels Pillow decodes from them (.rgb).
The files are committed, so building CykOS does not need Pillow; run this
again only to change them:  python3 tests/gfx/make_assets.py
"""
import os
import struct

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))


def pattern(x, y):
    """RGBA of the shared test pattern; gfxtest.c has the same formula."""
    return ((x * 7) & 255, (y * 11) & 255, (x * y) & 255, (x * 13 + y * 5) & 255)


def rgba_image(w, h):
    img = Image.new("RGBA", (w, h))
    img.putdata([pattern(x, y) for y in range(h) for x in range(w)])
    return img


def write_bmp(name, w, h, bpp, rows, palette=None, top_down=False, masks=None):
    """rows: one bytes object per row, top row first, unpadded."""
    stride = ((w * bpp + 31) // 32) * 4
    header_size = 108 if masks else 40
    pal = b"".join(bytes((b, g, r, 0)) for r, g, b in (palette or []))
    offset = 14 + header_size + len(pal)
    data = b""
    order = rows if top_down else list(reversed(rows))
    for row in order:
        data += row + b"\0" * (stride - len(row))
    compression = 3 if masks else 0
    info = struct.pack("<IiiHHIIiiII", header_size, w, -h if top_down else h, 1, bpp, compression,
                       len(data), 2835, 2835, len(palette or []), 0)
    if masks:
        info += struct.pack("<IIII", *masks) + b"BGRs" + b"\0" * 36 + b"\0" * 12
    head = b"BM" + struct.pack("<IHHI", offset + len(data), 0, 0, offset)
    with open(os.path.join(HERE, name), "wb") as f:
        f.write(head + info + pal + data)


def main():
    rgba_image(37, 23).save(os.path.join(HERE, "rgba.png"))

    # 8-bit palette with a transparent entry 0: index = (x + y) % 16.
    pal_img = Image.new("P", (16, 16))
    palette = []
    for i in range(16):
        palette += [i * 16, 255 - i * 16, (i * 37) & 255]
    pal_img.putpalette(palette + [0] * (768 - len(palette)))
    pal_img.putdata([(x + y) % 16 for y in range(16) for x in range(16)])
    pal_img.save(os.path.join(HERE, "palette.png"), transparency=0)

    # Interlaced RGB.
    rgba_image(33, 17).convert("RGB").save(os.path.join(HERE, "interlaced.png"), interlace=1)

    # 8-bit grey with alpha.
    ga = Image.new("LA", (20, 10))
    ga.putdata([((x * 12) & 255, (y * 25) & 255) for y in range(10) for x in range(20)])
    ga.save(os.path.join(HERE, "grey_alpha.png"))

    # Lossless WebP of the pattern.
    rgba_image(29, 19).save(os.path.join(HERE, "lossless.webp"), lossless=True)

    # JPEGs and the pixels Pillow decodes from them.
    photo = Image.new("RGB", (64, 48))
    photo.putdata([((x * 4) & 255, (y * 5) & 255, ((x + y) * 3) & 255) for y in range(48) for x in range(64)])
    for name, img, kwargs in [
        ("baseline.jpg", photo, {"quality": 90}),
        ("progressive.jpg", photo, {"quality": 80, "progressive": True, "subsampling": 0}),
        ("grey.jpg", photo.convert("L"), {"quality": 85}),
    ]:
        path = os.path.join(HERE, name)
        img.save(path, **kwargs)
        with open(path[:-4] + ".rgb", "wb") as f:
            f.write(Image.open(path).convert("RGB").tobytes())

    # CMYK JPEG: four blocks of known colours.
    cmyk = Image.new("CMYK", (32, 8))
    blocks = [(0, 0, 0, 0), (255, 0, 0, 0), (0, 0, 255, 0), (0, 0, 0, 128)]
    cmyk.putdata([blocks[x // 8] for y in range(8) for x in range(32)])
    cmyk.save(os.path.join(HERE, "cmyk.jpg"), quality=95)

    # A large photo-sized JPEG for timing.
    big = Image.new("RGB", (1920, 1080))
    big.putdata([((x // 8) & 255, (y // 4) & 255, ((x ^ y) // 16) & 255) for y in range(1080) for x in range(1920)])
    big.save(os.path.join(HERE, "big.jpg"), quality=85)

    # BMPs written by hand to cover the header variants.
    w, h = 13, 7
    write_bmp("rgb24.bmp", w, h, 24,
              [b"".join(bytes((pattern(x, y)[2], pattern(x, y)[1], pattern(x, y)[0])) for x in range(w))
               for y in range(h)])
    write_bmp("argb32.bmp", w, h, 32,
              [b"".join(bytes((p[2], p[1], p[0], p[3])) for p in (pattern(x, y) for x in range(w)))
               for y in range(h)], top_down=True, masks=(0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000))
    write_bmp("rgb565.bmp", w, h, 16,
              [b"".join(struct.pack("<H", ((x & 31) << 11) | ((y * 9 & 63) << 5) | ((x + y) & 31))
                        for x in range(w)) for y in range(h)], masks=(0xF800, 0x07E0, 0x001F, 0))
    pal8 = [(i, 255 - i, (i * 3) & 255) for i in range(256)]
    write_bmp("pal8.bmp", w, h, 8, [bytes(((x * 19 + y * 7) & 255) for x in range(w)) for y in range(h)],
              palette=pal8)
    mono_rows = []
    for y in range(h):
        bits = 0
        for x in range(16):
            bits = (bits << 1) | ((x + y) & 1 if x < w else 0)
        mono_rows.append(struct.pack(">H", bits))
    write_bmp("mono1.bmp", w, h, 1, mono_rows, palette=[(10, 20, 30), (200, 210, 220)])

    # Broken data.
    with open(os.path.join(HERE, "rgba.png"), "rb") as f:
        whole = f.read()
    with open(os.path.join(HERE, "truncated.png"), "wb") as f:
        f.write(whole[: len(whole) // 2])
    with open(os.path.join(HERE, "garbage.bin"), "wb") as f:
        f.write(bytes((i * 31 + 7) & 255 for i in range(500)))


if __name__ == "__main__":
    main()

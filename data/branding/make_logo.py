#!/usr/bin/env python3
"""Draws the CykOS logo from one description and writes every form of it.

The logo, after cykos-logo-reference.png (the original drawing): a thick
black C with a yellow, red and blue band across its left side, then an
outlined ">K<" on an arrow shaft that ends in a hollow arrowhead with "TECH"
at its base.

Outputs (all committed; run again only to change the logo):
  data/branding/cykos-logo.svg        colour vector version
  data/branding/cykos-logo.png        colour, 4x (788 x 384)
  data/branding/cykos-logo-mono.png   one-bit, 2x (the band as a pattern)
  data/branding/cykos-mark-16.png     one-bit 16 x 16 icon
  libcykgfx/src/logo_data.h           the one-bit 1x logo and the mark, packed
                                      for gfx_draw_cykos_logo/_mark
  src/kernel/logo_text.h              text-mode banner for the kernel
  src/installer/logo_text.inc         the same banner for the BIOS installer

Usage: python3 data/branding/make_logo.py
"""
import os

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

# Design space: 197 x 96, the size of the reference drawing.
W, H = 197, 96
YELLOW, RED, BLUE = (249, 220, 60), (224, 27, 36), (53, 132, 228)

# The C: a rounded ring with its right side cut away.
C_OUTER = (3, 1, 59, 95)        # x0, y0, x1, y1
C_RADIUS = 26
C_THICK = 9
C_OPEN = (31, 19, 60, 77)       # the opening, cut out of the ring
BAND = (1, 42, 13, 53)          # across the left stroke

# The outlined part, as a union of polygons.
SHAPES = [
    [(40, 28), (53, 28), (73, 45), (73, 49), (53, 66), (40, 66), (64, 47)],      # >
    [(64, 45), (154, 45), (154, 49), (64, 49)],                                  # shaft
    [(79, 28), (86, 28), (86, 66), (79, 66)],                                    # K stem
    [(86, 39), (92, 28), (100, 28), (89, 45), (86, 45)],                         # K upper arm
    [(86, 49), (89, 49), (98, 66), (91, 66), (86, 55)],                          # K lower leg
    [(119, 28), (130, 28), (110, 47), (130, 66), (119, 66), (98, 49), (98, 45)], # <
    [(145, 25), (194, 47), (145, 70), (153, 51), (153, 43)],                     # arrowhead
]

# "TECH" in a 3 x 5 pixel font, placed inside the arrowhead.
FONT = {
    "T": ["###", ".#.", ".#.", ".#.", ".#."],
    "E": ["###", "#..", "##.", "#..", "###"],
    "C": [".##", "#..", "#..", "#..", ".##"],
    "H": ["#.#", "#.#", "###", "#.#", "#.#"],
}
TECH_AT = (157, 45)

# The 14 x 14 mark for the bar's Home tab and small places: the C with its band
# (a checked, gray stretch of the stroke) and the arrow through it.
MARK = [
    "....######....",
    "..##########..",
    ".####....####.",
    "###...........",
    "###.......#...",
    "#.#........#..",
    ".#..##########",
    "#.#.##########",
    ".#.........#..",
    "###.......#...",
    "###...........",
    ".####....####.",
    "..##########..",
    "....######....",
]

# The 16 x 16 icon: the mark with a one-pixel margin.
ICON = ["." * 16] + ["." + row + "." for row in MARK] + ["." * 16]

# Text-mode banner (code page 437), drawn after the logo: the C in blocks
# with its band as coloured half blocks, ">K<" on the shaft and the arrow.
# Each row is (text, colours), a colour letter per character: w white,
# c cyan, R yellow-red-blue band (a lower half block, blue on red, under a
# yellow cell edge); spaces are gray.
def _banner():
    """Places each piece of the banner on a 7-row grid."""
    rows = [[" "] * 50 for _ in range(7)]
    cols = [[" "] * 50 for _ in range(7)]

    def put(r, c, text, colour):
        for i, ch in enumerate(text):
            rows[r][c + i] = ch
            cols[r][c + i] = colour

    # The C, with the band on the middle row.
    put(0, 3, "▄██████▄", "w")
    put(1, 2, "██▀    ▀██", "w")
    put(2, 2, "██", "w")
    put(3, 2, "▄▄", "R")
    put(4, 2, "██", "w")
    put(5, 2, "██▄    ▄██", "w")
    put(6, 3, "▀██████▀", "w")
    # The shaft, from the ">" to the arrowhead.
    put(3, 18, "═" * 21, "c")
    # ">" , "K" and "<".
    for r, c in ((1, 14), (2, 16)):
        put(r, c, "\\\\", "c")
        put(6 - r, c, "//", "c")
    put(3, 18, ">", "c")
    for r in (1, 2, 4, 5):
        put(r, 22, "|", "c")
    put(3, 22, "K", "c")
    put(1, 25, "//", "c")
    put(2, 24, "/", "c")
    put(4, 24, "\\", "c")
    put(5, 25, "\\\\", "c")
    for r, c in ((1, 31), (2, 29)):
        put(r, c, "//", "c")
        put(6 - r, c, "\\\\", "c")
    put(3, 28, "<", "c")
    # The arrowhead, with TECH inside it.
    for r in range(7):
        put(r, 39, "|", "c")
    for r, c in ((0, 40), (1, 42), (2, 44)):
        put(r, c, "\\", "c")
        put(6 - r, c, "/", "c")
    put(3, 41, "TECH", "w")
    put(3, 46, ">", "c")
    out = []
    for text, colour in zip(rows, cols):
        t = "".join(text).rstrip()
        out.append((t.encode("cp437").decode("latin1"), "".join(colour)[:len(t)]))
    return out


BANNER = _banner()



def scaled(points, s):
    return [(x * s, y * s) for x, y in points]


def draw_c(draw, s, ink, band):
    x0, y0, x1, y1 = C_OUTER
    t = C_THICK
    ring = Image.new("1", (W * s, H * s), 0)
    rd = ImageDraw.Draw(ring)
    rd.rounded_rectangle((x0 * s, y0 * s, x1 * s - 1, y1 * s - 1), C_RADIUS * s, fill=1)
    rd.rounded_rectangle(((x0 + t) * s, (y0 + t) * s, (x1 - t) * s - 1, (y1 - t) * s - 1),
                         (C_RADIUS - t) * s, fill=0)
    ox0, oy0, ox1, oy1 = C_OPEN
    rd.rectangle((ox0 * s, oy0 * s, ox1 * s, oy1 * s - 1), fill=0)
    draw.bitmap((0, 0), ring, fill=ink)
    band(draw, s)


def outline_shapes(img, s, ink, paper):
    """The union of SHAPES, outlined one design pixel thick, filled with paper."""
    mask = Image.new("1", (W * s, H * s), 0)
    md = ImageDraw.Draw(mask)
    for poly in SHAPES:
        md.polygon(scaled(poly, s), fill=1)
    inner = mask.copy()
    px, ip = mask.load(), inner.load()
    for y in range(H * s):
        for x in range(W * s):
            if px[x, y] and any(not (0 <= x + dx < W * s and 0 <= y + dy < H * s and px[x + dx, y + dy])
                                for dx in range(-s, s + 1) for dy in range(-s, s + 1)):
                ip[x, y] = 0
    d = ImageDraw.Draw(img)
    d.bitmap((0, 0), mask, fill=ink)
    d.bitmap((0, 0), inner, fill=paper)


def draw_tech(draw, s, ink):
    x, y = TECH_AT
    for ch in "TECH":
        for r, row in enumerate(FONT[ch]):
            for k, c in enumerate(row):
                if c == "#":
                    draw.rectangle(((x + k) * s, (y + r) * s, (x + k + 1) * s - 1, (y + r + 1) * s - 1), fill=ink)
        x += 4


def render(s, mono):
    img = Image.new("1" if mono else "RGB", (W * s, H * s), 1 if mono else (255, 255, 255))
    draw = ImageDraw.Draw(img)
    ink, paper = (0, 1) if mono else ((0, 0, 0), (255, 255, 255))

    def colour_band(d, s):
        x0, y0, x1, y1 = BAND
        h = (y1 - y0) / 3
        for i, c in enumerate((YELLOW, RED, BLUE)):
            d.rectangle((x0 * s, int((y0 + i * h) * s), x1 * s - 1, int((y0 + (i + 1) * h) * s) - 1), fill=c)
        d.rectangle((x0 * s, y0 * s, x1 * s - 1, y1 * s - 1), outline=ink, width=s)

    def mono_band(d, s):
        # White frame, 50% pattern inside: the colours become a gray.
        x0, y0, x1, y1 = BAND
        d.rectangle((x0 * s, y0 * s, x1 * s - 1, y1 * s - 1), fill=ink)
        d.rectangle(((x0 + 1) * s, (y0 + 1) * s, (x1 - 1) * s - 1, (y1 - 1) * s - 1), fill=paper)
        for y in range((y0 + 2) * s, (y1 - 2) * s):
            for x in range((x0 + 2) * s, (x1 - 2) * s):
                if (x // s + y // s) % 2 == 0:
                    d.point((x, y), fill=ink)

    draw_c(draw, s, ink, mono_band if mono else colour_band)
    outline_shapes(img, s, ink, paper)
    draw_tech(draw, s, ink)
    return img


def svg():
    out = ['<?xml version="1.0" encoding="UTF-8"?>',
           f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="{W * 4}" height="{H * 4}">',
           '<title>CykOS</title>',
           f'<rect width="{W}" height="{H}" fill="#fff"/>']
    x0, y0, x1, y1 = C_OUTER
    t = C_THICK
    ox0, oy0, ox1, oy1 = C_OPEN
    out.append('<mask id="c"><rect width="100%" height="100%" fill="#fff"/>'
               f'<rect x="{x0 + t}" y="{y0 + t}" width="{x1 - x0 - 2 * t}" height="{y1 - y0 - 2 * t}" '
               f'rx="{C_RADIUS - t}" fill="#000"/>'
               f'<rect x="{ox0}" y="{oy0}" width="{ox1 - ox0 + 1}" height="{oy1 - oy0}" fill="#000"/></mask>')
    out.append(f'<rect x="{x0}" y="{y0}" width="{x1 - x0}" height="{y1 - y0}" rx="{C_RADIUS}" mask="url(#c)"/>')
    bx0, by0, bx1, by1 = BAND
    h = (by1 - by0) / 3
    for i, c in enumerate((YELLOW, RED, BLUE)):
        out.append(f'<rect x="{bx0}" y="{by0 + i * h:.3f}" width="{bx1 - bx0}" height="{h:.3f}" '
                   f'fill="#{c[0]:02x}{c[1]:02x}{c[2]:02x}"/>')
    out.append(f'<rect x="{bx0 + 0.5}" y="{by0 + 0.5}" width="{bx1 - bx0 - 1}" height="{by1 - by0 - 1}" '
               'fill="none" stroke="#000"/>')
    # Outline of the union: every shape stroked, then every shape filled.
    polys = [" ".join(f"{x},{y}" for x, y in p) for p in SHAPES]
    out.append('<g stroke="#000" stroke-width="2" stroke-linejoin="miter" fill="#000">')
    out += [f'<polygon points="{p}"/>' for p in polys]
    out.append('</g><g fill="#fff">')
    out += [f'<polygon points="{p}"/>' for p in polys]
    out.append('</g><g fill="#000">')
    x, y = TECH_AT
    for ch in "TECH":
        for r, row in enumerate(FONT[ch]):
            for k, c in enumerate(row):
                if c == "#":
                    out.append(f'<rect x="{x + k}" y="{y + r}" width="1" height="1"/>')
        x += 4
    out.append('</g></svg>')
    return "\n".join(out) + "\n"


def pack_rows(rows):
    """Rows of booleans to bytes, eight pixels a byte, the high bit on the left."""
    data = []
    for row in rows:
        for i in range(0, len(row), 8):
            b = 0
            for k, on in enumerate(row[i:i + 8]):
                if on:
                    b |= 0x80 >> k
            data.append(b)
    return data


def c_array(name, data):
    lines = [f"static const unsigned char {name}[{len(data)}] = {{"]
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    lines.append("};")
    return "\n".join(lines)


def write(path, text, mode="w"):
    with open(os.path.join(ROOT, path), mode) as f:
        f.write(text)


def main():
    with open(os.path.join(HERE, "cykos-logo.svg"), "w") as f:
        f.write(svg())
    render(4, False).save(os.path.join(HERE, "cykos-logo.png"), optimize=True)
    render(2, True).save(os.path.join(HERE, "cykos-logo-mono.png"), optimize=True)
    icon = Image.new("1", (16, 16), 1)
    for y, row in enumerate(ICON):
        for x, c in enumerate(row):
            if c == "#":
                icon.putpixel((x, y), 0)
    icon.save(os.path.join(HERE, "cykos-mark-16.png"))

    logo = render(1, True)
    rows = [[logo.getpixel((x, y)) == 0 for x in range(W)] for y in range(H)]
    mark = [[c == "#" for c in row] for row in MARK]
    write("libcykgfx/src/logo_data.h",
          "/* Generated by data/branding/make_logo.py: do not edit. */\n\n"
          f"#define LOGO_W {W}\n#define LOGO_H {H}\n#define LOGO_STRIDE {(W + 7) // 8}\n"
          + c_array("logo_bits", pack_rows(rows)) + "\n\n"
          f"#define MARK_SIZE {len(MARK)}\n#define MARK_STRIDE {(len(MARK) + 7) // 8}\n"
          + c_array("mark_bits", pack_rows(mark)) + "\n")

    colours = {"w": 0x0F, "c": 0x0B, "Y": 0x7E, "R": 0x49, " ": 0x07}
    k_rows, a_rows = [], []
    for text, col in BANNER:
        col = col.ljust(len(text))
        k_rows.append("    { \"" + "".join(f"\\x{ord(c):02x}" for c in text) + "\", \""
                      + "".join(f"\\x{colours[c]:02x}" for c in col[:len(text)]) + "\" },")
        a_rows.append("    db " + ", ".join(str(ord(c)) for c in text) + ", 13, 10")
    write("src/kernel/logo_text.h",
          "/* Generated by data/branding/make_logo.py: do not edit.\n"
          " * The CykOS banner in code page 437: text and a VGA colour per character. */\n\n"
          "static const struct { const char* text; const char* colour; } logo_banner[] = {\n"
          + "\n".join(k_rows) + "\n};\n")
    write("src/installer/logo_text.inc",
          "; Generated by data/branding/make_logo.py: do not edit.\n"
          "; The CykOS banner in code page 437, ending in a zero byte.\n"
          "logo_banner:\n" + "\n".join(a_rows) + "\n    db 0\n")


if __name__ == "__main__":
    main()

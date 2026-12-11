#!/usr/bin/env python3
"""Draws the cykchess pieces, one-bit, from simple shapes, at several sizes,
and writes desktop/chess/pieces_data.h. Each piece has a body (its
silhouette) and detail lines. A white piece is drawn as its body in white
with a black outline and black details; a black piece as its body in black
with white details. Run again only to change the pieces:
    python3 desktop/chess/make_pieces.py [--preview FILE.png]
"""
import os
import sys

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
SIZES = [24, 32, 40, 48, 64, 80]

# Shapes in a unit square, y down. Each is ("poly", points), ("ellipse",
# cx, cy, rx, ry) or ("rect", x0, y0, x1, y1); details are ("line", points).
BASE = [("rect", 0.20, 0.80, 0.80, 0.90)]

PIECES = {
    "pawn": (
        [("ellipse", 0.50, 0.28, 0.13, 0.13),
         ("ellipse", 0.50, 0.46, 0.17, 0.05),
         ("poly", [(0.40, 0.46), (0.60, 0.46), (0.70, 0.80), (0.30, 0.80)])] + BASE,
        [("line", [(0.26, 0.80), (0.74, 0.80)])]),
    "knight": (
        [("poly", [(0.30, 0.80), (0.38, 0.62), (0.48, 0.52), (0.40, 0.50), (0.30, 0.58), (0.20, 0.56),
                   (0.16, 0.48), (0.30, 0.30), (0.40, 0.20), (0.42, 0.10), (0.50, 0.17), (0.58, 0.12),
                   (0.60, 0.20), (0.72, 0.32), (0.78, 0.52), (0.76, 0.80)])] + BASE,
        [("line", [(0.26, 0.80), (0.74, 0.80)]),
         ("dot", 0.44, 0.30),
         ("line", [(0.60, 0.28), (0.68, 0.48)])]),
    "bishop": (
        [("ellipse", 0.50, 0.12, 0.06, 0.06),
         ("ellipse", 0.50, 0.38, 0.17, 0.21),
         ("rect", 0.33, 0.56, 0.67, 0.63),
         ("poly", [(0.40, 0.60), (0.60, 0.60), (0.68, 0.80), (0.32, 0.80)])] + BASE,
        [("line", [(0.26, 0.80), (0.74, 0.80)]),
         ("line", [(0.36, 0.63), (0.64, 0.63)]),
         ("line", [(0.50, 0.30), (0.50, 0.44)]),
         ("line", [(0.44, 0.37), (0.56, 0.37)])]),
    "rook": (
        [("poly", [(0.22, 0.16), (0.32, 0.16), (0.32, 0.24), (0.44, 0.24), (0.44, 0.16), (0.56, 0.16),
                   (0.56, 0.24), (0.68, 0.24), (0.68, 0.16), (0.78, 0.16), (0.78, 0.36), (0.70, 0.40),
                   (0.70, 0.72), (0.76, 0.80), (0.24, 0.80), (0.30, 0.72), (0.30, 0.40), (0.22, 0.36)])] + BASE,
        [("line", [(0.26, 0.80), (0.74, 0.80)]),
         ("line", [(0.30, 0.40), (0.70, 0.40)]),
         ("line", [(0.30, 0.72), (0.70, 0.72)])]),
    "queen": (
        [("poly", [(0.16, 0.26), (0.32, 0.50), (0.33, 0.20), (0.44, 0.48), (0.50, 0.16), (0.56, 0.48),
                   (0.67, 0.20), (0.68, 0.50), (0.84, 0.26), (0.72, 0.70), (0.28, 0.70)]),
         ("ellipse", 0.16, 0.24, 0.05, 0.05), ("ellipse", 0.33, 0.18, 0.05, 0.05),
         ("ellipse", 0.50, 0.13, 0.05, 0.05), ("ellipse", 0.67, 0.18, 0.05, 0.05),
         ("ellipse", 0.84, 0.24, 0.05, 0.05),
         ("poly", [(0.28, 0.70), (0.72, 0.70), (0.76, 0.80), (0.24, 0.80)])] + BASE,
        [("line", [(0.26, 0.80), (0.74, 0.80)]),
         ("line", [(0.29, 0.70), (0.71, 0.70)])]),
    "king": (
        [("rect", 0.46, 0.05, 0.54, 0.30),
         ("rect", 0.38, 0.11, 0.62, 0.19),
         ("ellipse", 0.50, 0.38, 0.10, 0.09),
         ("ellipse", 0.32, 0.50, 0.15, 0.14), ("ellipse", 0.68, 0.50, 0.15, 0.14),
         ("poly", [(0.18, 0.52), (0.82, 0.52), (0.74, 0.72), (0.26, 0.72)]),
         ("poly", [(0.26, 0.72), (0.74, 0.72), (0.76, 0.80), (0.24, 0.80)])] + BASE,
        [("line", [(0.26, 0.80), (0.74, 0.80)]),
         ("line", [(0.27, 0.72), (0.73, 0.72)]),
         ("line", [(0.50, 0.40), (0.50, 0.66)])]),
}
ORDER = ["pawn", "knight", "bishop", "rook", "queen", "king"]  # PAWN = 1 ... KING = 6


def render(shapes, details, n):
    body = Image.new("1", (n, n), 0)
    d = ImageDraw.Draw(body)
    s = n - 1
    for sh in shapes:
        if sh[0] == "poly":
            d.polygon([(x * s, y * s) for x, y in sh[1]], fill=1)
        elif sh[0] == "ellipse":
            _, cx, cy, rx, ry = sh
            d.ellipse(((cx - rx) * s, (cy - ry) * s, (cx + rx) * s, (cy + ry) * s), fill=1)
        elif sh[0] == "rect":
            _, x0, y0, x1, y1 = sh
            d.rectangle((x0 * s, y0 * s, x1 * s, y1 * s), fill=1)
    detail = Image.new("1", (n, n), 0)
    dd = ImageDraw.Draw(detail)
    width = max(1, n // 32)
    for de in details:
        if de[0] == "line":
            dd.line([(x * s, y * s) for x, y in de[1]], fill=1, width=width)
        elif de[0] == "dot":
            r = max(1, n // 24)
            dd.ellipse((de[1] * s - r, de[2] * s - r, de[1] * s + r, de[2] * s + r), fill=1)
    # Details only inside the body, and not on its edge.
    bp, dp = body.load(), detail.load()
    for y in range(n):
        for x in range(n):
            if dp[x, y] and not inner(bp, x, y, n):
                dp[x, y] = 0
    return body, detail


def inner(px, x, y, n):
    return all(0 <= x + dx < n and 0 <= y + dy < n and px[x + dx, y + dy]
               for dx, dy in ((0, 0), (1, 0), (-1, 0), (0, 1), (0, -1)))


def pack(img, n):
    stride = (n + 7) // 8
    px = img.load()
    out = []
    for y in range(n):
        for b in range(stride):
            v = 0
            for k in range(8):
                x = b * 8 + k
                if x < n and px[x, y]:
                    v |= 0x80 >> k
            out.append(v)
    return out


def preview(path):
    """White and black pieces at every size, on white and on a gray pattern."""
    total_w = sum(n + 2 for n in SIZES) * 6 + 10 * (len(SIZES) + 1)
    img = Image.new("L", (total_w * 1 + 20, (max(SIZES) + 10) * 4), 255)
    y0 = 0
    for colour in ("white", "black"):
        for back in ("white", "pattern"):
            x0 = 10
            for n in SIZES:
                for name in ORDER:
                    body, detail = render(*PIECES[name], n)
                    bp, dp = body.load(), detail.load()
                    for y in range(n):
                        for x in range(n):
                            bg = 255 if back == "white" or (x + y) % 2 else 0
                            if bp[x, y]:
                                if colour == "white":
                                    v = 0 if not inner(bp, x, y, n) or dp[x, y] else 255
                                else:
                                    v = 255 if dp[x, y] else 0
                            else:
                                v = bg if back == "white" else (0 if (x0 + x + y0 + y) % 4 == 0 else 255)
                            img.putpixel((x0 + x, y0 + 5 + y), v)
                    x0 += n + 2
                x0 += 10
            y0 += max(SIZES) + 10
    img.save(path)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--preview":
        preview(sys.argv[2])
        return
    lines = ["/* Generated by desktop/chess/make_pieces.py: do not edit.",
             " * One-bit chess pieces: for each size, a body (silhouette) and detail",
             " * lines for PAWN ... KING, packed eight pixels a byte, the high bit on",
             " * the left, (size + 7) / 8 bytes a row. */", "",
             f"#define PIECE_SIZE_COUNT {len(SIZES)}",
             "static const int PIECE_SIZES[PIECE_SIZE_COUNT] = { " + ", ".join(map(str, SIZES)) + " };", ""]
    for n in SIZES:
        for kind in ("body", "detail"):
            data = []
            for name in ORDER:
                body, detail = render(*PIECES[name], n)
                data += pack(body if kind == "body" else detail, n)
            lines.append(f"static const unsigned char piece_{kind}_{n}[{len(data)}] = {{")
            for i in range(0, len(data), 16):
                lines.append("    " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
            lines.append("};")
    lines.append("static const unsigned char* const PIECE_BODY[PIECE_SIZE_COUNT] = { " +
                 ", ".join(f"piece_body_{n}" for n in SIZES) + " };")
    lines.append("static const unsigned char* const PIECE_DETAIL[PIECE_SIZE_COUNT] = { " +
                 ", ".join(f"piece_detail_{n}" for n in SIZES) + " };")
    with open(os.path.join(HERE, "pieces_data.h"), "w") as f:
        f.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main()

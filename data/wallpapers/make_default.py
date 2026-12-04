#!/usr/bin/env python3
"""Draws the CykOS wallpapers (1920x1080): default.jpg, a deep blue to violet
gradient with soft light bands, and the same design in other colours
(dusk.jpg, lagoon.jpg). The JPEGs are committed; run this again only to
change them:  python3 data/wallpapers/make_default.py
"""
import os

import numpy as np
from PIL import Image

W, H = 1920, 1080
HERE = os.path.dirname(os.path.abspath(__file__))


DESIGNS = {
    "default.jpg": ((18, 28, 58), (74, 46, 104),
                    [(90, 140, 220), (170, 120, 230), (60, 170, 200)]),
    "dusk.jpg": ((40, 22, 48), (120, 54, 52),
                 [(240, 150, 90), (220, 100, 120), (250, 200, 120)]),
    "lagoon.jpg": ((8, 40, 52), (16, 80, 78),
                   [(60, 200, 190), (120, 220, 160), (70, 150, 230)]),
}


def draw(name, top, bottom, colours):
    y, x = np.mgrid[0:H, 0:W].astype(np.float64)
    u, v = x / W, y / H
    top = np.array(top, float)
    bottom = np.array(bottom, float)
    t = np.clip(v * 0.85 + u * 0.25, 0, 1)[..., None]
    img = top * (1 - t) + bottom * t
    # Soft diagonal light bands.
    for (phase, width, strength), colour in zip([(0.35, 0.10, 0.55), (0.55, 0.06, 0.40), (0.72, 0.14, 0.30)],
                                                colours):
        centre = phase + 0.12 * np.sin(u * 3.1 + phase * 7.0) - 0.45 * u
        d = (v - centre) / width
        glow = np.exp(-d * d)[..., None] * strength
        img = img * (1 - glow) + np.array(colour, float) * glow
    # Vignette and a little noise against banding.
    r = np.hypot(u - 0.5, (v - 0.5) * H / W)
    img *= (1.0 - 0.35 * r * r)[..., None]
    img += np.random.default_rng(7).normal(0, 1.2, img.shape)
    out = Image.fromarray(np.clip(img, 0, 255).astype(np.uint8), "RGB")
    out.save(os.path.join(HERE, name), quality=88, optimize=True)


def main():
    for name, (top, bottom, colours) in DESIGNS.items():
        draw(name, top, bottom, colours)


if __name__ == "__main__":
    main()

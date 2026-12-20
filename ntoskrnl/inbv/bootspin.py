#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Regenerate resources/bootspin.ttf with Python 3 and fontTools 4.69.1."""

from math import cos, sin, sqrt, tau
from pathlib import Path

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

EM = 2048
FRAMES = 120


def circle(pen, cx, cy, radius):
    # Intersections of adjacent tangents. TrueType implies the on-curve
    # midpoint of each pair, including the pair across the contour seam.
    points = []
    scale = 1 / cos(tau / 24)
    for i in range(12):
        angle = -(i + 0.5) * tau / 12
        points.append((round(cx + radius * scale * cos(angle)),
                       round(cy + radius * scale * sin(angle))))
    pen.qCurveTo(*points, None)
    pen.closePath()


def frame(index):
    pen = TTGlyphPen(None)
    for dot in range(6):
        t = (index - 7 * dot) % FRAMES
        if not t:
            continue
        phase = tau * t / FRAMES
        angle = phase + 0.5 * sin(phase)
        # Ease the area down to zero at the bottom of the orbit.
        fade = min(t, FRAMES - t, 7) / 7
        radius = 70 * fade * sqrt(3 - 2 * fade)
        circle(pen, 1024 - 920 * sin(angle), 1024 - 920 * cos(angle), radius)
    return pen.glyph()


def main():
    glyphs = {".notdef": TTGlyphPen(None).glyph()}
    glyphs.update((f"frame{i}", frame(i)) for i in range(FRAMES))
    # The last two code points in E052..E0CB wrap to the first two frames.
    cmap = {0xE052 + i: f"frame{i % FRAMES}" for i in range(FRAMES + 2)}

    builder = FontBuilder(EM, isTTF=True)
    builder.setupGlyphOrder(list(glyphs))
    builder.setupCharacterMap(cmap)
    builder.setupGlyf(glyphs)
    builder.setupHorizontalMetrics({
        name: (EM, getattr(glyph, "xMin", 0)) for name, glyph in glyphs.items()
    })
    builder.setupHorizontalHeader(ascent=EM, descent=0)
    builder.setupNameTable({
        "familyName": "ReactOS Boot Spinner",
        "styleName": "Regular",
        "uniqueFontIdentifier": "ReactOS Boot Spinner Regular 1.0",
        "fullName": "ReactOS Boot Spinner Regular",
        "psName": "ReactOSBootSpinner-Regular",
        "version": "Version 1.000",
        "licenseDescription": "GPL-2.0-or-later",
        "licenseInfoURL": "https://spdx.org/licenses/GPL-2.0-or-later.html",
    })
    builder.setupOS2(sTypoAscender=EM, sTypoDescender=0, usWinAscent=EM,
                     usWinDescent=0, fsType=0, fsSelection=0x40)
    builder.setupPost(keepGlyphNames=False)
    builder.setupMaxp()
    builder.font["head"].created = builder.font["head"].modified = 3786912000
    builder.font.recalcTimestamp = False
    builder.save(Path(__file__).with_name("resources") / "bootspin.ttf")


if __name__ == "__main__":
    main()

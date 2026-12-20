#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Regenerate resources/bootspin.ttf with Python 3 and fontTools 4.69.1."""

from math import cos, sin, tau
from pathlib import Path

from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

EM = 2048
FRAMES = 120
LAP = 40
DELAY = 8
FADE = 8


def opacity(step):
    # Smoothstep in display space, stored as linear alpha for compositing.
    t = step / FADE
    value = t * t * (3 - 2 * t)
    if value <= 0.04045:
        return value / 12.92
    return ((value + 0.055) / 1.055) ** 2.4


def circle(pen, position):
    # Integrate 1 + 0.732 cos(phase)^3 to limit crowding near the top
    # while keeping velocity and acceleration continuous between laps.
    phase = tau * position / LAP
    angle = phase + 0.549 * sin(phase) + 0.061 * sin(3 * phase)
    cx = round(EM / 2 - 840 * sin(angle))
    cy = round(EM / 2 - 840 * cos(angle))

    # Adjacent tangent intersections imply the on-curve midpoints.
    points = []
    radius = 108 / cos(tau / 32)
    for i in range(16):
        angle = -(i + 0.5) * tau / 16
        points.append((cx + round(radius * cos(angle)),
                       cy + round(radius * sin(angle))))
    pen.qCurveTo(*points, None)
    pen.closePath()


def frame(index):
    pen = TTGlyphPen(None)
    layers = []
    for dot in range(5):
        age = index - DELAY * dot
        if not 0 < age < 2 * LAP:
            continue

        position = age % LAP
        step = min(age, 2 * LAP - age, FADE)
        layers.append((f"dot{position}", step))
        if opacity(step) >= 0.5:
            circle(pen, position)
    return pen.glyph(), layers


def main():
    glyphs = {".notdef": TTGlyphPen(None).glyph()}
    colors = {}
    for i in range(FRAMES):
        name = f"frame{i}"
        glyphs[name], layers = frame(i)
        if layers:
            colors[name] = layers

    for position in range(LAP):
        pen = TTGlyphPen(None)
        circle(pen, position)
        glyphs[f"dot{position}"] = pen.glyph()

    # The last two code points in E052..E0CB wrap to the first two frames.
    cmap = {0xE052 + i: f"frame{i % FRAMES}" for i in range(FRAMES + 2)}

    builder = FontBuilder(EM, isTTF=True)
    builder.setupGlyphOrder(list(glyphs))
    builder.setupCharacterMap(cmap)
    builder.setupGlyf(glyphs)
    builder.setupCOLR(colors, version=0)
    builder.setupCPAL([[(1, 1, 1, opacity(i)) for i in range(FADE + 1)]])
    builder.setupHorizontalMetrics({
        name: (EM, getattr(glyph, "xMin", 0)) for name, glyph in glyphs.items()
    })
    builder.setupHorizontalHeader(ascent=EM, descent=0)
    builder.setupNameTable({
        "familyName": "ReactOS Boot Spinner",
        "styleName": "Regular",
        "uniqueFontIdentifier": "ReactOS Boot Spinner Regular 2.0",
        "fullName": "ReactOS Boot Spinner Regular",
        "psName": "ReactOSBootSpinner-Regular",
        "version": "Version 2.000",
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

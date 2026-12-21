# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate the ReactOS Sky style as vertical, nine-slice DIB strips."""
from pathlib import Path
from struct import pack
import sys

source = Path(__file__).parent
output = Path(sys.argv[1])
rc = (source / "aero.rc.in").read_text(encoding="utf-8")
ini = (source / "aero.ini").read_text(encoding="utf-8")
white = 0xffffff
key = 0xff00ff


def mix(a, b, amount):
    amount = min(255, max(0, amount))
    return sum(((((a >> k) & 255) * (255 - amount) +
                 ((b >> k) & 255) * amount + 127) // 255) << k for k in (0, 8, 16))


def glyph(kind, x, y, state):
    if kind == "close":
        return abs(abs(x) - abs(y)) <= 1 and max(abs(x), abs(y)) <= 5
    if kind == "min":
        return -4 <= x <= 4 and 2 <= y <= 3
    if kind == "max":
        return max(abs(x), abs(y)) == 5 or (abs(x) <= 5 and y == -4)
    if kind == "restore":
        return max(abs(x + 1), abs(y - 1)) == 3 or (
            (x >= 2 or y <= -2) and max(abs(x - 1), abs(y + 1)) == 3)
    if kind in ("arrow", "combo"):
        direction = 1 if kind == "combo" else state // 4
        if direction >= 2:
            x, y = y, x
        if direction & 1:
            y = -y
        return -2 <= y <= 1 and abs(x) <= y + 2
    if kind == "check":
        return (state // 4 == 1 and -4 <= x <= 4 and abs(y - 3 + abs(x + 1)) <= 1 or
                state // 4 == 2 and abs(x) <= 3 and abs(y) <= 1)
    if kind == "radio":
        return state >= 4 and x * x + y * y <= 9
    return False


def pixel(kind, w, h, x, y, state):
    dx, dy = min(x, w - x - 1), min(y, h - y - 1)
    t = y * 255 // (h - 1)
    mode = state % 4
    title = kind in ("caption", "edge")
    icon = kind in ("min", "max", "restore", "close")
    bar = kind in ("task", "start", "band")
    if title:
        base = 0x76b8ec if state == 0 else 0xc6d7e4
    elif icon:
        base = 0xd53b29 if kind == "close" else 0x247ec3
        if state >= 4:
            base = mix(base, 0xc5d7e2, 74)
    elif bar:
        base = 0x163e6a if kind == "task" else 0x1868a9
    else:
        base = 0xcee2f3 if kind.startswith("thumb") else 0xe2ebf3
        if kind == "tab" and state == 2:
            base = 0xfaffff
        if kind == "button" and state == 4:
            base = 0xb2dfff
    if not title:
        if mode == 1:
            base = mix(base, 0xff6841 if kind == "close" else 0x50cdff, 140)
        elif mode == 2:
            base = mix(base, 0x123657, 76)
        elif mode == 3:
            base = mix(base, 0xdee6eb, 165)

    radius = 0 if kind in ("edge", "task", "track") else 4
    if kind == "caption" and y > h // 2:
        radius = 0
    if kind == "radio":
        radius = w // 2
    d = max(0, radius - dx) ** 2 + max(0, radius - dy) ** 2
    if d > radius * radius + 1:
        return key
    rim = mix(base, 0x082d50, 132 if mode != 1 else 90)
    if min(dx, dy) == 0 or (radius and d > (radius - 1) ** 2):
        return rim
    if min(dx, dy) == 1:
        return mix(base, white, 166 if dy == y else 82)
    if glyph(kind, x - w // 2, y - h // 2, state):
        return white if icon else 0x14466b
    if kind == "track":
        return 0xf3f8fc
    # A sharp reflection over a wider, softer bloom near the glass lip.
    shine = 136 - t // 2 if t < 114 else (t - 114) * 2 // 5
    if mode == 2 and not title:
        shine //= 3
    if kind == "edge":
        shine = 52
    if kind == "task":
        shine //= 2
    if icon and mode == 1:
        shine += max(0, 80 - abs(x - w // 2) * 7 - dy * 4)
    return mix(base, white, shine)


def strip(kind, size, count, parts, margins="4, 4, 4, 4", extra=""):
    global rc, ini
    w, h = size
    data = bytearray()
    for row in reversed(range(count * h)):
        state, y = divmod(row, h)
        for x in range(w):
            color = pixel(kind, w, h, x, y, state)
            data += color.to_bytes(3, "little")
        data += bytes((-w * 3) % 4)
    header = pack("<2sIHHI", b"BM", 54 + len(data), 0, 0, 54)
    header += pack("<IiiHHIIiiII", 40, w, h * count, 1, 24, 0, len(data), 0, 0, 0, 0)
    (output / (kind + ".bmp")).write_bytes(header + data)
    rc += f'{kind.upper()}_BMP BITMAP "{kind}.bmp"\n'
    for part in parts.split():
        sizing = "Stretch" if margins else "TrueSize"
        ini += f"""
[{part}]
BgType = ImageFile
ImageFile = {kind}.bmp
ImageLayout = Vertical
ImageCount = {count}
SizingMargins = {margins or "0, 0, 0, 0"}
SizingType = {sizing}
Transparent = True
TransparentColor = 255 0 255
ContentMargins = 3, 3, 2, 2
{extra}
"""


strip("caption", (72, 28), 2, "Window.Caption Window.MaxCaption Window.MinCaption "
      "Window.SmallCaption Window.SmallMaxCaption Window.SmallMinCaption",
      "7, 7, 5, 4", "CaptionMargins = 4, 3, 0, 0")
strip("edge", (8, 8), 2, " ".join("Window." + size + "Frame" + side
      for size in ("", "Small") for side in ("Left", "Right", "Bottom")), "1, 1, 1, 1")
for name in ("Min", "Max", "Restore", "Close"):
    strip(name.lower(), (21, 19), 8, f"Window.{name}Button Window.Small{name}Button", "3, 3, 3, 3")
strip("button", (32, 24), 5, "Button.PushButton Header.HeaderItem", extra="TextColor = 16 43 66")
strip("tab", (32, 24), 5, "Tab.TabItem Tab.TabItemLeftEdge Tab.TabItemRightEdge Tab.TabItemBothEdge")
strip("radio", (13, 13), 8, "Button.RadioButton", None)
strip("check", (13, 13), 12, "Button.CheckBox", None)
strip("combo", (17, 17), 4, "ComboBox.DropDownButton")
strip("thumb", (17, 17), 4, "ScrollBar.ThumbBtnVert ScrollBar.ThumbBtnHorz")
strip("arrow", (17, 17), 16, "ScrollBar.ArrowBtn")
strip("track", (12, 12), 4, " ".join("ScrollBar." + side + "Track" + axis
      for side in ("Upper", "Lower") for axis in ("Horz", "Vert")))
strip("task", (32, 32), 1, " ".join("TaskBar.Background" + side
      for side in ("Bottom", "Top", "Left", "Right")), "1, 1, 5, 5")
# Explorer supplies the official ReactOS Start icon and localized label.
strip("start", (68, 28), 5, "Start::Button Start::Button.PushButton", extra="TextColor = 255 255 255")
strip("band", (32, 26), 6, "TaskBand::Toolbar.Button TaskBand::Toolbar.Group", extra="TextColor = 255 255 255")
(output / "sky.ini").write_bytes(ini.replace("\n", "\r\n").encode("utf-16le"))
(output / "aero.rc").write_text(rc, encoding="ascii")

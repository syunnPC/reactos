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


def split(colors, t):
    top, mid, low, bottom = colors
    return mix(top, mid, 2 * t) if t < 128 else mix(low, bottom, 2 * t - 255)


def rim(dx, dy, radius, border, light, fill):
    d = max(0, radius - dx) ** 2 + max(0, radius - dy) ** 2
    if d > radius ** 2 + 1:
        return key
    if min(dx, dy) == 0 or d > max(0, radius - 1) ** 2:
        return border
    if min(dx, dy) == 1 or d > max(0, radius - 2) ** 2:
        return light
    return fill


# Border and four gradient stops, in normal, hot, pressed and disabled order.
silver = [
    (0x707070, 0xf2f2f2, 0xebebeb, 0xdddddd, 0xcfcfcf),
    (0x3c7fb1, 0xeaf6fd, 0xd9f0fc, 0xbee6fd, 0xa7d9f5),
    (0x2c628b, 0xc4e5f6, 0x98d1ef, 0x80c5e9, 0x68b3db),
    (0xadb2b5, 0xf4f4f4, 0xeeeeee, 0xeaeaea, 0xe5e5e5),
]


def caption_button(kind, x, y, w, h, state):
    dx, dy = min(x, w - 1 - x), min(y, h - 1 - y)
    mode = state % 4
    close = kind == "close"
    colors = (0xeea596, 0xd86a58, 0xb52c18, 0xe25a34) if close else (
        0xcde7f6, 0xa7c9df, 0x749cb9, 0x99c8e6)
    if mode in (1, 2):
        colors = (0xffb299, 0xff5c44, 0xe32108, 0xff873f) if close else (
            0xa7edff, 0x40bff1, 0x087ebd, 0x61deff)
    fill = split(colors, y * 255 // (h - 1))
    if mode == 2:
        fill = mix(fill, 0x07192a, 94)
    if mode == 3 or state == 4:
        fill = mix(fill, 0xc1d3e0, 128 if close and state == 4 else 196)
    cx, cy = x - w // 2, y - h // 2
    if glyph(kind, cx, cy, state):
        return 0xe0ebf2 if mode == 3 else white
    if any(glyph(kind, cx + u, cy + v, state) for u, v in
           ((0, -1), (0, 1), (-1, 0), (1, 0))):
        return mix(fill, 0x071425, 115 if mode == 3 else 190)
    if not close and mode == 0:
        # Separate ramp for the smoked glass behind the caption glyphs.
        level = split((192, 147, 93, 153), y * 255 // (h - 1))
        fill = level * 0x010101 + 0x001a2e
    outer = (kind == "min" and x < 5) or (close and x >= w - 5)
    border = 0x72362b if close and state != 4 else 0x48657a
    return rim(dx, dy, 5 if outer and y >= h - 5 else 0, border,
               mix(fill, white, 138 if y < h // 2 else 67), fill)


def shell(kind, x, y, w, h, state):
    dx, dy = min(x, w - 1 - x), min(y, h - 1 - y)
    t = y * 255 // (h - 1)
    if kind == "task":
        if y < 2:
            return (0x112435, 0x95adbe)[y]
        level = 51 - t // 4 if t < 112 else 10 + (t - 112) // 9
        return level * 0x010101 + 0x001425
    if kind == "tray":
        if x < 2 and dy > 2:
            return (0x07192b, 0x738da4)[x]
        return key
    if kind == "desktop":
        fill = split((0x809aad, 0x5d7993, 0x2a4664, 0x456481), t)
        if state:
            fill = mix(fill, 0x77daff if state == 1 else 0x0d3866, 130)
        return rim(dx, dy, 0, 0x102b46, mix(fill, white, 110), fill)
    if kind == "band":
        if dx == 0:
            return key
        dx -= 1
    if kind == "notify" and state in (0, 3):
        return key
    hot = state in (1, 5)
    pressed = state in (2, 4, 5)
    start = kind == "start"
    if start:
        fill = split((0x729cca, 0x27537d, 0x051c3c, 0x0457a2), t)
    elif pressed:
        fill = split((0x77a2bd, 0x4b789d, 0x1e486d, 0x387baa), t)
    else:
        fill = split((0x59748d, 0x425d76, 0x243e59, 0x395873), t)
    # Elliptical pool of light at the lower lip of the glass.
    u = (2 * x - w + 1) * 128 // w
    bloom = max(0, 223 - u * u // 74 - (255 - t) ** 2 // 66)
    if not (hot or pressed or start):
        bloom //= 5
    if hot:
        fill = mix(fill, 0x17bfff, 61)
    if state == 2:
        fill = mix(fill, 0x00132f, 85)
    fill = mix(fill, 0x57edff, bloom)
    light = 0x98edff if hot else mix(fill, white, 116 if y < h // 2 else 55)
    return rim(dx, dy, h // 2 - 1 if start else 4, 0x06172b, light, fill)


def pixel(kind, w, h, x, y, state):
    if kind.endswith("_v"):
        return pixel(kind[:-2], h, w, y, x, state)
    dx, dy = min(x, w - x - 1), min(y, h - y - 1)
    t = y * 255 // (h - 1)
    mode = state % 4
    if kind in ("caption", "left", "right", "bottom"):
        # Constant channel differences identify the glass ramp to compose.c.
        level = (183 if state else 124) + (max(0, 42 - t // 3) if kind == "caption" else 0)
        fill = level * 0x010101 + (0x000b15 if state else 0x00283c)
        if kind == "caption":
            return rim(dx, y, 6, 0x40576b, 0xe2f5ff, fill)
        edge = {"left": x, "right": w - 1 - x, "bottom": h - 1 - y}[kind]
        return (0x40576b, 0xe2f5ff)[edge] if edge < 2 else fill
    if kind in ("min", "max", "restore", "close"):
        return caption_button(kind, x, y, w, h, state)
    if kind in ("task", "start", "band", "tray", "desktop", "notify"):
        return shell(kind, x, y, w, h, state)
    if kind == "sizer":
        return (0x122639, 0x7796ac, 0x33475c)[y]
    if kind == "chrome":
        return 0xb6c5dc if y == h - 1 else mix(0xf6f9fd, 0xe5edf8, t)
    if kind == "chunk":
        return split((0xccffd1, 0x65dd7c, 0x06b025, 0x61df6a), t)
    if kind == "track":
        return 0xdedede if dy == 0 else mix(0xf1f1f1, 0xfafafa, t)
    if kind == "tool":
        if state in (0, 3):
            return key
        return rim(dx, dy, 3, 0x99d1ff, white, mix(0xe5f3ff, 0xbde3ff, t))
    if kind == "tab" and state == 2:
        return white if y == h - 1 else rim(dx, y, 2, 0xabadb3, white, white)
    if glyph(kind, x - w // 2, y - h // 2, state):
        return (0x162839, 0x054e78, 0x003f69, 0x969696)[mode]
    border, *colors = silver[mode]
    if mode == 0 and kind != "button":
        border = 0xabadb3
        colors = (0xfcfdfe, 0xf1f4f7, 0xe5e9ee, 0xdce1e7)
    if kind == "button" and state == 4:
        border = 0x3c7fb1
    if kind in ("check", "radio"):
        if mode == 0:
            border = 0x707070
            colors = (0xd9d9d9, 0xf5f5f5, 0xf5f5f5, white)
        return rim(dx, dy, 6 if kind == "radio" else 0, border, white, split(colors, t))
    if kind == "header":
        return border if x == w - 1 or y == h - 1 else split(colors, t)
    if kind == "bar":
        return rim(dx, dy, 3, border, 0xe6e6e6, mix(0xcfcfcf, 0xf6f6f6, t))
    light = 0x83cafa if state == 4 and kind == "button" else white
    return rim(dx, dy, 3 if kind == "button" else 2, border, light, split(colors, t))


def strip(kind, size, count, parts, margins="4, 4, 4, 4", extra="", content="3, 3, 2, 2"):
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
ContentMargins = {content}
{extra}
"""


strip("caption", (72, 28), 2, "Window.Caption Window.MaxCaption Window.MinCaption "
      "Window.SmallCaption Window.SmallMaxCaption Window.SmallMinCaption", "7, 7, 3, 2")
for side in ("Left", "Right", "Bottom"):
    strip(side.lower(), (6, 6), 2, f"Window.Frame{side} Window.SmallFrame{side}", "2, 2, 2, 2")
for name in ("Min", "Max", "Restore", "Close"):
    width = 45 if name == "Close" else 27
    parts = f"Window.{name}Button" + (" Window.SmallCloseButton" if name == "Close" else "")
    strip(name.lower(), (width, 20), 8, parts, "5, 5, 3, 5",
          "CaptionMargins = 0, 2, 1, 4")

strip("button", (32, 24), 5, "Button.PushButton", extra="TextColor = 0 0 0")
strip("header", (22, 22), 3, "Header.HeaderItem Header.HeaderItemLeft Header.HeaderItemRight",
      "1, 1, 2, 2")
strip("tab", (32, 24), 5, " ".join("Tab." + prefix + "TabItem" + suffix
      for prefix in ("", "Top") for suffix in ("", "LeftEdge", "RightEdge", "BothEdge")))
strip("radio", (13, 13), 8, "Button.RadioButton", None)
strip("check", (13, 13), 12, "Button.CheckBox", None)
strip("combo", (17, 17), 4, "ComboBox.DropDownButton")
strip("arrow", (17, 17), 16, "ScrollBar.ArrowBtn")
for axis, suffix in (("Horz", ""), ("Vert", "_v")):
    progress = "Vert" if suffix else ""
    strip("thumb" + suffix, (17, 17), 4, "ScrollBar.ThumbBtn" + axis)
    strip("track" + suffix, (12, 12), 4, f"ScrollBar.UpperTrack{axis} ScrollBar.LowerTrack{axis}")
    strip("bar" + suffix, (16, 16), 1, "Progress.Bar" + progress, content="1, 1, 1, 1")
    strip("chunk" + suffix, (16, 16), 1, "Progress.Chunk" + progress, "0, 0, 0, 0")

strip("chrome", (16, 24), 1, "Rebar Rebar.Band Toolbar Menu.MenuBarItem", "0, 0, 1, 1")
strip("tool", (22, 22), 6, "Toolbar.Button Toolbar.DropDownButton Toolbar.SplitButton "
      "Toolbar.SplitButtonDropDown Menu.MenuItem ListView.ListItem")
shadow = """TextColor = 255 255 255
TextShadowType = Single
TextShadowColor = 0 16 32
TextShadowOffset = 0, 1"""
strip("task", (24, 32), 1, "TaskBar TaskBar.BackgroundBottom TaskBar.BackgroundTop "
      "TaskBand StartPanel StartPanelPriv StartPanel.UserPane "
      "StartPanel.PlacesList StartPanel.Logoff", "0, 0, 3, 1", shadow)
strip("task_v", (32, 24), 1, "TaskBar.BackgroundLeft TaskBar.BackgroundRight", "3, 1, 0, 0")
strip("sizer", (8, 3), 1, "TaskBar.SizingBarBottom TaskBar.SizingBarTop", "0, 0, 1, 1")
strip("sizer_v", (3, 8), 1, "TaskBar.SizingBarLeft TaskBar.SizingBarRight", "1, 1, 0, 0")
# Explorer supplies the official ReactOS icon and localized Start label.
strip("start", (72, 30), 5, "Start Start::Button Start::Button.PushButton",
      "16, 16, 4, 4", shadow, "9, 11, 2, 2")
strip("band", (64, 28), 6, "TaskBand::Toolbar TaskBand::Toolbar.Button TaskBand::Toolbar.DropDownButton "
      "TaskBand.FlashButton TaskBand.FlashButtonGroupMenu", "6, 6, 4, 4", shadow, "3, 3, 0, 0")
strip("notify", (24, 24), 6, "TaskBar::Toolbar TaskBar::Toolbar.Button "
      "TrayNotify::Toolbar TrayNotify::Toolbar.Button", extra=shadow, content="1, 1, 1, 1")
strip("tray", (10, 12), 1, "TrayNotify TrayNotify.Background TrayNotifyHoriz::TrayNotify "
      "TrayNotifyHoriz::TrayNotify.Background", "2, 0, 3, 3", content="5, 0, 0, 0")
strip("tray_v", (12, 10), 1, "TrayNotifyVert::TrayNotify TrayNotifyVert::TrayNotify.Background",
      "3, 3, 2, 0", content="0, 0, 5, 0")
# A dedicated Show Desktop theme uses part zero, with no PushButton part.
strip("desktop", (15, 32), 3, "ShowDesktop ShowDesktop::Button", "2, 2, 2, 2")
strip("desktop_v", (32, 15), 3, "VerticalShowDesktop::Button", "2, 2, 2, 2")
(output / "sky.ini").write_bytes(ini.replace("\n", "\r\n").encode("utf-16le"))
(output / "aero.rc").write_text(rc, encoding="ascii")

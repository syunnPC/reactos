# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise a MinWin Win32 serial console: manager.py SERIAL_SOCKET [HMP_SOCKET]."""

from pathlib import Path
import re
import socket
import sys
import tempfile
import time


def command(line):
    for byte in (line + "\r").encode():
        console.sendall(bytes([byte]))
        time.sleep(0.005)
    output = bytearray()
    while not output.endswith(b"> "):
        block = console.recv(4096)
        if not block:
            raise EOFError(output)
        output.extend(block)
    return output.decode("utf-8", "replace").replace("\r", "")


def process(name):
    text = command("ps")
    rows = re.findall(r"^\s*(\d+) +(\d+) +\d+ +\d+ +\d+ +" + re.escape(name) + r" *$", text, re.M | re.I)
    assert len(rows) == 1, text
    return rows[0]


def wallpaper():
    command(r"ntview /wallpaper ..\reactos.bmp")
    assert "\n0\n" in command("echo %ERRORLEVEL%")


def test_launch_failure(manager, session):
    value = r'"HKLM\SYSTEM\CurrentControlSet\Control\Session Manager" MinWinSurfaceManager'
    original = re.search(r"REG_SZ\s+(.+)", command("reg query " + value))
    assert original
    setting = "reg set " + value + " sz "
    try:
        command(setting + r"\SystemRoot\System32\missing.exe")
        command("kill " + manager)
        time.sleep(1)
        assert "mwsurf.exe" not in command("ps").lower()
        assert process("mwsess.exe")[0] == session
    finally:
        command(setting + '"' + original[1] + '"')
    time.sleep(5)
    assert process("mwsurf.exe")[1] == session
    wallpaper()


def test_layers(monitor):
    def hmp(line=None):
        if line is not None:
            monitor.sendall((line + "\n").encode())
        output = bytearray()
        while not output.endswith(b"(qemu) "):
            block = monitor.recv(4096)
            if not block:
                raise EOFError(output)
            output.extend(block)

    def check_pixels(colors):
        time.sleep(0.4)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "screen.ppm"
            hmp(f'screendump "{path}"')
            with path.open("rb") as image:
                assert image.readline().strip() == b"P6"
                width, height = map(int, image.readline().split())
                assert width > 290 and height > 150 and image.readline().strip() == b"255"
                data = image.read()
            for x, color in zip((100, 160, 230, 290), colors):
                offset = 3 * (150 * width + x)
                actual = data[offset:offset + 3].hex()
                assert actual == color, (x, actual, color)

    hmp()
    command("start ntsurface_test /layers")
    base, _ = process("ntsurface_test.exe")
    command("start ntsurface_test /layers /overlay")
    check_pixels(("00ff00", "807f00", "80007f", "0000ff"))
    hmp("sendkey m")
    check_pixels(("00ff00", "00ff00", "80007f", "80007f"))
    hmp("sendkey d")
    check_pixels(("00ff00", "00ff00", "00807f", "00807f"))
    hmp("sendkey alt-f4")
    check_pixels(("00ff00", "00ff00", "0000ff", "0000ff"))
    assert process("ntsurface_test.exe")[0] == base
    command("kill " + base)


with socket.socket(socket.AF_UNIX) as console:
    console.settimeout(15)
    console.connect(sys.argv[1])
    command("")
    session, _ = process("mwsess.exe")
    manager, parent = process("mwsurf.exe")
    assert parent == session
    wallpaper()
    command(r"start ntview ..\reactos.bmp")
    viewer, _ = process("ntview.exe")
    command("kill " + manager)
    time.sleep(2)
    replacement, parent = process("mwsurf.exe")
    assert parent == session and replacement != manager
    assert process("ntview.exe")[0] == viewer
    command("kill " + viewer)
    test_launch_failure(replacement, session)
    command("ntview /clear")
    assert "\n0\n" in command("echo %ERRORLEVEL%")
    if len(sys.argv) > 2:
        with socket.socket(socket.AF_UNIX) as monitor:
            monitor.settimeout(15)
            monitor.connect(sys.argv[2])
            test_layers(monitor)

# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise manager restart on an idle MinWin Win32 serial console: manager.py SOCKET."""

import re
import socket
import sys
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
    wallpaper()
    command("ntview /clear")
    assert "\n0\n" in command("echo %ERRORLEVEL%")

# SPDX-License-Identifier: GPL-2.0-or-later
"""Test an idle MinWin console on a QEMU serial socket: pnp.py PATH."""

import re
import socket
import sys
import time


def send(line):
    # Pace input for emulated UARTs without flow control.
    for byte in (line + "\r").encode():
        console.sendall(bytes([byte]))
        time.sleep(0.005)


def receive(marker):
    data = bytearray()
    while not data.endswith(marker):
        try:
            block = console.recv(4096)
        except socket.timeout as error:
            raise TimeoutError(data[-512:]) from error
        if not block:
            raise EOFError(data)
        data.extend(block)
    return data.decode("utf-8", "replace").replace("\r", "")


def command(options):
    send(f"pnp {options}")
    text = receive(b"> ")
    summary = re.search(r"(\d+)/(\d+) devices\n", text)
    assert summary, text
    return text, int(summary[1]), int(summary[2])


with socket.socket(socket.AF_UNIX) as console:
    console.settimeout(15)
    console.connect(sys.argv[1])
    console.sendall(b"\r")
    receive(b"> ")
    text, count, total = command("/v")
    assert count == total and total > 0
    rows = re.findall(r"^\S+ +\S+ +(\S+) +(\S+).*\n  Instance: (.+)$", text, re.M)
    assert len(rows) == total, text
    inactive = {path for _, state, path in rows if state == "inactive"}
    unbound = {path for service, _, path in rows if service == "-"}
    problems = set(re.findall(r"^  Instance: (.+)$", command("/v /problems")[0], re.M))
    for options, expected in [
        ("/inactive", inactive),
        ("/UNBOUND", unbound),
        ("/inactive /unbound", inactive & unbound),
        ("/inactive /problems", inactive & problems),
    ]:
        text, shown, devices = command("/v " + options)
        assert devices == total and shown == len(expected), text
        assert set(re.findall(r"^  Instance: (.+)$", text, re.M)) == expected, text

    text, shown, devices = command("/resources /v")
    assert shown == devices == total
    for row in text.split("  Instance: ")[1:]:
        header, boot = row.split("  Boot:", 1)
        boot, allocated = boot.split("  Allocated:", 1)
        if "PNP0501" in header and "unavailable" not in boot:
            assert "I/O" in boot and "IRQ" in boot, row
        if "PNP0700" in header and "unavailable" not in boot:
            assert "DMA channel" in boot, row
        if "PCI\\CC_0C0330" in header and "unavailable" not in allocated:
            assert "Memory" in allocated and ("IRQ" in allocated or "MSI" in allocated), row

    text, shown, devices = command("/tree")
    assert shown == devices and "HTREE\\ROOT\\0" in text, text
    for _, state, path in rows:
        if state != "?":
            assert path.lower() in text.lower(), path
    if any("ramvolume" in path.lower() for _, _, path in rows):
        text, shown, tree_total = command("/tree /resources /v ramvolume")
        assert shown and tree_total == devices, text
        assert re.search(r"^HTREE\\ROOT\\0\n  Root\\RamDisk\\.+\n    Ramdisk\\RamVolume\\", text, re.M | re.I), text
        assert text.count("  Boot:") == shown, text
    text, shown, _ = command("/tree /resources nonexistent-device-xyz")
    assert not shown and "HTREE" not in text, text

    send("pnp /tree /resources | more 2")
    receive(b"-- More --")
    console.sendall(b"q")
    receive(b"> ")
    assert command("/problems")[1:] == (len(problems), total)

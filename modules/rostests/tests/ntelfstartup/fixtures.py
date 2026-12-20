# SPDX-License-Identifier: GPL-2.0-or-later
"""Build program header layouts that the linker does not emit."""
import struct
import sys
from pathlib import Path

directory = Path(sys.argv[1])
image = bytearray((directory / "ntreloc.elf").read_bytes())
wide = image[4] == 2
offset, = struct.unpack_from("<Q" if wide else "<I", image, 32 if wide else 28)
size, count = struct.unpack_from("<HH", image, 54 if wide else 42)
headers = [offset + i * size for i in range(count)]


def entries(kind):
    return [i for i in headers if struct.unpack_from("<I", image, i)[0] == kind]


loads = entries(1)
flags = 4 if wide else 24
data, = [i for i in loads if image[i + flags] & 2]
if directory.name == "ia64":
    # GNU ld for IA-64 ignores -z relro. Reuse the build ID note header.
    note, = entries(4)
    _, _, file_offset, address, _, length, memory, _ = struct.unpack_from("<II6Q", image, data)
    end = (address + memory + 8191) & ~8191
    struct.pack_into("<II6Q", image, note, 0x6474E552, 4, file_offset, address, address, length, end - address, 1)
    (directory / "ntreloc.elf").write_bytes(image)

# A read-only relocation target must get its original protection back
# even when there is no RELRO header.
readonly = image.copy()
readonly[data + flags] &= ~2
relro, = entries(0x6474E552)
struct.pack_into("<I", readonly, relro, 0)
(directory / "ntro.elf").write_bytes(readonly)

first, last = loads[0], loads[-1]
image[first:first + size], image[last:last + size] = image[last:last + size], image[first:first + size]
(directory / "ntunsort.elf").write_bytes(image)

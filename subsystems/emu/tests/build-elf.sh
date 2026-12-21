#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the Linux guests without a sysroot or a guest C library.
set -eu
src=$(dirname "$0")/guest.S
out=${1:?Specify an output directory}
mkdir -p "$out"

clang --target=aarch64-linux-gnu -c "$src" -o "$out/arm.o"
ld.lld -m aarch64elf -static "$out/arm.o" -o "$out/arm.elf"
clang --target=x86_64-linux-gnu -c "$src" -o "$out/x64.o"
ld.lld -m elf_x86_64 -static "$out/x64.o" -o "$out/x64.elf"
clang --target=i386-linux-gnu -c "$src" -o "$out/x86.o"
ld.lld -m elf_i386 -static "$out/x86.o" -o "$out/x86.elf"

# Keep the preferred base inside the host's user address range for SEC_IMAGE.
cpp -P -undef -D__ia64__ "$src" -o "$out/ipf.s"
ia64-linux-gnu-as -o "$out/ipf.o" "$out/ipf.s"
ia64-linux-gnu-ld -static -Ttext-segment=0x400000 "$out/ipf.o" -o "$out/ipf.elf"

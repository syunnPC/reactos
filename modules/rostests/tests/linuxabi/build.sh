#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu
src=$(dirname "$0")
# Some multilib hosts provide both syscall headers in the native include directory.
multiarch=$(gcc -print-multiarch)
for arch in amd64 i386; do
    case "$arch" in
        amd64) bits=64 ;;
        i386) bits=32 ;;
    esac
    mkdir -p "$arch"
    for name in linuxabi sysvabi; do
        flags=
        if [ "$name" = sysvabi ]; then flags=-DEXPLICIT; fi
        gcc -m"$bits" ${multiarch:+"-Wp,-imultiarch,$multiarch"} -Os -Wall -Werror -nostdlib \
            -static -fno-stack-clash-protection -fno-stack-protector -fno-pie -Wl,--build-id=none $flags \
            "$src/entry.S" "$src/check.c" -o "$arch/$name"
    done
done

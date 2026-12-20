#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu
src=$(dirname "$0")
flags="-Os -ffreestanding -fno-stack-protector -fno-asynchronous-unwind-tables -fvisibility=hidden -Wall -Werror"
if [ "$#" -eq 0 ]; then set -- i386 amd64; fi
for arch do
    address=
    wincc=
    case "$arch" in
        i386)
            wincc=i686-w64-mingw32-gcc
            cc="gcc -m32 -fPIE"
            assembler="as --32"
            linker="ld -m elf_i386" ;;
        amd64)
            wincc=x86_64-w64-mingw32-gcc
            cc="gcc -m64 -fPIE"
            assembler="as --64"
            linker="ld -m elf_x86_64" ;;
        arm64)
            cc="clang --target=aarch64-linux-gnu -ffixed-x18 -fPIE"
            assembler="clang --target=aarch64-linux-gnu -c"
            linker="ld.lld -m aarch64elf" ;;
        ia64)
            cc="ia64-linux-gnu-gcc -fno-PIE -fno-pic"
            assembler=ia64-linux-gnu-as
            linker=ia64-linux-gnu-ld
            address=
    wincc=-Ttext-segment=0x400000 ;;
        *) exit 1 ;;
    esac
    mkdir -p "$arch"
    $cc -E -P "$src/start.S" -o "$arch/start.s"
    $assembler "$arch/start.s" -o "$arch/start.o"
    $cc -c $flags "$src/entry.c" -o "$arch/check.o"
    $linker -r "$arch/start.o" "$arch/check.o" -o "$arch/entry.o"
    $linker -static $address "$arch/entry.o" -o "$arch/ntelf.elf"
    $linker -pie --no-dynamic-linker "$arch/entry.o" -o "$arch/ntpie.elf"
    $cc -c $flags -DTEST_RELOC "$src/entry.c" -o "$arch/reloc.o"
    relflags="-pie --no-dynamic-linker -z execstack -z stack-size=2097152"
    if [ "$arch" = ia64 ]; then
        relflags="$relflags --build-id"
    else
        relflags="$relflags -z relro"
    fi
    $linker $relflags "$arch/start.o" "$arch/reloc.o" -o "$arch/ntreloc.elf"
    python3 "$src/fixtures.py" "$arch"
    $linker -shared -e _start "$arch/entry.o" -o "$arch/ld-test.so"
    $linker -pie --dynamic-linker=/SystemRoot/system32/ld-test.so "$arch/entry.o" -o "$arch/ntinterp.elf"
    case "$arch" in
        i386|amd64)
            if command -v "$wincc" >/dev/null; then
                "$wincc" -Os -Wall -Werror -nostdlib "$src/win32.c" -o "$arch/ntelfwin32.exe" -lkernel32 -lntdll
            fi
            $linker $relflags -z pack-relative-relocs "$arch/start.o" "$arch/reloc.o" -o "$arch/ntrelr.elf"
            $linker -T "$src/noheaders.ld" "$arch/entry.o" -o "$arch/ntnohdr.elf"
            $linker -shared -e _start -Ttext-segment=0x7ffe0000 "$arch/entry.o" -o "$arch/ntmove.elf" ;;
    esac
done

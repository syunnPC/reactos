#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -eu

if [ "$#" != 2 ]; then
    echo "Usage: $0 gcc-13.4.0.tar.xz install-prefix" >&2
    exit 1
fi

src=$(dirname "$(realpath "$0")")
archive=$(realpath "$1")
prefix=$(realpath -m "$2")
cross=${CROSS_COMPILE:-ia64-linux-gnu-}
assembler=$(command -v "${cross}as")
linker=$(command -v "${cross}ld")
sha512=9b4b83ecf51ef355b868608b8d257b2fa435c06d2719cb86657a7c2c2a0828ff4ce04e9bac1055bbcad8ed5b4da524cafaef654785e23a50233d95d89201e35f
echo "$sha512  $archive" | sha512sum -c -

work=$(mktemp -d "$PWD/ia64-gcc.XXXXXXXX")
cd "$work"
tar xf "$archive"
cp "$src/reactos.h" gcc-13.4.0/gcc/config/ia64/
sed -i 's|ia64/elf.h"|ia64/elf.h ia64/reactos.h"|' gcc-13.4.0/gcc/config.gcc
# Use the freestanding arithmetic routines without the ELF unwinder or quad ABI.
sed -i '/^ia64\*-\*-elf\*)/,+2c\
ia64-reactos-elf*)\
    tmake_file="ia64/t-ia64 ia64/t-reactos"' gcc-13.4.0/libgcc/config.host
echo 'override LIB2ADDEH =' > gcc-13.4.0/libgcc/config/ia64/t-reactos
export CFLAGS_FOR_TARGET="-O2 -fpic -funwind-tables -mfixed-range=f32-f127,p16-p63"
mkdir build
cd build
../gcc-13.4.0/configure --target=ia64-reactos-elf --prefix="$prefix" \
    --with-gnu-as --with-gnu-ld --with-as="$assembler" --with-ld="$linker" \
    --without-headers --enable-languages=c,c++ --disable-bootstrap \
    --disable-multilib --disable-nls --disable-lto --disable-werror \
    --disable-shared --disable-threads --disable-libssp --disable-libquadmath
set -- AR_FOR_TARGET="${cross}ar" NM_FOR_TARGET="${cross}nm" RANLIB_FOR_TARGET="${cross}ranlib"
make -j"${JOBS:-2}" "$@" all-gcc all-target-libgcc
make "$@" install-gcc install-target-libgcc

#!/bin/sh
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
${CC:-cc} -std=gnu11 -Wall -Wextra -Werror ${CFLAGS:-} -I. volume.c ../volume.c ../directory.c -o "$work/test"
for sector in 512 1024 2048 4096; do
    truncate -s 64M "$work/image"
    mkfs.exfat -q -L Test -s "$sector" -c "$sector" "$work/image"
    "$work/test" "$work/image" "$sector"
    fsck.exfat -n "$work/image"
done
truncate -s 5G "$work/large"
mkfs.exfat -q -L Test -s 512 -c 1M "$work/large"
"$work/test" "$work/large" 512
fsck.exfat -n "$work/large"

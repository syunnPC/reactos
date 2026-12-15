#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later

set -e
box=./busybox
export LX_VALUE='argument with spaces'
parent=$$
result=$("$box" sh -c 'echo "$PPID:$LX_VALUE"')
test "$result" = "$parent:$LX_VALUE"
"$box" sh -c 'exit 37' &
child=$!
code=0
wait "$child" || code=$?
test "$code" = 37
count=$("$box" printf abcdef | "$box" wc -c)
test "$count" -eq 6
"$box" cat < "$0" | "$box" grep -q 'LX_VALUE'
"$box" echo discarded > /dev/null
if test -n "$1"; then
    file=$1.$$
    "$box" printf 'file output' > "$file"
    "$box" printf ' plus append' >> "$file"
    result=$("$box" cat < "$file")
    test "$result" = 'file output plus append'
    "$box" rm "$file"
fi
echo 'shell process ABI passed'

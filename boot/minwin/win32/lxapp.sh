#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later

export PATH=/usr/bin:/bin SHELL=/bin/sh
export XCOMPOSEFILE=/usr/share/X11/locale/en_US.UTF-8/Compose
export XKB_CONFIG_ROOT=/usr/share/X11/xkb FONTCONFIG_PATH=/etc/fonts
export LD_LIBRARY_PATH=/usr/lib/x86_64-linux-gnu:/usr/lib/x86_64-linux-gnu/weston
uid=$(/bin/busybox id -u) || exit 1
export XDG_RUNTIME_DIR=/run/user/$uid
case "$REACTOS_PERSIST_ROOT:$HOME" in
    [A-Za-z]:*:/mnt/[a-z]/Users/*/LinuxHome)
        for dir in "$HOME" "$HOME/.cache"; do
            if ! [ -d "$dir" ] && ! /bin/busybox mkdir "$dir"; then
                HOME=/tmp/home/$uid
                break
            fi
        done ;;
    *) HOME=/tmp/home/$uid ;;
esac
export HOME
export XDG_CACHE_HOME=$HOME/.cache WAYLAND_DISPLAY=wayland-seamless
cd "$HOME" || exit 1

socket=$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY
lock=$socket.start
pidfile=$socket.pid
tries=0
until /bin/busybox mkdir "$lock" 2>/dev/null; do
    tries=$((tries+1))
    [ "$tries" -le 450 ] || exit 1
    /bin/busybox usleep 100000
done
trap '/bin/busybox rmdir "$lock"' EXIT

ready()
{
    [ -S "$socket" ] && wayland-info >/dev/null 2>&1
}

if [ "$1" = --stop ]; then
    ready || exit 0
    read -r server < "$pidfile" || exit 1
    case "$server" in ''|0|*[!0-9]*) exit 1;; esac
    kill -TERM "$server" || exit 1
    tries=0
    while kill -0 "$server" 2>/dev/null; do
        tries=$((tries+1))
        [ "$tries" -le 100 ] || exit 1
        /bin/busybox usleep 100000
    done
    /bin/busybox rm -f "$pidfile"
    exit 0
fi

if ! ready; then
    weston --no-config --backend=headless --renderer=pixman --shell=ntseamless-shell.so \
        --width=4096 --height=3072 --idle-time=0 --socket="$WAYLAND_DISPLAY" \
        </dev/null >"$socket.log" 2>&1 &
    server=$!
    tries=0
    until ready; do
        if ! kill -0 "$server" || [ "$tries" -ge 400 ]; then
            kill "$server" 2>/dev/null
            /bin/busybox cat "$socket.log" >&2
            exit 1
        fi
        tries=$((tries+1))
        /bin/busybox usleep 100000
    done
    echo "$server" > "$pidfile"
fi
/bin/busybox rmdir "$lock" || exit 1
trap - EXIT
[ "$#" -gt 0 ] || set -- weston-terminal
exec "$@"

#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later

export PATH=/usr/bin:/bin SHELL=/bin/sh
export XCOMPOSEFILE=/usr/share/X11/locale/en_US.UTF-8/Compose
export LIBSEAT_BACKEND=builtin SEATD_VTBOUND=0 LX_DRM_BACKEND=hosted
export XKB_CONFIG_ROOT=/usr/share/X11/xkb FONTCONFIG_PATH=/etc/fonts
export LD_LIBRARY_PATH=/usr/lib/x86_64-linux-gnu:/usr/lib/x86_64-linux-gnu/weston
if [ -f /etc/ssl/certs/ca-certificates.crt ]; then
    export SSL_CERT_FILE=/etc/ssl/certs/ca-certificates.crt
    export SSL_CERT_DIR=/etc/ssl/certs
fi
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
export XDG_CACHE_HOME=$HOME/.cache WAYLAND_DISPLAY=wayland-0
cd "$HOME" || exit 1

echo '[core]
shell=desktop-shell.so
idle-time=0
[keyboard]
repeat-delay=900
repeat-rate=25
[shell]
locking=false
panel-position=top
clock-format=minutes
background-image=/usr/share/weston/pattern.png
background-type=tile
[launcher]
icon=/usr/share/weston/icon_terminal.png
path=/usr/bin/weston-terminal
[launcher]
icon=/usr/share/weston/icon_flower.png
path=/usr/bin/weston-flower
[launcher]
icon=/usr/share/weston/icon_window.png
path=/usr/bin/weston-clickdot
' > "$XDG_RUNTIME_DIR/weston.ini"

weston --backend=drm --drm-device=card0 --renderer=pixman --socket=wayland-0 -c "$XDG_RUNTIME_DIR/weston.ini" &
server=$!
tries=0
until [ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ] && wayland-info >/dev/null; do
    kill -0 "$server" || exit 1
    tries=$((tries+1))
    if [ "$tries" -ge 45 ]; then
        kill "$server"
        exit 1
    fi
    /bin/busybox sleep 1
done
weston-flower &
weston-simple-shm &
weston-clickdot &
weston-terminal --font-size=9 &
wait "$server"

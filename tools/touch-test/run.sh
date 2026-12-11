#!/bin/sh
# Run the beryl touch test on the phone's framebuffer.
#
# Stops the console dashboard/getty, unbinds fbcon, then starts the Qt app on
# linuxfb with the FT3519 evdev device.  Restores the console on exit.
set -u

BIN="${BIN:-/opt/touch-test/touch-test}"
TOUCH="${TOUCH:-/dev/input/event2}"
FB="${FB:-/dev/fb0}"
TTY="${TTY:-/dev/tty1}"

restore() {
    [ -e /sys/class/vtconsole/vtcon1/bind ] &&
        echo 1 > /sys/class/vtconsole/vtcon1/bind 2>/dev/null || true
    systemctl start getty@tty1.service 2>/dev/null || true
}

systemctl stop beryl-console.service getty@tty1.service 2>/dev/null || true
pkill -x Orbital 2>/dev/null || true
[ -e "/sys/class/graphics/fb0/blank" ] &&
    echo 0 > "/sys/class/graphics/fb0/blank" 2>/dev/null || true
[ -e /sys/class/vtconsole/vtcon1/bind ] &&
    echo 0 > /sys/class/vtconsole/vtcon1/bind 2>/dev/null || true

trap restore EXIT INT TERM

# Same QPA stack as Orbital, but at scale 1.0 so the canvas is 1:1 with the
# 1080x2400 panel (no Qt scaling in the coordinate path).
export QT_QPA_PLATFORM="linuxfb:fb=${FB}:tty=${TTY}"
export QT_QPA_GENERIC_PLUGINS="evdevtouch:${TOUCH}"
export QT_QPA_FB_HIDECURSOR=1
export QT_SCALE_FACTOR=1
unset QT_QUICK_BACKEND

"$BIN" "$@"

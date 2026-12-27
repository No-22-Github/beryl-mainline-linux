"""Shared display state for the board power policy and power measurements."""
from pathlib import Path

DPMS = Path("/sys/class/drm/card0-DSI-1/dpms")
BACKLIGHT = Path("/sys/class/backlight/o17-38-0c-0a/bl_power")


def read_state(path):
    try:
        return path.read_text().strip()
    except OSError:
        return None


def display_state():
    mode = read_state(DPMS)
    blank = read_state(BACKLIGHT)
    if mode == "Off":
        return "dpms"
    if blank in ("1", "2", "3", "4"):
        return "backlight"
    if mode == "On" and blank == "0":
        return "on"
    return "unknown"

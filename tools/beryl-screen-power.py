#!/usr/bin/env python3
"""Read Beryl display activity and charger input power without toggling the panel."""
import argparse
import statistics
import time
from pathlib import Path

BATTERY = Path("/sys/class/power_supply/battery")
try:
    from beryl_display import display_state
except ImportError:  # Older installations, including the original #109 image.
    def display_state():
        mode = Path("/sys/class/drm/card0-DSI-1/dpms").read_text().strip()
        blank = int(Path("/sys/class/backlight/o17-38-0c-0a/bl_power").read_text())
        if mode == "Off":
            return "dpms"
        return "backlight" if blank else "on"


def interrupts():
    counts = {}
    for line in Path("/proc/interrupts").read_text().splitlines():
        fields = line.split()
        if fields and fields[-1] in ("14002000.disp_ovl0", "pvrsrvkm"):
            counts[fields[-1]] = 0
            for v in fields[1:]:
                if not v.isdecimal():
                    break
                counts[fields[-1]] += int(v)
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-n", type=int, default=20, help="number of samples")
    args = parser.parse_args()
    if args.n < 1:
        parser.error("-n must be positive")
    power = BATTERY / "device/input_power_uw"
    if not power.exists():
        raise SystemExit("Requires the MT6375 input power attribute (patch 0047)")
    mode = display_state()
    if mode == "unknown":
        raise SystemExit("Cannot determine display state")
    charge = int((BATTERY / "device/charge_enable").read_text())
    if charge:
        print("Charging enabled. Input power includes battery charging.")
    before = interrupts()
    watts = []
    print("uptime_s mode input_W ibat_uA")
    for i in range(args.n):
        if i:
            time.sleep(1.15)  # Driver caches the last ADC sweep for one second.
        if (display_state() != mode or not int((BATTERY / "online").read_text())
                or int((BATTERY / "device/charge_enable").read_text()) != charge):
            raise SystemExit("Display or charger state changed. Discard this interval.")
        watts.append(int(power.read_text()) / 1e6)
        ibat = int((BATTERY / "current_now").read_text())
        print(f"{time.monotonic():.2f} {mode} {watts[-1]:.6f} {ibat}", flush=True)
    print(f"Mean {statistics.mean(watts):.3f} W, median {statistics.median(watts):.3f} W")
    for name, count in interrupts().items():
        if name in before:
            print(f"{name} IRQ delta {count - before[name]}")


if __name__ == "__main__":
    main()

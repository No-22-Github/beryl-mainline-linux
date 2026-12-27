#!/usr/bin/env python3
"""Show Beryl boot reasons without exporting raw expdb or kernel command lines."""
import argparse
import datetime as dt
import os
import re
import subprocess


def records(data):
    # The preloader wraps in the last 2 MiB. Limit each record to its own
    # RTC header and a small window so a torn write cannot borrow old fields.
    stamps = list(re.finditer(rb"Current RTC time:\[(\d+/\d+/\d+ \d+:\d+:\d+)\]", data))
    result = set()
    for i, stamp in enumerate(stamps):
        try:
            time = dt.datetime.strptime(stamp[1].decode(), "%Y/%m/%d %H:%M:%S")
        except ValueError:
            continue
        end = stamps[i+1].start() if i+1 < len(stamps) else len(data)
        block = data[stamp.end():min(end, stamp.end()+0x3000)]
        fields = []
        for key in (rb"\[PMIC\]PONSTS\[0xC\]=", rb"\[PMIC\]POFFSTS\[0xD\]=",
                    rb"\[SECOND_PMIC\]POFFSTS0_1\[0xD\]=",
                    rb"\[RGU\] g_rgu_status: \d+ \(", rb"RAM_CONSOLE wdt status "):
            match = re.search(key + rb"(0x[0-9a-fA-F]+)", block)
            fields.append(match[1].decode() if match else "-")
        if fields[1] != "-":
            result.add((time.isoformat(), *fields))
    return sorted(result)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--expdb", default="/dev/disk/by-partlabel/expdb")
    parser.add_argument("--count", type=int, default=6)
    parser.add_argument("--keys", action="store_true",
                        help="show recent physical power events and PSC acknowledgements per boot")
    args = parser.parse_args()
    if not 1 <= args.count <= 64:
        parser.error("--count must be 1..64")
    with open(args.expdb, "rb") as src:
        src.seek(-(2 << 20), os.SEEK_END)
        rows = records(src.read(2 << 20))
    print("RTC (raw)           PON POFF SECOND RGU WDT")
    for row in rows[-args.count:]:
        print(*row)
    print("Journal boots (separate ordering, RTC can drift)")
    for boot in range(1 - args.count, 1):
        proc = subprocess.run(["journalctl", "-q", "-b", str(boot), "-k", "-o", "cat",
                               "--no-pager", "--grep=^Kernel command line:"],
                              capture_output=True, text=True, errors="replace")
        fields = re.findall(r"(?:bootinfo\.p(?:u|off)reason|PMIC_UVLO)=[\w.-]+", proc.stdout)
        if fields:
            print(boot, *fields)
        if args.keys:
            keys = subprocess.run(
                ["journalctl", "-q", "-b", str(boot), "-k", "-o", "short-monotonic",
                 "--no-pager", "-n", "8", "--grep=^mt6363_keys: (KEY_POWER |"
                 "acknowledged power events |power event ack failed)"],
                capture_output=True, text=True, errors="replace")
            # With --grep and -n, journalctl may return newest first.
            events = re.findall(r"^\[\s*([\d.]+)\].*?mt6363_keys: (.+)$",
                                keys.stdout, re.MULTILINE)
            for stamp, event in sorted(events, key=lambda row: float(row[0])):
                print(f"  boot {boot} +{stamp}s {event}")


if __name__ == "__main__":
    main()

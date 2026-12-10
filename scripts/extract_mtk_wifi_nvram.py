#!/usr/bin/env python3
"""Extract the board WiFi/BT NVRAM records from a MediaTek `nvram` partition.

MediaTek stores the per-board NVRAM files ("APCFG/APRDEB/WIFI", "BT_Addr", ...)
inside the `nvram` partition (the "BinRegion" mirror) as:

    AllMap:  directory of fixed 16-byte headers followed by a path string
             [u32 reserved=0][u32 magic=7][u32 data_offset][u32 size][path...]
    AllFile: payload area inside the partition; entry data_offset is relative
             to it (on these MT68xx parts AllFile starts at partition offset
             0x20000, which this script verifies via the BT_Addr fingerprint).

The `WIFI` record is the same 2050-byte blob the Android stack writes to
/dev/wmtWifi ("WR-BUF:NVRAM"): 4-byte header, 6-byte MAC at offset 4, 2048-byte
WIFI_CFG_PARAM_STRUCT (RF calibration/country data) and a 2-byte trailer
(0xaa + checksum).  The trailer checksum is: walk all bytes except the last
two, ADD on even indices, XOR on odd indices, keep the low byte.

The extracted WIFI file can be fed straight to the mainline driver:

    insmod wlan_drv_gen4m_6855.ko nvram=WIFI_NVRAM.bin

Usage:
    # on the device (or anywhere the partition node is visible):
    dd if=/dev/sdc41 of=/tmp/nvram.bin bs=1M count=4

    # on the host:
    scripts/extract_mtk_wifi_nvram.py /tmp/nvram.bin -o firmware/
    # -> firmware/WIFI_NVRAM.bin  (2050 B, MAC at offset 4)
    #    firmware/BT_Addr.bin     (440 B, BT MAC at offset 0, informational)

Only the first 4 MiB of the partition are needed; the directory and the
payload records live at the beginning.
"""
import argparse
import sys
from pathlib import Path

MAGIC_MAP = b"\x00\x00\x00\x00\x07\x00\x00\x00"
ALLFILE_BASES = (0x20000, 0x10000, 0x40000, 0x80000, 0x100000)
BT_FINGERPRINT = bytes.fromhex("6000231000000700")
TRAILER_MAGIC = 0xAA


def parse_allmap(data: bytes):
    """Return [(path, data_offset, size)] from the AllMap directory."""
    entries = []
    pos = 0
    blob = data[: min(len(data), 0x20000)]
    while True:
        idx = blob.find(MAGIC_MAP, pos)
        if idx < 0:
            break
        pos = idx + len(MAGIC_MAP)
        off = int.from_bytes(blob[idx + 8:idx + 12], "little")
        size = int.from_bytes(blob[idx + 12:idx + 16], "little")
        path = blob[idx + 16: idx + 16 + 128].split(b"\x00")[0]
        if not path.startswith(b"/mnt/"):
            continue
        entries.append((path.decode(errors="replace"), off, size))
    return entries


def find_allfile_base(data: bytes, entries):
    """Find the partition offset where the AllFile payload area starts."""
    bt = next((e for e in entries if e[0].endswith("/BT_Addr")), None)
    wifi = next((e for e in entries if e[0].endswith("/WIFI")), None)
    for base in ALLFILE_BASES:
        if bt:
            start = base + bt[1]
            if data[start + 6:start + 6 + len(BT_FINGERPRINT)] == BT_FINGERPRINT:
                return base
        if wifi:
            start = base + wifi[1]
            mac = data[start + 4:start + 10]
            if len(mac) == 6 and mac[0] & 1 == 0 and any(mac):
                return base
    return None


def compute_checksum(data: bytes) -> int:
    """MTK NVRAM file trailer checksum (ADD on even index, XOR on odd)."""
    cs = 0
    for i, b in enumerate(data[:-2]):
        cs = ((cs + b) if i % 2 == 0 else (cs ^ b)) & 0xFF
    return cs


def check_trailer(data: bytes) -> bool:
    return len(data) >= 2 and data[-2] == TRAILER_MAGIC and data[-1] == compute_checksum(data)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("nvram_image", help="raw dump of the MTK `nvram` partition")
    ap.add_argument("-o", "--outdir", default=".", help="output directory")
    args = ap.parse_args()

    data = Path(args.nvram_image).read_bytes()
    entries = parse_allmap(data)
    if not entries:
        print("error: no AllMap entries found - is this the nvram partition?", file=sys.stderr)
        return 1

    base = find_allfile_base(data, entries)
    if base is None:
        print("error: could not locate the AllFile payload area", file=sys.stderr)
        return 1
    print(f"AllFile payload base: 0x{base:x}, {len(entries)} entries")

    out = Path(args.outdir)
    out.mkdir(parents=True, exist_ok=True)
    wanted = {"WIFI": "WIFI_NVRAM.bin", "BT_Addr": "BT_Addr.bin",
              "WIFI_CUSTOM": "WIFI_CUSTOM.bin"}
    found = {}
    for path, off, size in entries:
        name = path.rsplit("/", 1)[-1]
        if name not in wanted:
            continue
        rec = data[base + off: base + off + size]
        if len(rec) != size:
            print(f"warning: {path}: short read", file=sys.stderr)
            continue
        outfile = out / wanted[name]
        outfile.write_bytes(rec)
        found[name] = rec
        note = ""
        if name in ("WIFI", "BT_Addr"):
            valid = check_trailer(rec)
            note = f", checksum {'OK' if valid else 'INVALID'}"
            if not valid:
                print(f"warning: {path}: trailer checksum mismatch, record may be corrupt",
                      file=sys.stderr)
        print(f"{path} -> {outfile} (0x{len(rec):x} bytes, offset 0x{off:x}{note})")

    if "WIFI" in found:
        print(f"WiFi MAC : {':'.join(f'{b:02x}' for b in found['WIFI'][4:10])}")
    if "BT_Addr" in found:
        print(f"BT MAC   : {':'.join(f'{b:02x}' for b in found['BT_Addr'][0:6])}")
    if "WIFI" not in found:
        print("error: WIFI record not found", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

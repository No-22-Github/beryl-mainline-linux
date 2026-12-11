#!/usr/bin/env python3
"""Build an Android DTBO / DT-table image from raw FDT files.

Pure Python; produces the same header that Android's mkdtboimg.py / mkdtimg
write and that this device's LK consumes:

    dt_table_header (32 bytes, big-endian)
    dt_table_entry  (32 bytes per entry)
    entry payloads, optionally aligned

Entry ids/revs are preserved from the command line or from a manifest written
by unpack-dtbo.py, so an unpack/repack cycle is byte-identical.

Examples
    # round-trip one entry
    pack-dtbo.py --entry entry0.dtb:0:0 -o repacked.img

    # rebuild from an unpack directory
    pack-dtbo.py --from-manifest out/dtbo-stock/manifest.json -o repacked.img

    # image sized for the 8 MiB dtbo_a partition (wipes stale AVB footer)
    pack-dtbo.py --entry entry0.dtb:0:0 --pad-to 0x800000 -o dtbo_a.img
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import sys

DTBO_MAGIC = 0xD7B7AB1E
FDT_MAGIC = 0xD00DFEED
HEADER_SIZE = 32
ENTRY_SIZE = 32


class PackError(Exception):
    pass


def sha256(blob: bytes) -> str:
    return hashlib.sha256(blob).hexdigest()


def read_fdt(path: str) -> bytes:
    with open(path, "rb") as f:
        blob = f.read()
    if len(blob) < 8 or struct.unpack(">I", blob[:4])[0] != FDT_MAGIC:
        raise PackError(f"{path}: not a raw FDT/DTB (magic != 0xd00dfeed)")
    totalsize = struct.unpack(">I", blob[4:8])[0]
    if totalsize > len(blob):
        raise PackError(f"{path}: FDT totalsize {totalsize} exceeds file size {len(blob)}")
    return blob[:totalsize]


def parse_entry_arg(arg: str) -> tuple[str, int, int]:
    """PATH:ID:REV (rsplit, so paths containing ':' still work)."""
    try:
        path, ident, rev = arg.rsplit(":", 2)
        return path, int(ident, 0), int(rev, 0)
    except ValueError as exc:
        raise PackError(f"--entry must be PATH:ID:REV, got {arg!r}") from exc


def align_up(value: int, alignment: int) -> int:
    if alignment <= 1:
        return value
    return (value + alignment - 1) // alignment * alignment


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--entry", action="append", default=[], metavar="PATH:ID:REV")
    ap.add_argument("--from-manifest", default=None,
                    help="manifest.json written by unpack-dtbo.py")
    ap.add_argument("--page-size", type=lambda x: int(x, 0), default=2048)
    ap.add_argument("--version", type=lambda x: int(x, 0), default=0)
    ap.add_argument("--align", type=lambda x: int(x, 0), default=1,
                    help="align entry payload offsets (stock beryl uses 1)")
    ap.add_argument("--pad-to", type=lambda x: int(x, 0), default=0,
                    help="zero-pad the output to this size (e.g. 0x800000)")
    args = ap.parse_args(argv)

    entries: list[tuple[bytes, int, int]] = []
    if args.from_manifest:
        manifest_path = os.path.abspath(args.from_manifest)
        with open(manifest_path, "r", encoding="utf-8") as f:
            manifest = json.load(f)
        base = os.path.dirname(manifest_path)
        for rec in manifest.get("entries", []):
            path = os.path.join(base, rec["file"])
            entries.append((read_fdt(path), int(rec["id"]), int(rec["rev"])))
    for arg in args.entry:
        path, ident, rev = parse_entry_arg(arg)
        entries.append((read_fdt(path), ident, rev))

    if not entries:
        print("pack-dtbo: no entries (use --entry or --from-manifest)", file=sys.stderr)
        return 1
    if len(entries) > 0xFFFF:
        raise PackError("too many entries")

    # Layout: header, entry table, payloads.
    offsets: list[int] = []
    off = HEADER_SIZE + len(entries) * ENTRY_SIZE
    for blob, _, _ in entries:
        off = align_up(off, args.align)
        offsets.append(off)
        off += len(blob)
    total_size = off

    out = bytearray()
    out += struct.pack(
        ">8I",
        DTBO_MAGIC,
        total_size,
        HEADER_SIZE,
        ENTRY_SIZE,
        len(entries),
        HEADER_SIZE,
        args.page_size,
        args.version,
    )
    for (blob, ident, rev), offset in zip(entries, offsets):
        out += struct.pack(">4I4I", len(blob), offset, ident, rev, 0, 0, 0, 0)
    for (blob, _, _), offset in zip(entries, offsets):
        if len(out) < offset:
            out += b"\x00" * (offset - len(out))
        out += blob
    if len(out) != total_size:
        raise PackError(f"internal layout error: {len(out)} != {total_size}")

    if args.pad_to:
        if args.pad_to < total_size:
            raise PackError(
                f"--pad-to {args.pad_to} smaller than image ({total_size})"
            )
        out += b"\x00" * (args.pad_to - total_size)

    with open(args.output, "wb") as f:
        f.write(out)

    print(f"wrote {args.output}: {len(out)} bytes ({len(entries)} entr"
          f"{'y' if len(entries) == 1 else 'ies'}), total_size={total_size}")
    print(f"  sha256 {sha256(bytes(out))}")
    for i, ((blob, ident, rev), offset) in enumerate(zip(entries, offsets)):
        print(
            f"  entry {i}: id={ident} rev={rev} offset={offset:#x} "
            f"size={len(blob)} sha256={sha256(blob)}"
        )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except PackError as exc:
        print(f"pack-dtbo: {exc}", file=sys.stderr)
        raise SystemExit(1)

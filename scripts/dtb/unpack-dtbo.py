#!/usr/bin/env python3
"""Unpack an Android DTBO / DT-table image (magic 0xd7b7ab1e).

Works on the beryl dtbo_a partition image and on the DT table embedded in
vendor_boot (both use the same header).  Pure Python; no Android tools.

Layout (Android bootimg dt_table_header, all big-endian u32):

    offset  size  field
    0x00    4     magic = 0xd7b7ab1e
    0x04    4     total_size            (end of the last entry data)
    0x08    4     header_size           (0x20)
    0x0c    4     dt_entry_size         (0x20)
    0x10    4     dt_entry_count
    0x14    4     dt_entries_offset     (0x20, right after the header)
    0x18    4     page_size             (0x800 on beryl)
    0x1c    4     version               (0)

    per entry (dt_table_entry):
    0x00    4     dt_size
    0x04    4     dt_offset
    0x08    4     id
    0x0c    4     rev
    0x10    16    custom[4]

The stock beryl dtbo_a also carries an MTK signature blob ("cert1") and an
AVB hash-footer/vbmeta pair after the DT table; this script reports them but
never modifies them.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import struct
import subprocess
import sys

DTBO_MAGIC = 0xD7B7AB1E
FDT_MAGIC = 0xD00DFEED
AVB_FOOTER_MAGIC = b"AVBf"
AVB_VBMETA_MAGIC = b"AVB0"


class DtboError(Exception):
    pass


def sha256(blob: bytes) -> str:
    return hashlib.sha256(blob).hexdigest()


def parse_avb_footer(blob: bytes) -> dict | None:
    if len(blob) < 64 or blob[-64:-60] != AVB_FOOTER_MAGIC:
        return None
    f = blob[-64:]
    version_major, version_minor = struct.unpack(">II", f[4:12])
    original_size, vbmeta_offset, vbmeta_size = struct.unpack(">QQQ", f[12:36])
    out = {
        "footer_offset": len(blob) - 64,
        "version": f"{version_major}.{version_minor}",
        "original_image_size": original_size,
        "vbmeta_offset": vbmeta_offset,
        "vbmeta_size": vbmeta_size,
    }
    if vbmeta_offset + vbmeta_size <= len(blob):
        vb = blob[vbmeta_offset : vbmeta_offset + vbmeta_size]
        if vb[:4] == AVB_VBMETA_MAGIC:
            auth, aux = struct.unpack(">QQ", vb[12:28])
            algo, = struct.unpack(">I", vb[28:32])
            out["vbmeta"] = {
                "magic": "AVB0",
                "auth_block_size": auth,
                "aux_block_size": aux,
                "algorithm_type": algo,
                "sha256": sha256(vb),
            }
    return out


def parse_dtbo(blob: bytes) -> dict:
    if len(blob) < 32:
        raise DtboError("file shorter than DT table header")
    (magic, total, header_size, entry_size, count, entries_offset,
     page_size, version) = struct.unpack(">8I", blob[:32])
    if magic != DTBO_MAGIC:
        raise DtboError(
            f"bad magic {magic:#010x} (expected {DTBO_MAGIC:#010x}); "
            "this is not an Android DT-table/DTBO image"
        )
    if header_size < 32:
        raise DtboError(f"unusable header_size {header_size}")
    if entry_size < 32:
        raise DtboError(f"unusable entry_size {entry_size}")
    if total > len(blob):
        raise DtboError(f"total_size {total} exceeds file size {len(blob)}")
    entries = []
    for i in range(count):
        off = entries_offset + i * entry_size
        if off + 32 > len(blob):
            raise DtboError(f"entry {i} header outside file")
        dt_size, dt_offset, ident, rev = struct.unpack(">4I", blob[off : off + 16])
        custom = struct.unpack(">4I", blob[off + 16 : off + 32])
        if dt_offset + dt_size > len(blob):
            raise DtboError(f"entry {i} data outside file")
        dtb = blob[dt_offset : dt_offset + dt_size]
        entries.append(
            {
                "index": i,
                "id": ident,
                "rev": rev,
                "size": dt_size,
                "offset": dt_offset,
                "sha256": sha256(dtb),
                "fdt_magic": hex(struct.unpack(">I", dtb[:4])[0])
                if len(dtb) >= 4
                else None,
                "is_fdt": len(dtb) >= 4 and struct.unpack(">I", dtb[:4])[0] == FDT_MAGIC,
                "custom": list(custom),
                "_blob": dtb,
            }
        )
    return {
        "magic": magic,
        "total_size": total,
        "header_size": header_size,
        "entry_size": entry_size,
        "entry_count": count,
        "entries_offset": entries_offset,
        "page_size": page_size,
        "version": version,
        "entries": entries,
    }


def decompile(dtb_path: str, dts_path: str) -> None:
    subprocess.run(
        ["dtc", "-I", "dtb", "-O", "dts", "-o", dts_path, dtb_path],
        check=True,
        stderr=subprocess.PIPE,
        text=True,
    )


def overlay_summary(dts_path: str) -> dict:
    """Cheap textual summary of a decompiled overlay entry."""
    with open(dts_path, "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    return {
        "plugin": "/plugin/" in text,
        "fragments": len(re.findall(r"(?m)^\tfragment@\d+\s*\{", text)),
        "has_symbols": "__symbols__" in text,
        "has_fixups": "__fixups__" in text,
        "has_local_fixups": "__local_fixups__" in text,
        "lines": text.count("\n"),
    }


def main(argv: list[str] | None = None) -> int:
    here = os.path.dirname(os.path.abspath(__file__))
    repo = os.path.dirname(os.path.dirname(here))
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument(
        "image",
        nargs="?",
        default=os.path.join(repo, "work", "recon", "dtbo_a.img"),
        help="DTBO / DT-table image (default: work/recon/dtbo_a.img)",
    )
    ap.add_argument("--outdir", default=os.path.join(here, "out", "dtbo-stock"))
    ap.add_argument("--decompile", action="store_true", help="run dtc on every entry")
    ap.add_argument("--entry", type=int, default=None, help="only this entry index")
    ap.add_argument("--emit-fragments", default=None,
                    help="convert one entry to &label source fragments")
    ap.add_argument("--base-dts", default=None,
                    help="base DTS for label-collision detection with --emit-fragments")
    ap.add_argument("--json", default=None, help="also write a JSON manifest here")
    args = ap.parse_args(argv)

    with open(args.image, "rb") as f:
        blob = f.read()

    try:
        table = parse_dtbo(blob)
    except DtboError as exc:
        print(f"unpack-dtbo: {exc}", file=sys.stderr)
        return 1

    print(f"image      : {args.image} ({len(blob)} bytes, sha256 {sha256(blob)})")
    print(f"magic      : {table['magic']:#010x}")
    print(f"total_size : {table['total_size']} ({table['total_size']:#x})")
    print(f"header_size: {table['header_size']}  entry_size: {table['entry_size']}")
    print(f"entries    : {table['entry_count']} at offset {table['entries_offset']}")
    print(f"page_size  : {table['page_size']} ({table['page_size']:#x})  version: {table['version']}")

    footer = parse_avb_footer(blob)
    if footer:
        print(
            "AVB footer : original_image_size={original_image_size} "
            "vbmeta_offset={vbmeta_offset:#x} vbmeta_size={vbmeta_size:#x}".format(**footer)
        )
        if "vbmeta" in footer:
            v = footer["vbmeta"]
            print(
                "  vbmeta   : algo={algorithm_type} auth={auth_block_size} "
                "aux={aux_block_size} sha256={sha256}".format(**v)
            )
        if footer["original_image_size"] > table["total_size"]:
            extra = footer["original_image_size"] - table["total_size"]
            print(
                f"  signed image extends {extra} bytes past the DT table "
                "(MTK cert blob); the stock partition is AVB-signed"
            )

    entries = table["entries"]
    if args.entry is not None:
        entries = [e for e in entries if e["index"] == args.entry]
        if not entries:
            print(f"unpack-dtbo: no entry {args.entry}", file=sys.stderr)
            return 1

    os.makedirs(args.outdir, exist_ok=True)
    manifest_entries = []
    for e in entries:
        dtb_name = f"entry{e['index']}.dtb"
        dtb_path = os.path.join(args.outdir, dtb_name)
        with open(dtb_path, "wb") as f:
            f.write(e["_blob"])
        print(
            f"entry {e['index']}: id={e['id']} rev={e['rev']} "
            f"offset={e['offset']:#x} size={e['size']} "
            f"sha256={e['sha256']} fdt={e['is_fdt']}"
        )
        rec = {k: e[k] for k in ("index", "id", "rev", "size", "offset", "sha256", "is_fdt")}
        rec["file"] = dtb_name
        if e["is_fdt"] and args.decompile:
            dts_name = f"entry{e['index']}.dts"
            dts_path = os.path.join(args.outdir, dts_name)
            decompile(dtb_path, dts_path)
            rec["dts_file"] = dts_name
            rec["overlay"] = overlay_summary(dts_path)
            print(
                "  decompiled: {} ({} fragments, plugin={}, fixups={})".format(
                    dts_name,
                    rec["overlay"]["fragments"],
                    rec["overlay"]["plugin"],
                    rec["overlay"]["has_fixups"],
                )
            )
        manifest_entries.append(rec)

    manifest = {
        "source": os.path.abspath(args.image),
        "source_size": len(blob),
        "source_sha256": sha256(blob),
        "dt_table": {
            k: table[k]
            for k in (
                "magic",
                "total_size",
                "header_size",
                "entry_size",
                "entry_count",
                "entries_offset",
                "page_size",
                "version",
            )
        },
        "avb_footer": {k: v for k, v in (footer or {}).items() if k != "vbmeta"},
        "entries": manifest_entries,
    }
    manifest_path = args.json or os.path.join(args.outdir, "manifest.json")
    with open(manifest_path, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    print(f"manifest   : {manifest_path}")

    if args.emit_fragments:
        if len(entries) != 1 or not entries[0]["is_fdt"]:
            print("unpack-dtbo: --emit-fragments needs exactly one FDT entry", file=sys.stderr)
            return 1
        dts_path = os.path.join(args.outdir, f"entry{entries[0]['index']}.dts")
        if not os.path.exists(dts_path):
            decompile(os.path.join(args.outdir, f"entry{entries[0]['index']}.dtb"), dts_path)
        sys.path.insert(0, here)
        import dtsfrag  # noqa: E402

        base_labels = dtsfrag.labels_from_dts(args.base_dts) if args.base_dts else set()
        frags = dtsfrag.overlay_to_fragments(
            open(dts_path, "r", encoding="utf-8").read(), base_labels
        )
        with open(args.emit_fragments, "w", encoding="utf-8") as f:
            f.write(frags)
        print(f"fragments  : {args.emit_fragments}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())

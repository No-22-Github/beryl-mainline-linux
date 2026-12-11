#!/usr/bin/env python3
"""Classify DTS fragments for the vendor_boot (base-only) delivery path.

LK always applies dtbo_a on top of the vendor_boot DTB.  A fragment baked
into vendor_boot therefore only takes effect if

  * every target label/path exists in the pristine base DTB, and
  * it does not set a property that the stock DTBO entry also sets on the
    same node (LK's overlay merge overwrites properties, stock DTBO wins).

This script compares each fragment against the pristine base + the stock
dtbo_a entry and prints one line per file:

    SAFE   <path>
    UNSAFE <path> <reason>; <reason>

Fragments marked UNSAFE must go through the dtbo_a path instead.
"""

from __future__ import annotations

import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import dtsfrag  # noqa: E402
import fdtlib  # noqa: E402


def stock_requirements(entry_path: str, base: fdtlib.Fdt) -> dict[str, dtsfrag.BodyNode]:
    """Map base node path -> BodyNode that the stock DTBO applies there."""
    ov = fdtlib.load(entry_path)
    labels = base.labels()
    fixups_node = ov.root.child("__fixups__")
    fixups = fixups_node.props if fixups_node else {}

    def target_base_path(fragment_name: str, fragment) -> str | None:
        tp = fragment.props.get("target-path")
        if tp is not None:
            return tp.rstrip(b"\0").decode()
        needle = f"/{fragment_name}:target:0".encode()
        for label, raw in fixups.items():
            if needle in raw:
                return labels.get(label)
        return None

    out: dict[str, dtsfrag.BodyNode] = {}
    for frag in ov.root.children:
        if not frag.name.startswith("fragment@"):
            continue
        ovl = frag.child("__overlay__")
        if ovl is None:
            continue
        base_path = target_base_path(frag.name, frag)
        if not base_path:
            continue
        body = dtsfrag.parse_body_tree(_overlay_body_text(ovl))
        if base_path in out:
            out[base_path] = out[base_path].merged(body)
        else:
            out[base_path] = body
    return out


def _overlay_body_text(node: fdtlib.FdtNode) -> str:
    """Reconstruct minimal DTS body text from an FDT node (names only needed)."""
    lines = []
    for pname, value in node.props.items():
        # value content is irrelevant; keep the name and a placeholder
        lines.append(f"{pname} = <0>;")
    for child in node.children:
        lines.append(f"{child.name} {{")
        lines.append(_overlay_body_text(child))
        lines.append("};")
    return "\n".join(lines)


def conflicts(
    frag: dtsfrag.BodyNode,
    stock: dtsfrag.BodyNode,
    rel: str,
    found: list[str],
) -> None:
    for p in frag.props:
        if p in stock.props:
            found.append(f"overrides property {rel or '/'}:{p}")
    for name, child in frag.children.items():
        if name in stock.children:
            conflicts(child, stock.children[name], f"{rel}/{name}", found)


def classify_file(path: str, base: fdtlib.Fdt, stock: dict[str, dtsfrag.BodyNode]):
    labels = base.labels()
    paths = set(base.node_map())
    text = open(path, encoding="utf-8").read()
    reasons: list[str] = []
    blocks = dtsfrag.iter_ref_blocks(text)
    if not blocks:
        reasons.append("no &label blocks found")
    for b in blocks:
        if b.kind == "label":
            target = labels.get(b.ref)
            if not target:
                reasons.append(f"label &{b.ref} not present in base DTB")
                continue
        else:
            target = b.ref
            if target not in paths:
                reasons.append(f"path &{{ {target} }} not present in base DTB (dtbo-created?)")
                continue
        body = dtsfrag.parse_body_tree(b.body)
        stock_node = stock.get(target)
        if stock_node is not None:
            found: list[str] = []
            conflicts(body, stock_node, "", found)
            if found:
                reasons.extend(found[:6])
        # /delete-* works in a source merge.  It is only unsafe for path B
        # if the stock DTBO re-creates the property/node at LK apply time.
        for m in dtsfrag.DELETE_RE.finditer(b.body):
            kind, name = m.group(2), m.group(3).strip()
            if stock_node is None:
                continue
            if kind == "delete-property" and name in stock_node.props:
                reasons.append(f"stock DTBO re-adds property {target}:{name}")
            elif kind == "delete-node" and name in stock_node.children:
                reasons.append(f"stock DTBO re-adds node {target}/{name}")
    return reasons


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--base-dtb", required=True)
    ap.add_argument("--stock-dtbo", required=True, help="extracted stock entryN.dtb")
    ap.add_argument("--fragment", action="append", required=True)
    ap.add_argument("--json", default=None)
    args = ap.parse_args(argv)

    base = fdtlib.load(args.base_dtb)
    stock = stock_requirements(args.stock_dtbo, base)

    report = {"safe": [], "unsafe": {}}
    for path in args.fragment:
        try:
            reasons = classify_file(path, base, stock)
        except (dtsfrag.DtsError, OSError) as exc:
            reasons = [f"parse error: {exc}"]
        if reasons:
            report["unsafe"][path] = reasons
            print(f"UNSAFE\t{path}\t" + "; ".join(reasons))
        else:
            report["safe"].append(path)
            print(f"SAFE\t{path}")

    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=2)
            f.write("\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

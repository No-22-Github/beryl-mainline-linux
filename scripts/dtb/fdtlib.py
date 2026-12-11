#!/usr/bin/env python3
"""Minimal, dependency-free flattened device tree (FDT / DTB) reader.

Only what the DTB/DTBO pipeline needs:
  * header + memory reservation map parsing
  * full node/property traversal
  * label (__symbols__) extraction
  * phandle-reference normalisation for semantic comparisons

Deliberately not a writer: packing is done by dtc / fdtoverlay.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field

FDT_MAGIC = 0xD00DFEED
DTBO_MAGIC = 0xD7B7AB1E

FDT_BEGIN_NODE = 0x1
FDT_END_NODE = 0x2
FDT_PROP = 0x3
FDT_NOP = 0x4
FDT_END = 0x9


class FdtError(Exception):
    pass


@dataclass
class FdtHeader:
    magic: int
    totalsize: int
    off_dt_struct: int
    off_dt_strings: int
    off_mem_rsvmap: int
    version: int
    last_comp_version: int
    boot_cpuid_phys: int
    size_dt_strings: int
    size_dt_struct: int

    @classmethod
    def parse(cls, blob: bytes) -> "FdtHeader":
        if len(blob) < 40:
            raise FdtError("blob shorter than FDT header")
        fields = struct.unpack(">10I", blob[:40])
        hdr = cls(*fields)
        if hdr.magic != FDT_MAGIC:
            raise FdtError(f"bad FDT magic {hdr.magic:#x}")
        if hdr.totalsize > len(blob):
            raise FdtError(
                f"header totalsize {hdr.totalsize} exceeds buffer {len(blob)}"
            )
        return hdr


@dataclass
class FdtNode:
    name: str
    path: str
    props: dict[str, bytes] = field(default_factory=dict)
    children: list["FdtNode"] = field(default_factory=list)

    def child(self, name: str) -> "FdtNode | None":
        for c in self.children:
            if c.name == name:
                return c
        return None


class Fdt:
    def __init__(self, blob: bytes):
        self.blob = blob
        self.hdr = FdtHeader.parse(blob)
        self.mem_rsvmap = self._parse_mem_rsvmap()
        self.root = self._parse_tree()

    # -- parsing ---------------------------------------------------------
    def _parse_mem_rsvmap(self) -> list[tuple[int, int]]:
        out = []
        off = self.hdr.off_mem_rsvmap
        while True:
            if off + 16 > len(self.blob):
                raise FdtError("truncated memory reservation map")
            addr, size = struct.unpack(">QQ", self.blob[off : off + 16])
            off += 16
            if addr == 0 and size == 0:
                return out
            out.append((addr, size))

    def _parse_tree(self) -> FdtNode:
        b = self.blob
        off = self.hdr.off_dt_struct
        end = off + self.hdr.size_dt_struct
        strings_base = self.hdr.off_dt_strings
        stack: list[FdtNode] = []
        root: FdtNode | None = None

        def align4(x: int) -> int:
            return (x + 3) & ~3

        while off + 4 <= end:
            (token,) = struct.unpack(">I", b[off : off + 4])
            off += 4
            if token == FDT_BEGIN_NODE:
                nul = b.index(b"\x00", off)
                name = b[off:nul].decode("ascii", "replace")
                off = align4(nul + 1)
                if stack:
                    path = stack[-1].path.rstrip("/") + "/" + name
                else:
                    path = "/"
                node = FdtNode(name=name if name else "/", path=path)
                if stack:
                    stack[-1].children.append(node)
                else:
                    root = node
                stack.append(node)
            elif token == FDT_END_NODE:
                if not stack:
                    raise FdtError("unbalanced END_NODE")
                stack.pop()
            elif token == FDT_PROP:
                if not stack:
                    raise FdtError("property outside node")
                (length, nameoff) = struct.unpack(">II", b[off : off + 8])
                off += 8
                value = b[off : off + length]
                off = align4(off + length)
                name_end = b.index(b"\x00", strings_base + nameoff)
                pname = b[strings_base + nameoff : name_end].decode(
                    "ascii", "replace"
                )
                stack[-1].props[pname] = value
            elif token == FDT_NOP:
                continue
            elif token == FDT_END:
                break
            else:
                raise FdtError(f"unknown FDT token {token:#x} at {off - 4:#x}")
        if root is None:
            raise FdtError("no root node")
        return root

    # -- helpers ---------------------------------------------------------
    def walk(self):
        """Yield every node depth-first."""
        stack = [self.root]
        while stack:
            n = stack.pop()
            yield n
            stack.extend(reversed(n.children))

    def node_map(self) -> dict[str, FdtNode]:
        return {n.path: n for n in self.walk()}

    def labels(self) -> dict[str, str]:
        """Return label -> node path from __symbols__ (empty if absent)."""
        sym = self.root.child("__symbols__")
        if sym is None:
            return {}
        out = {}
        for name, raw in sym.props.items():
            out[name] = raw.rstrip(b"\x00").decode("ascii", "replace")
        return out

    def label_paths(self) -> dict[str, str]:
        """Resolve labels to the node paths they point at.

        __symbols__ values are paths inside this blob; for an overlay they
        point into /fragment@N/__overlay__/...; for a base tree they point at
        the labelled node itself.
        """
        return self.labels()

    def resolve_path(self, raw: bytes) -> str:
        return raw.rstrip(b"\x00").decode("ascii", "replace")

    def to_text(self, exclude_metadata: bool = False) -> str:
        """Canonical, deterministic text dump for semantic diffs.

        Phandle values are left as-is (they are meaningful); ``exclude_metadata``
        drops __symbols__/__fixups__/__local_fixups__ so an overlay entry can be
        diffed against its expanded form.
        """
        lines: list[str] = ["/dts-v1/;"]

        def emit(node: FdtNode, depth: int) -> None:
            if exclude_metadata and node.name in (
                "__symbols__",
                "__fixups__",
                "__local_fixups__",
            ):
                return
            ind = "\t" * depth
            lines.append(f"{ind}{node.name} {{")
            for pname, val in node.props.items():
                lines.append(f"{ind}\t{pname} = <{val.hex()}>;")
            for c in node.children:
                emit(c, depth + 1)
            lines.append(f"{ind}}};")

        emit(self.root, 0)
        return "\n".join(lines) + "\n"


def load(path: str) -> Fdt:
    with open(path, "rb") as f:
        return Fdt(f.read())


def is_fdt(blob: bytes) -> bool:
    return len(blob) >= 4 and struct.unpack(">I", blob[:4])[0] == FDT_MAGIC

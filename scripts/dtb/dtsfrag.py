#!/usr/bin/env python3
"""Parse and rewrite DTS fragment sources for the beryl DTB/DTBO pipeline.

Three operations are needed because the two flashable paths have different
source shapes:

  * source merge (vendor_boot DTB):
        base.dts  +  "&label { ... };" blocks      -> one flat DTS
  * DTBO entry append (dtbo_a):
        overlay DTS (fragment@N/__overlay__)  +  "&label" blocks
                                          -> overlay DTS with extra fragments
  * stock-DTBO -> source fragments (analysis / --stock-dtbo merge):
        decompiled overlay DTS  ->  "&label { ... };" blocks

The scanner understands comments, quoted strings and nested braces; it does
not require the files to be machine-generated.
"""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass

LABEL_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
META_NODES = ("__symbols__", "__fixups__", "__local_fixups__")


class DtsError(Exception):
    pass


# ---------------------------------------------------------------------------
# node-body parser (names only; values stay opaque)
# ---------------------------------------------------------------------------
@dataclass
class BodyNode:
    props: list[str]
    children: dict[str, "BodyNode"]

    def merged(self, other: "BodyNode") -> "BodyNode":
        props = list(self.props)
        for p in other.props:
            if p not in props:
                props.append(p)
        children = dict(self.children)
        for name, child in other.children.items():
            if name in children:
                children[name] = children[name].merged(child)
            else:
                children[name] = child
        return BodyNode(props, children)


def _node_header_name(head: str) -> str:
    head = head.strip()
    if "/omit-if-no-ref/" in head:
        head = head.split("/omit-if-no-ref/", 1)[1].strip()
    if ":" in head:
        head = head.rsplit(":", 1)[1].strip()
    return head


def _prop_name(head: str) -> str | None:
    head = head.strip()
    if not head or head.startswith("/"):
        return None
    m = re.match(r"([A-Za-z0-9,._+?#-]+)", head)
    return m.group(1) if m else None


def parse_body_tree(body: str) -> BodyNode:
    """Parse the statements inside a node body into names only."""
    node = BodyNode([], {})
    i, n = 0, len(body)
    while i < n:
        while i < n and body[i].isspace():
            i += 1
        if i >= n:
            break
        if body.startswith("/*", i) or body.startswith("//", i):
            i = _skip_comment(body, i)
            continue
        if body[i] == ";":
            i += 1
            continue
        start = i
        while i < n:
            c = body[i]
            if c == '"':
                i = _skip_string(body, i)
                continue
            if body.startswith("/*", i) or body.startswith("//", i):
                i = _skip_comment(body, i)
                continue
            if c in "{;":
                break
            i += 1
        if i >= n:
            break
        head = body[start:i]
        if body[i] == "{":
            close = match_brace(body, i)
            name = _node_header_name(head)
            if not name:
                raise DtsError(f"cannot parse node header {head!r}")
            child = parse_body_tree(body[i + 1 : close])
            if name in node.children:
                node.children[name] = node.children[name].merged(child)
            else:
                node.children[name] = child
            i = close + 1
            while i < n and body[i].isspace():
                i += 1
            if i < n and body[i] == ";":
                i += 1
        else:  # ';'
            pname = _prop_name(head)
            if pname and pname not in node.props:
                node.props.append(pname)
            i += 1
    return node


def iter_body_paths(node: BodyNode, prefix: str = ""):
    yield prefix or "/", node
    for name, child in node.children.items():
        yield from iter_body_paths(child, f"{prefix}/{name}" if prefix else f"/{name}")


# ---------------------------------------------------------------------------
# low level scanning
# ---------------------------------------------------------------------------
def _skip_string(text: str, i: int) -> int:
    """i points at the opening quote; return index just past the closing quote."""
    i += 1
    n = len(text)
    while i < n:
        c = text[i]
        if c == "\\":
            i += 2
            continue
        if c == '"':
            return i + 1
        i += 1
    raise DtsError("unterminated string")


def _skip_comment(text: str, i: int) -> int:
    n = len(text)
    if text.startswith("/*", i):
        end = text.find("*/", i + 2)
        if end < 0:
            raise DtsError("unterminated block comment")
        return end + 2
    if text.startswith("//", i):
        end = text.find("\n", i + 2)
        return n if end < 0 else end + 1
    raise DtsError("not a comment")


def match_brace(text: str, open_idx: int) -> int:
    """Return the index of the '}' matching text[open_idx] == '{'."""
    if text[open_idx] != "{":
        raise DtsError(f"expected '{{' at {open_idx}")
    depth = 0
    i = open_idx
    n = len(text)
    while i < n:
        c = text[i]
        if c == '"':
            i = _skip_string(text, i)
            continue
        if c == "/" and i + 1 < n and text[i + 1] in "*/":
            i = _skip_comment(text, i)
            continue
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    raise DtsError("unbalanced braces")


def indent_block(body: str, prefix: str) -> str:
    out = []
    for line in body.splitlines(keepends=True):
        if line.strip() == "":
            out.append(line)
        else:
            out.append(prefix + line)
    return "".join(out)


def dedent_tabs(body: str, count: int) -> str:
    out = []
    for line in body.splitlines(keepends=True):
        removed = 0
        while removed < count and line.startswith("\t"):
            line = line[1:]
            removed += 1
        out.append(line)
    return "".join(out)


# ---------------------------------------------------------------------------
# metadata stripping
# ---------------------------------------------------------------------------
def strip_metadata(text: str) -> tuple[str, list[str]]:
    """Remove /__symbols__, /__fixups__, /__local_fixups__ source nodes.

    dtc regenerates them when compiling with -@, but leaves duplicates (and
    hundreds of "label already exists" warnings) if the decompiled copies are
    still present.  Removing them keeps the compile clean.
    """
    removed: list[str] = []
    while True:
        m = re.search(
            r"(?m)^[ \t]*(__symbols__|__fixups__|__local_fixups__)[ \t]*\{", text
        )
        if not m:
            break
        open_idx = text.index("{", m.start())
        close_idx = match_brace(text, open_idx)
        end = close_idx + 1
        # swallow trailing ';' and the rest of the line
        while end < len(text) and text[end] in " \t":
            end += 1
        if end < len(text) and text[end] == ";":
            end += 1
        if end < len(text) and text[end] == "\n":
            end += 1
        # swallow the indentation/newline before the node
        start = text.rfind("\n", 0, m.start()) + 1
        removed.append(m.group(1))
        text = text[:start] + text[end:]
    return text, removed


# ---------------------------------------------------------------------------
# top-level &label { ... }; blocks
# ---------------------------------------------------------------------------
@dataclass
class RefBlock:
    kind: str  # "label" or "path"
    ref: str
    body: str
    start: int
    end: int


def iter_ref_blocks(text: str) -> list[RefBlock]:
    """Collect top-level &label / &{/path} blocks (outside the root node)."""
    blocks: list[RefBlock] = []
    depth = 0
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        if c == '"':
            i = _skip_string(text, i)
            continue
        if c == "/" and i + 1 < n and text[i + 1] in "*/":
            i = _skip_comment(text, i)
            continue
        if c == "{":
            depth += 1
            i += 1
            continue
        if c == "}":
            depth -= 1
            if depth < 0:
                raise DtsError("unbalanced '}'")
            i += 1
            continue
        if c == "&" and depth == 0:
            start = i
            i += 1
            if i < n and text[i] == "{":
                close = match_brace(text, i)  # path reference braces
                ref = text[i + 1 : close].strip()
                kind = "path"
                i = close + 1
            else:
                m = LABEL_RE.match(text, i)
                if not m:
                    raise DtsError(f"bad '&' reference near {start}: {text[start:start+40]!r}")
                ref = m.group(0)
                kind = "label"
                i = m.end()
            while i < n and text[i].isspace():
                i += 1
            if i >= n or text[i] != "{":
                raise DtsError(f"'&{ref}' is not followed by '{{'")
            body_open = i
            body_close = match_brace(text, body_open)
            body = text[body_open + 1 : body_close]
            end = body_close + 1
            while end < n and text[end] in " \t":
                end += 1
            if end < n and text[end] == ";":
                end += 1
            blocks.append(RefBlock(kind, ref, body, start, end))
            i = end
            continue
        i += 1
    if depth != 0:
        raise DtsError("unbalanced braces in input")
    return blocks


def check_fragments(text: str) -> tuple[int, list[RefBlock]]:
    return len(iter_ref_blocks(text)), iter_ref_blocks(text)


# ---------------------------------------------------------------------------
# emit: &label blocks -> explicit overlay fragments
# ---------------------------------------------------------------------------
DELETE_RE = re.compile(
    r"(?m)^([ \t]*)/(delete-property|delete-node)/[ \t]+([^;]+);"
)


def strip_delete_directives(body: str) -> tuple[str, list[str]]:
    """Comment out /delete-* directives and return what was dropped.

    dtc only honours these while building the tree it compiles; inside a
    /plugin/ overlay the target is the overlay's own fragment node, so a
    delete of a property that lives in the base is silently dropped.  Make
    that visible instead of shipping a no-op.
    """
    dropped = []

    def repl(m: re.Match) -> str:
        dropped.append(f"/{m.group(2)}/ {m.group(3).strip()}")
        return f"{m.group(1)}/* DROPPED in overlay: /{m.group(2)}/ {m.group(3).strip()}; */"

    return DELETE_RE.sub(repl, body), dropped


def to_overlay_fragments(text: str, start_index: int = 0) -> str:
    blocks = iter_ref_blocks(text)
    idx = start_index
    out: list[str] = []
    for b in blocks:
        if b.kind == "label":
            target = f"\t\ttarget = <&{b.ref}>;\n"
            desc = f"&{b.ref}"
        else:
            target = f'\t\ttarget-path = "{b.ref}";\n'
            desc = f"&{{ {b.ref} }}"
        body = indent_block(b.body, "\t\t")
        body, dropped = strip_delete_directives(body)
        if not body.endswith("\n"):
            body += "\n"
        note = ""
        if dropped:
            note = (
                "\t\t/* WARNING: this overlay cannot delete base properties;\n"
                "\t\t * dropped at LK apply time: "
                + ", ".join(dropped)
                + "\n\t\t * use the vendor_boot source merge for deletes. */\n"
            )
        out.append(
            f"\t/* appended from fragment targeting {desc} */\n"
            f"\tfragment@{idx} {{\n"
            f"{target}"
            f"\t\t__overlay__ {{\n"
            f"{note}"
            f"{body}"
            f"\t\t}};\n"
            f"\t}};\n"
        )
        idx += 1
    return "\n".join(out)


def insert_into_root(text: str, addition: str) -> str:
    """Insert text as the last children of the root node."""
    if not addition:
        return text
    m = re.search(r"(?m)^[ \t]*/[ \t]*\{", text)
    if not m:
        raise DtsError("no root node ('/ {') found")
    open_idx = text.index("{", m.start())
    close_idx = match_brace(text, open_idx)
    line_start = text.rfind("\n", 0, close_idx) + 1
    if line_start <= open_idx:
        line_start = close_idx
    if not addition.endswith("\n"):
        addition += "\n"
    return text[:line_start] + addition + text[line_start:]


def make_plugin(fragment_sources: list[str]) -> str:
    """Build a fresh /plugin/ overlay DTS from &label fragment files."""
    body_parts = []
    for path in fragment_sources:
        with open(path, "r", encoding="utf-8") as f:
            body_parts.append(f.read())
    frags = to_overlay_fragments("\n".join(body_parts), start_index=0)
    return "/dts-v1/;\n/plugin/;\n\n/ {\n" + frags + "};\n"


# ---------------------------------------------------------------------------
# emit: decompiled overlay -> &label blocks
# ---------------------------------------------------------------------------
def overlay_to_fragments(text: str, base_labels: set[str] | None = None) -> str:
    base_labels = base_labels or set()
    root_m = re.search(r"(?m)^[ \t]*/[ \t]*\{", text)
    if not root_m:
        raise DtsError("no root node in overlay DTS")
    root_open = text.index("{", root_m.start())
    root_close = match_brace(text, root_open)

    out: list[str] = []
    for m in re.finditer(r"(?m)^\t([A-Za-z0-9_@,.-]+)[ \t]*\{", text):
        if m.start() < root_open or m.start() > root_close:
            continue
        name = m.group(1)
        if not name.startswith("fragment@"):
            continue
        f_open = text.index("{", m.start())
        f_close = match_brace(text, f_open)
        block = text[f_open + 1 : f_close]

        tm = re.search(r"\btarget\s*=\s*<&([A-Za-z_][A-Za-z0-9_]*)>\s*;", block)
        pm = re.search(r'\btarget-path\s*=\s*"([^"]*)"\s*;', block)
        if tm:
            ref_kind, ref = "label", tm.group(1)
        elif pm:
            ref_kind, ref = "path", pm.group(1)
        else:
            raise DtsError(f"{name}: no target/target-path")

        om = re.search(r"(?m)^\t\t__overlay__[ \t]*\{", block)
        if not om:
            raise DtsError(f"{name}: no __overlay__")
        o_open = block.index("{", om.start())
        o_close = match_brace(block, o_open)
        body = dedent_tabs(block[o_open + 1 : o_close], 2)

        if ref_kind == "label":
            header = f"/* {name}: target &{ref}"
            tail = f"&{ref} {{"
        else:
            header = f'/* {name}: target-path "{ref}"'
            tail = f"&{{ {ref} }} {{"
        if base_labels and ref_kind == "label" and ref in base_labels:
            header += " (base label)"
        header += " */"

        out.append(f"{header}\n{tail}{body}}};\n")

    merged = "\n".join(out)

    # Rename overlay-local labels that collide with base labels (mtee is the
    # only such case in the stock beryl DTBO).  References inside the emitted
    # text are rewritten too.
    renamed = []
    if base_labels:
        local = set(re.findall(r"(?m)^[ \t]*([A-Za-z_][A-Za-z0-9_]*)[ \t]*:", merged))
        for lab in sorted(local & base_labels):
            new = lab + "_ovl"
            merged = re.sub(
                rf"(?m)^([ \t]*){re.escape(lab)}([ \t]*:)",
                rf"\g<1>{new}\g<2>",
                merged,
            )
            merged = re.sub(rf"&{re.escape(lab)}\b", f"&{new}", merged)
            renamed.append((lab, new))

    if renamed:
        note = "/* NOTE: renamed colliding overlay labels: " + ", ".join(
            f"{a} -> {b}" for a, b in renamed
        ) + " */\n"
        merged = note + merged
    return merged


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def read_text(path: str) -> str:
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def write_text(path: str, text: str) -> None:
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def labels_from_dts(path: str) -> set[str]:
    return set(
        re.findall(r"(?m)^[ \t]*([A-Za-z_][A-Za-z0-9_]*)[ \t]*:", read_text(path))
    )


def cmd_strip(args: argparse.Namespace) -> int:
    text, removed = strip_metadata(read_text(args.input))
    write_text(args.output, text)
    if removed:
        print(f"stripped {len(removed)} metadata node(s): {', '.join(sorted(set(removed)))}")
    return 0


def cmd_check(args: argparse.Namespace) -> int:
    text = read_text(args.input)
    blocks = iter_ref_blocks(text)
    labels = sum(1 for b in blocks if b.kind == "label")
    paths = len(blocks) - labels
    print(f"{args.input}: {len(blocks)} reference block(s): {labels} label, {paths} path")
    for b in blocks:
        print(f"  &{b.ref}" if b.kind == "label" else f"  &{{ {b.ref} }}")
    return 0


def cmd_to_overlay(args: argparse.Namespace) -> int:
    overlay = read_text(args.input) if args.input else ""
    frag_text = "\n".join(read_text(p) for p in args.fragments)
    used = [int(x) for x in re.findall(r"(?m)^[ \t]*fragment@(\d+)\s*\{", overlay)]
    start = args.start_index if args.start_index is not None else (max(used) + 1 if used else 0)
    addition = to_overlay_fragments(frag_text, start_index=start)
    out = insert_into_root(overlay, addition)
    write_text(args.output, out)
    n = len(iter_ref_blocks(frag_text))
    print(f"inserted {n} fragment(s) (fragment@{start}..) into {args.input} -> {args.output}")
    return 0


def cmd_from_overlay(args: argparse.Namespace) -> int:
    base_labels = labels_from_dts(args.base_dts) if args.base_dts else set()
    out = overlay_to_fragments(read_text(args.input), base_labels)
    write_text(args.output, out)
    print(f"converted overlay fragments -> {args.output}")
    return 0


def cmd_make_plugin(args: argparse.Namespace) -> int:
    out = make_plugin(args.fragments)
    write_text(args.output, out)
    print(f"wrote plugin overlay source {args.output}")
    return 0


def cmd_extract(args: argparse.Namespace) -> int:
    """Dump the &label blocks of a fragment file verbatim (validation helper)."""
    blocks = iter_ref_blocks(read_text(args.input))
    out = []
    for b in blocks:
        ref = f"&{b.ref}" if b.kind == "label" else f"&{{ {b.ref} }}"
        out.append(f"{ref} {{{b.body}}};")
    write_text(args.output, "\n".join(out) + "\n")
    print(f"{len(blocks)} block(s) -> {args.output}")
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("strip", help="remove __symbols__/__fixups__/__local_fixups__")
    p.add_argument("--input", required=True)
    p.add_argument("--output", required=True)
    p.set_defaults(func=cmd_strip)

    p = sub.add_parser("check", help="validate &label blocks")
    p.add_argument("--input", required=True)
    p.set_defaults(func=cmd_check)

    p = sub.add_parser("to-overlay", help="append &label blocks to an overlay DTS")
    p.add_argument("--input", required=True, help="decompiled overlay DTS")
    p.add_argument("--output", required=True)
    p.add_argument("--fragments", nargs="+", required=True)
    p.add_argument("--start-index", type=int, default=None)
    p.set_defaults(func=cmd_to_overlay)

    p = sub.add_parser("from-overlay", help="convert overlay fragments to &label blocks")
    p.add_argument("--input", required=True, help="decompiled overlay DTS")
    p.add_argument("--output", required=True)
    p.add_argument("--base-dts", default=None)
    p.set_defaults(func=cmd_from_overlay)

    p = sub.add_parser("make-plugin", help="build a fresh /plugin/ DTS")
    p.add_argument("--output", required=True)
    p.add_argument("--fragments", nargs="+", required=True)
    p.set_defaults(func=cmd_make_plugin)

    p = sub.add_parser("extract", help="normalise a fragment file")
    p.add_argument("--input", required=True)
    p.add_argument("--output", required=True)
    p.set_defaults(func=cmd_extract)

    args = ap.parse_args(argv)
    try:
        return args.func(args)
    except (DtsError, OSError) as exc:
        print(f"dtsfrag: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

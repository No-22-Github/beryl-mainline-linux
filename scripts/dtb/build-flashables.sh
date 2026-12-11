#!/bin/bash
# build-flashables.sh - build both DTB/DTBO delivery paths (no flashing).
#
#   path A: dtbo_a  - stock DTBO entry + appended feature fragments
#   path B: vendor_boot_a - base DTB + feature fragments (dtbo_a stays stock)
#   path C: runtime overlay .dtbo (kernel-API / legacy configfs fallback)
#
# Both A and B are built so the supervisor can pick one.  The manifest prints
# the exact fastboot commands and the recovery commands.
#
# Usage:
#   scripts/dtb/build-flashables.sh               # kernel/dts/fragments (working set)
#   scripts/dtb/build-flashables.sh \
#       --fragment-dir kernel/dts/fragments/touch --fragment-dir kernel/dts/fragments/keys
#   scripts/dtb/build-flashables.sh --skip-dtbo --skip-runtime
#
# Requires local dtc/fdtdump/python3.  Does not run docker, make or flash.
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
export PYTHONPATH="$SCRIPT_DIR${PYTHONPATH:+:$PYTHONPATH}"

OUT_DIR="$SCRIPT_DIR/out"
BASE_DTS="$ROOT/kernel/dts/stock_mt6855_beryl_simplefb.dts"
DTBO_IMAGE="${DTBO_IMAGE:-$ROOT/prebuilt/stock-dtbo_a.img}"
DTBO_PAD=$((0x800000))
FRAG_ARGS=()
DO_DTBO=1
DO_VENDOR=1
DO_RUNTIME=1

die() { echo "build-flashables: $*" >&2; exit 1; }
say() { echo "build-flashables: $*" >&2; }

usage() { sed -n '2,20p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --base) BASE_DTS="$2"; shift 2 ;;
        --dtbo-image) DTBO_IMAGE="$2"; shift 2 ;;
        --dtbo-pad) DTBO_PAD="$2"; shift 2 ;;
        --fragment-dir) FRAG_ARGS+=(--fragment-dir "$2"); shift 2 ;;
        --fragment) FRAG_ARGS+=(--fragment "$2"); shift 2 ;;
        --skip-dtbo) DO_DTBO=0; shift ;;
        --skip-vendor-boot) DO_VENDOR=0; shift ;;
        --skip-runtime) DO_RUNTIME=0; shift ;;
        -h|--help) usage 0 ;;
        *) die "unknown argument: $1" ;;
    esac
done

# default: the verified working set; WIP fragments live in kernel/dts/fragments-wip
if [[ ${#FRAG_ARGS[@]} -eq 0 ]]; then
    FRAG_ARGS=(--fragment-dir "$ROOT/kernel/dts/fragments")
fi

command -v dtc >/dev/null || die "dtc not found"
command -v fdtdump >/dev/null || die "fdtdump not found"
command -v python3 >/dev/null || die "python3 not found"
[[ -f "$BASE_DTS" ]] || die "base DTS not found: $BASE_DTS"
[[ -f "$DTBO_IMAGE" ]] || die "dtbo image not found: $DTBO_IMAGE"

mkdir -p "$OUT_DIR"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/beryl-flashables.XXXXXX")
trap 'rm -rf "$TMP"' EXIT

# The fragment list is produced by merge-dts.sh so both paths see the same
# files in the same deterministic order.
FRAG_LIST=$("$SCRIPT_DIR/merge-dts.sh" "${FRAG_ARGS[@]}" --list-fragments)
FRAGS=()
if [[ -n "$FRAG_LIST" ]]; then
    while IFS= read -r line; do FRAGS+=("$line"); done <<< "$FRAG_LIST"
fi
say "fragments: ${#FRAGS[@]}"
for f in "${FRAGS[@]+"${FRAGS[@]}"}"; do say "  ${f#$ROOT/}"; done
SAFE_FRAGS=()
UNSAFE_FRAGS=()

sha256_file() {
    python3 - "$1" <<'PY'
import hashlib, sys
print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())
PY
}

# ===========================================================================
# stage 0: unpack the stock dtbo entry (needed by both paths)
# ===========================================================================
STOCK_DIR="$OUT_DIR/dtbo-stock"
if [[ "$DO_DTBO" -eq 1 || "$DO_VENDOR" -eq 1 ]]; then
    rm -rf "$STOCK_DIR"
    python3 "$SCRIPT_DIR/unpack-dtbo.py" "$DTBO_IMAGE" --decompile --outdir "$STOCK_DIR" >/dev/null
    say "stock dtbo entry: $STOCK_DIR/entry0.dtb ($(sha256_file "$STOCK_DIR/entry0.dtb"))"
fi

# ===========================================================================
# path A: dtbo_a = stock entry + appended fragments
# ===========================================================================
if [[ "$DO_DTBO" -eq 1 ]]; then
    say "=== path A: dtbo_a ==="
    NEW_DIR="$OUT_DIR/dtbo-new"
    rm -rf "$NEW_DIR"
    mkdir -p "$NEW_DIR"

    if [[ ${#FRAGS[@]} -gt 0 ]]; then
        python3 "$SCRIPT_DIR/dtsfrag.py" to-overlay \
            --input "$STOCK_DIR/entry0.dts" --output "$NEW_DIR/entry0.dts" \
            --fragments "${FRAGS[@]}"
    else
        cp "$STOCK_DIR/entry0.dts" "$NEW_DIR/entry0.dts"
        say "no fragments: path A reproduces the stock entry"
    fi

    if ! dtc -@ -I dts -O dtb -o "$NEW_DIR/entry0.dtb" "$NEW_DIR/entry0.dts" \
            2> "$NEW_DIR/dtc.log"; then
        cat "$NEW_DIR/dtc.log" >&2
        die "dtbo entry DTS does not compile"
    fi
    if grep -q 'ERROR' "$NEW_DIR/dtc.log"; then
        grep 'ERROR' "$NEW_DIR/dtc.log" >&2
        die "dtc errors in dtbo entry"
    fi
    say "dtbo entry: $(grep -c 'Warning' "$NEW_DIR/dtc.log" || true) dtc warnings (expected)"

    python3 "$SCRIPT_DIR/pack-dtbo.py" \
        --entry "$NEW_DIR/entry0.dtb:0:0" --pad-to "$DTBO_PAD" \
        -o "$OUT_DIR/dtbo_a-beryl.img"

    # verify: stock content must be intact, only __fixups__ may grow
    python3 - "$STOCK_DIR/entry0.dtb" "$NEW_DIR/entry0.dtb" <<'PY'
import sys
import fdtlib
a = fdtlib.load(sys.argv[1])
b = fdtlib.load(sys.argv[2])
am, bm = a.node_map(), b.node_map()
missing = set(am) - set(bm)
if missing:
    raise SystemExit(f"FAIL: appended entry lost nodes: {sorted(missing)[:5]}")
changed = []
for p in am:
    if am[p].props != bm[p].props:
        # dtc regenerates these three when fragments are appended
        if p in ("/__fixups__", "/__symbols__", "/__local_fixups__"):
            continue
        changed.append(p)
if changed:
    raise SystemExit(f"FAIL: stock properties changed at {changed[:5]}")
print(f"path A verified: {len(am)} -> {len(bm)} nodes, "
      f"{sum(1 for n in b.root.children if n.name.startswith('fragment@'))} fragments")
PY
    say "path A: $OUT_DIR/dtbo_a-beryl.img ($(sha256_file "$OUT_DIR/dtbo_a-beryl.img"))"

    # ---- signature canary: stock entry content, unsigned, full partition ----
    python3 "$SCRIPT_DIR/pack-dtbo.py" \
        --entry "$STOCK_DIR/entry0.dtb:0:0" --pad-to "$DTBO_PAD" \
        -o "$OUT_DIR/dtbo_a-repacked-stock.img" >/dev/null
    say "canary 1: $OUT_DIR/dtbo_a-repacked-stock.img (same DTBO, no MTK/AVB tail)"

    # ---- target-path canary: stock entry + harmless test fragment ----
    TEST_FRAG="$SCRIPT_DIR/tests/test-fragment.dts"
    if [[ -f "$TEST_FRAG" ]]; then
        CANARY_DIR="$OUT_DIR/dtbo-canary"
        mkdir -p "$CANARY_DIR"
        python3 "$SCRIPT_DIR/dtsfrag.py" to-overlay \
            --input "$STOCK_DIR/entry0.dts" --output "$CANARY_DIR/entry0.dts" \
            --fragments "$TEST_FRAG" >/dev/null
        dtc -@ -I dts -O dtb -o "$CANARY_DIR/entry0.dtb" "$CANARY_DIR/entry0.dts" \
            2> "$CANARY_DIR/dtc.log" || { cat "$CANARY_DIR/dtc.log" >&2; die "canary DTS does not compile"; }
        python3 "$SCRIPT_DIR/pack-dtbo.py" \
            --entry "$CANARY_DIR/entry0.dtb:0:0" --pad-to "$DTBO_PAD" \
            -o "$OUT_DIR/dtbo_a-canary-test.img" >/dev/null
        say "canary 2: $OUT_DIR/dtbo_a-canary-test.img (adds /linux,test-node via target-path)"
    fi
fi

# ===========================================================================
# path B: vendor_boot DTB = base + fragments (dtbo_a NOT baked in)
# ===========================================================================
if [[ "$DO_VENDOR" -eq 1 ]]; then
    say "=== path B: vendor_boot DTB ==="
    VB_DIR="$OUT_DIR/vendor-boot"
    mkdir -p "$VB_DIR"

    # LK re-applies dtbo_a after the vendor_boot DTB, so only fragments that
    # do not depend on / collide with dtbo_a-created nodes/properties can be
    # baked into the base.  Classify against the pristine base + stock entry.
    python3 "$SCRIPT_DIR/dtsfrag.py" strip --input "$BASE_DTS" --output "$TMP/base-stripped.dts"
    dtc -@ -I dts -O dtb -o "$TMP/base.dtb" "$TMP/base-stripped.dts" 2>/dev/null \
        || die "base DTS does not compile"

    SAFE_FRAGS=()
    UNSAFE_FRAGS=()
    if [[ ${#FRAGS[@]} -gt 0 ]]; then
        CLASSIFY_ARGS=()
        for f in "${FRAGS[@]}"; do CLASSIFY_ARGS+=(--fragment "$f"); done
        CLASSIFY_OUT=$(python3 "$SCRIPT_DIR/classify-fragments.py" \
            --base-dtb "$TMP/base.dtb" --stock-dtbo "$STOCK_DIR/entry0.dtb" \
            "${CLASSIFY_ARGS[@]}")
        while IFS=$'\t' read -r tag path reason; do
            [[ -n "$tag" ]] || continue
            case "$tag" in
                SAFE) SAFE_FRAGS+=("$path") ;;
                UNSAFE)
                    UNSAFE_FRAGS+=("$path")
                    say "path B excludes ${path#$ROOT/}: $reason"
                    ;;
            esac
        done <<< "$CLASSIFY_OUT"
    fi

    MERGE_B_ARGS=()
    for f in "${SAFE_FRAGS[@]+"${SAFE_FRAGS[@]}"}"; do MERGE_B_ARGS+=(--fragment "$f"); done
    if [[ ${#SAFE_FRAGS[@]} -eq 0 ]]; then
        say "path B: no base-safe fragments; the image will carry the pristine base DTB"
    fi
    "$SCRIPT_DIR/merge-dts.sh" "${MERGE_B_ARGS[@]+"${MERGE_B_ARGS[@]}"}" \
        --out-dir "$VB_DIR" --name beryl-merged

    python3 "$SCRIPT_DIR/pack-dtbo.py" \
        --entry "$VB_DIR/beryl-merged.dtb:0:0" -o "$VB_DIR/beryl-dt.img"

    # 512-byte empty newc cpio fragment, byte-identical to the current image's
    python3 - "$VB_DIR/empty_vendor_ramdisk.cpio" <<'PY'
import sys
fields = [0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 11, 0]  # mode/uid/... all zero
hdr = b"070701" + b"".join(f"{v:08x}".encode() for v in fields)
body = b"TRAILER!!!\x00"
data = hdr + body + b"\x00" * ((-len(hdr) - len(body)) % 512)
open(sys.argv[1], "wb").write(data)
PY

    cat > "$VB_DIR/bootconfig" <<'EOF'
kernel.rcu_nocbs=all
kernel.rcutree.enable_rcu_lazy=1
kernel.rcupdate.rcu_cpu_stall_cputime=1
EOF

    VENDOR_CMDLINE="bootopt=64S3,32N2,64N2 bootconfig console=tty0 clk_ignore_unused pd_ignore_unused ignore_loglevel ramoops.mem_address=0x48090000 ramoops.mem_size=0xe0000 ramoops.pmsg_size=0x80000 ramoops.console_size=0x40000"
    python3 "$ROOT/scripts/mkbootimg.py" \
        --header_version 4 \
        --pagesize 0x00001000 \
        --base 0x00000000 \
        --kernel_offset 0x40000000 \
        --ramdisk_offset 0x66f00000 \
        --tags_offset 0x47c80000 \
        --dtb_offset 0x0000000047c80000 \
        --vendor_cmdline "$VENDOR_CMDLINE" \
        --board "" \
        --dtb "$VB_DIR/beryl-dt.img" \
        --vendor_bootconfig "$VB_DIR/bootconfig" \
        --ramdisk_type 1 --ramdisk_name "" \
        --vendor_ramdisk_fragment "$VB_DIR/empty_vendor_ramdisk.cpio" \
        --ramdisk_type 2 --ramdisk_name "recovery" \
        --vendor_ramdisk_fragment "$VB_DIR/empty_vendor_ramdisk.cpio" \
        --vendor_boot "$OUT_DIR/vendor_boot-mainline-merged.img"

    # verify header + embedded DT table + embedded DTB against the merged DTB
    python3 - "$OUT_DIR/vendor_boot-mainline-merged.img" "$VB_DIR/beryl-merged.dtb" <<'PY'
import hashlib, struct, sys
img = open(sys.argv[1], "rb").read()
merged = open(sys.argv[2], "rb").read()
assert img[:8] == b"VNDRBOOT", "bad vendor_boot magic"
hv, pg, kaddr, raddr, vrsize = struct.unpack("<5I", img[8:28])
cmdline = img[28:2076].split(b"\0")[0].decode()
hsz, dtbsz = struct.unpack("<II", img[2096:2104])
assert hv == 4 and pg == 4096 and hsz == 2128, (hv, pg, hsz)
assert "clk_ignore_unused" in cmdline and "pd_ignore_unused" in cmdline
off = pg + ((vrsize + pg - 1) // pg) * pg
dt = img[off:off + dtbsz]
magic, total, hsize, esize, cnt, eoff, pgsz, ver = struct.unpack(">8I", dt[:32])
assert magic == 0xD7B7AB1E and cnt == 1
dsize, doff, ident, rev = struct.unpack(">4I", dt[eoff:eoff + 16])
blob = dt[doff:doff + dsize]
assert blob == merged, "embedded DTB != beryl-merged.dtb"
print(f"path B verified: vendor_ramdisk={vrsize} dtb_size={dtbsz} "
      f"dtb_sha256={hashlib.sha256(blob).hexdigest()[:16]}")
PY
    say "path B: $OUT_DIR/vendor_boot-mainline-merged.img ($(sha256_file "$OUT_DIR/vendor_boot-mainline-merged.img"))"
fi

# ===========================================================================
# path C: runtime overlay blob
# ===========================================================================
if [[ "$DO_RUNTIME" -eq 1 ]]; then
    say "=== path C: runtime overlay ==="
    RT_DIR="$OUT_DIR/runtime"
    mkdir -p "$RT_DIR"
    if [[ ${#FRAGS[@]} -eq 0 ]]; then
        say "no fragments: skipping runtime overlay"
    else
        python3 "$SCRIPT_DIR/dtsfrag.py" make-plugin --output "$RT_DIR/beryl-runtime.dts" \
            --fragments "${FRAGS[@]}"
        if ! dtc -@ -I dts -O dtb -o "$RT_DIR/beryl-runtime.dtbo" \
                "$RT_DIR/beryl-runtime.dts" 2> "$RT_DIR/dtc.log"; then
            cat "$RT_DIR/dtc.log" >&2
            die "runtime overlay does not compile"
        fi
        # every target must exist in the live tree's __symbols__.  A local
        # work/recon/live-fdt.dtb (dumped from the running device) is
        # preferred; otherwise compile the tracked copy of the live DT.
        LIVE_DTB="$ROOT/work/recon/live-fdt.dtb"
        if [[ ! -f "$LIVE_DTB" ]]; then
            LIVE_DTB="$TMP/live-fdt.dtb"
            if ! dtc -@ -I dts -O dtb -o "$LIVE_DTB" \
                    "$ROOT/kernel/dts/live_mt6855_beryl.dts" \
                    2> "$TMP/live-fdt-dtc.log"; then
                cat "$TMP/live-fdt-dtc.log" >&2
                die "tracked live DTS does not compile"
            fi
        fi
        python3 - "$RT_DIR/beryl-runtime.dtbo" "$LIVE_DTB" <<'PY'
import sys
import fdtlib
ov = fdtlib.load(sys.argv[1])
live = fdtlib.load(sys.argv[2])
ll, lm = live.labels(), live.node_map()
bad = []
for n in ov.root.children:
    if not n.name.startswith("fragment@"):
        continue
    t = n.props.get("target")
    tp = n.props.get("target-path")
    if t is not None and t[:4] == b"\xff\xff\xff\xff":
        # unresolved fixups are normal in a plugin blob; check via __fixups__
        pass
    if tp is not None:
        path = tp.rstrip(b"\0").decode()
        if path not in lm:
            bad.append(f"path {path}")
f = ov.root.child("__fixups__")
if f:
    for label, raw in f.props.items():
        if label not in ll:
            bad.append(f"&{label}")
if bad:
    raise SystemExit("runtime overlay targets missing from live DTB: " + ", ".join(bad))
print(f"path C verified: {sum(1 for n in ov.root.children if n.name.startswith('fragment@'))} fragments, all targets present in live DTB")
PY
        say "path C: $RT_DIR/beryl-runtime.dtbo ($(sha256_file "$RT_DIR/beryl-runtime.dtbo"))"
    fi
fi

# ===========================================================================
# manifest
# ===========================================================================
MANIFEST="$OUT_DIR/MANIFEST.txt"
{
    echo "beryl DTB/DTBO build manifest"
    echo "generated : $(date -u '+%Y-%m-%dT%H:%M:%SZ')"
    echo "host dtc  : $(dtc --version 2>&1 | head -1)"
    echo "python    : $(python3 --version 2>&1)"
    echo "base DTS  : ${BASE_DTS#$ROOT/}"
    echo "dtbo src  : ${DTBO_IMAGE#$ROOT/}"
    echo "fragments : ${#FRAGS[@]}"
    for f in "${FRAGS[@]+"${FRAGS[@]}"}"; do echo "  - ${f#$ROOT/}"; done
    if [[ "$DO_VENDOR" -eq 1 ]]; then
        echo "path B safe fragments : ${#SAFE_FRAGS[@]}"
        for f in "${SAFE_FRAGS[@]+"${SAFE_FRAGS[@]}"}"; do echo "  - ${f#$ROOT/}"; done
        echo "path B excluded       : ${#UNSAFE_FRAGS[@]}"
        for f in "${UNSAFE_FRAGS[@]+"${UNSAFE_FRAGS[@]}"}"; do echo "  - ${f#$ROOT/} (use dtbo_a path)"; done
    fi
    echo
    echo "outputs:"
    for f in "$OUT_DIR/dtbo_a-repacked-stock.img" \
             "$OUT_DIR/dtbo_a-canary-test.img" \
             "$OUT_DIR/dtbo_a-beryl.img" \
             "$OUT_DIR/vendor_boot-mainline-merged.img" \
             "$OUT_DIR/runtime/beryl-runtime.dtbo" \
             "$OUT_DIR/vendor-boot/beryl-merged.dtb"; do
        if [[ -f "$f" ]]; then
            echo "  ${f#$ROOT/}  $(stat -f%z "$f" 2>/dev/null || stat -c%s "$f") bytes  sha256 $(sha256_file "$f")"
        fi
    done
    cat <<'EOF'

RECOMMENDED ORDER (lowest risk first; dtbo_a stays stock for step 1):

  0. fastboot getvar current-slot          # expect a; use *_b only if it says b
     fastboot getvar has-slot:dtbo         # sanity: yes/no

  1. vendor_boot_a (base-safe fragments only; LK re-applies the stock dtbo):
       fastboot flash vendor_boot_a scripts/dtb/out/vendor_boot-mainline-merged.img
       fastboot reboot
       # Carries exactly the "path B safe fragments" listed above (base-owned
       # changes such as thermal's resets delete).  touch/dsi-panel and any
       # other dtbo-owned fragment are excluded on purpose.
       # If this does not boot: fastboot flash vendor_boot_a \
       #   prebuilt/vendor_boot-mainline.img

  2. Canary A (unsigned but otherwise stock DTBO - tests signature policy):
       fastboot flash dtbo_a scripts/dtb/out/dtbo_a-repacked-stock.img
       fastboot reboot
       # expect normal boot; if it fails, restore stock dtbo (below) and keep
       # only the vendor_boot path.

  3. Canary B (adds /linux,test-node via target-path - tests path targets):
       fastboot flash dtbo_a scripts/dtb/out/dtbo_a-canary-test.img
       fastboot reboot
       # expect boot; verify:
       #   ls /sys/firmware/devicetree/base/linux,test-node
       #   cat /sys/firmware/devicetree/base/linux,test-node/compatible

  4. Full dtbo_a (all feature fragments, appended after fragment@46):
       fastboot flash dtbo_a scripts/dtb/out/dtbo_a-beryl.img
       fastboot reboot
       # dtbo_a replaces the MTK-signed image.  Delete directives are not
       # expressible in overlays; they are commented out in the generated
       # source and reported by the build.

If only ONE flash is acceptable: dtbo_a-beryl.img carries every fragment and
wins over the stock dtbo, but step 1's base-safe changes (notably the LVTS
resets delete) are then missing.  Prefer the two-step order above.

RECOVERY (known-good state):
  fastboot flash dtbo_a        prebuilt/stock-dtbo_a.img
  fastboot flash vendor_boot_a prebuilt/vendor_boot-mainline.img
  fastboot reboot

Runtime overlay (does NOT work on 7.4.0-rc6: configfs interface removed):
  mount -t configfs none /sys/kernel/config
  mkdir /sys/kernel/config/device-tree/overlays/beryl
  cat scripts/dtb/out/runtime/beryl-runtime.dtbo \
      > /sys/kernel/config/device-tree/overlays/beryl/dtbo
  # remove: rmdir /sys/kernel/config/device-tree/overlays/beryl
EOF
} > "$MANIFEST"

say "manifest: $MANIFEST"
say "done (not flashed)"

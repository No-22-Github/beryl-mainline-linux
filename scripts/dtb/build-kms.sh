#!/bin/bash
# build-kms.sh - build the experimental full-KMS vendor_boot_a/dtbo_a pair.
#
# Route 1: uncompressed 1080x2400@60 on the LK-proven 1.103 Gbit/s/lane link
# (clock 183859 kHz, vtotal 2432), full panel reset + 85-command DSC-off init,
# no xiaomi,lk-handover.  KMS drives OVL0 -> RDMA0 -> DSI0 with fixed-clock
# stubs, no IOMMU and no CMDQ.
#
# The mmsys fragment uses /delete-property/, so it is source-merged into the
# vendor_boot base first (same trick as build-backlight.sh).  The panel
# fragment is dtbo-owned: the stock dtbo creates panel1@0, then our fragment
# overrides its compatible and adds led-en-gpios.
#
# The normal working fragment set is included *except* backlight-panel: that
# fragment sets xiaomi,lk-handover and disables dispsys_config, which is the
# opposite of what KMS needs.  The KMS kernel still supports the handover DT;
# only this DTB pair selects KMS.
#
# Outputs go to scripts/dtb/out/kms/ so the production backlight images in
# scripts/dtb/out/ are not overwritten.
#
# Requires a stock dtbo_a image (MTK DT table, see README.md), dtc, fdtdump
# and python3.  Does not flash or run Docker.
#
# Usage:
#   DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img scripts/dtb/build-kms.sh
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
DTBO_IMAGE="${DTBO_IMAGE:-$ROOT/prebuilt/stock-dtbo_a.img}"
BASE_DIR="$ROOT/work/kms-base"
OUT_DIR="$SCRIPT_DIR/out/kms"

die() { echo "build-kms: $*" >&2; exit 1; }
say() { echo "build-kms: $*" >&2; }

[[ -f "$DTBO_IMAGE" ]] || die "stock dtbo image not found: $DTBO_IMAGE (set DTBO_IMAGE)"
[[ -f "$ROOT/kernel/dts/fragments-wip/kms/dts.fragment" ]] ||
    die "missing kernel/dts/fragments-wip/kms/dts.fragment"
[[ -f "$ROOT/kernel/dts/fragments-wip/panel-full-init.dts.fragment" ]] ||
    die "missing kernel/dts/fragments-wip/panel-full-init.dts.fragment"

rm -rf "$BASE_DIR"
mkdir -p "$BASE_DIR"

say "=== source-merging mmsys/clock/OVL/RDMA/DSI stub fragment into the base ==="
"$SCRIPT_DIR/merge-dts.sh" \
    --base "$ROOT/kernel/dts/stock_mt6855_beryl_simplefb.dts" \
    --fragment "$ROOT/kernel/dts/fragments-wip/kms/dts.fragment" \
    --out-dir "$BASE_DIR" --name kms-base

FRAG_ARGS=()
for d in "$ROOT"/kernel/dts/fragments/*/; do
    name=$(basename "$d")
    case "$name" in
        backlight-panel)
            say "skipping fragments/$name (handover-only, disables dispsys_config)"
            continue
            ;;
    esac
    [[ -f "$d/dts.fragment" ]] || continue
    FRAG_ARGS+=(--fragment-dir "$d")
done
FRAG_ARGS+=(--fragment "$ROOT/kernel/dts/fragments-wip/panel-full-init.dts.fragment")

say "=== building KMS dtbo_a / vendor_boot_a -> $OUT_DIR ==="
DTBO_IMAGE="$DTBO_IMAGE" "$SCRIPT_DIR/build-flashables.sh" \
    --base "$BASE_DIR/kms-base.dts" \
    --out-dir "$OUT_DIR" \
    "${FRAG_ARGS[@]}"

say "done (not flashed); see $OUT_DIR/MANIFEST.txt"

#!/bin/bash
# build-backlight.sh - build the DSI backlight-only vendor_boot_a/dtbo_a pair.
#
# The stock dsi0 node points its engine/digital clocks at the vendor clock
# controller, which has no mainline driver, so mtk_dsi would defer forever and
# no panel/backlight device would appear.  This script first source-merges the
# fixed-clock stubs from kernel/dts/fragments-base/backlight into the stock
# base, then invokes build-flashables.sh:
#
#   path A: stock dtbo entry + touch + backlight-panel fragments (dtbo_a)
#   path B: backlight base + base-safe working fragments (vendor_boot_a)
#
# The backlight-panel fragment is deliberately dtbo-owned: it overrides the
# stock panel compatible and disables dispsys_config, so it must run after the
# stock dtbo fragments.
#
# Requires a stock dtbo_a image (MTK DT table, see README.md), dtc, fdtdump
# and python3.  Does not flash or run Docker.
#
# Usage:
#   DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img scripts/dtb/build-backlight.sh
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
DTBO_IMAGE="${DTBO_IMAGE:-$ROOT/prebuilt/stock-dtbo_a.img}"
BASE_DIR="$ROOT/work/backlight-base"

die() { echo "build-backlight: $*" >&2; exit 1; }
say() { echo "build-backlight: $*" >&2; }

[[ -f "$DTBO_IMAGE" ]] || die "stock dtbo image not found: $DTBO_IMAGE (set DTBO_IMAGE)"
[[ -f "$ROOT/kernel/dts/fragments-base/backlight/dts.fragment" ]] ||
    die "missing kernel/dts/fragments-base/backlight/dts.fragment"

rm -rf "$BASE_DIR"
mkdir -p "$BASE_DIR"

say "=== source-merging dsi0 clock stubs into the vendor_boot base ==="
"$SCRIPT_DIR/merge-dts.sh" \
    --base "$ROOT/kernel/dts/stock_mt6855_beryl_simplefb.dts" \
    --fragment "$ROOT/kernel/dts/fragments-base/backlight/dts.fragment" \
    --out-dir "$BASE_DIR" --name backlight-base

say "=== building dtbo_a / vendor_boot_a ==="
DTBO_IMAGE="$DTBO_IMAGE" "$SCRIPT_DIR/build-flashables.sh" \
    --base "$BASE_DIR/backlight-base.dts"

say "done (not flashed); see scripts/dtb/out/MANIFEST.txt"

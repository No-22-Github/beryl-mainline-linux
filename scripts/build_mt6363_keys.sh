#!/bin/bash
# Build the out-of-tree MT6363 PMIC key module (power + volume-up) against the
# kernel tree in the mt6855-linux-src Docker volume and install it into
# prebuilt/modules.  Same pattern as scripts/build_battery_module.sh and
# scripts/build_rtc_module.sh (bind-mounted scratch dir; the .ko is only a few
# tens of KB, so no docker cp is needed).
#
# Usage: scripts/build_mt6363_keys.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC=${SRC:-"$REPO/drivers/mt6363_keys"}
[ -d "$SRC" ] || {
    echo "missing $SRC" >&2
    exit 1
}
SCRATCH=${SCRATCH:-/tmp/beryl-keys-build}
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/src" "$SCRATCH/out"
cp -R "$SRC/." "$SCRATCH/src/"
chmod -R u+w "$SCRATCH"

docker run --rm \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    "$IMAGE" bash -c 'set -e
        make -C /src/linux M=/work/src modules
        cp /work/src/mt6363_keys.ko /work/out/
        echo "built:"; ls -lh /work/out/mt6363_keys.ko'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/mt6363_keys.ko" "$REPO/prebuilt/modules/"
echo "== installed $REPO/prebuilt/modules/mt6363_keys.ko"

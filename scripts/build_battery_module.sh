#!/bin/bash
# Build the out-of-tree MT6375 battery/charger module against the kernel tree
# in the mt6855-linux-src Docker volume and install it into prebuilt/modules.
#
# Usage: scripts/build_battery_module.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SCRATCH=${SCRATCH:-/tmp/beryl-batt-build}
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/src" "$SCRATCH/out"
cp -R "$REPO/drivers/mt6375_batt/." "$SCRATCH/src/"
chmod -R u+w "$SCRATCH"

docker run --rm \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    "$IMAGE" bash -c 'set -e
        make -C /src/linux M=/work/src modules
        cp /work/src/mt6375_beryl.ko /work/out/
        echo "built:"; ls -lh /work/out/mt6375_beryl.ko'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/mt6375_beryl.ko" "$REPO/prebuilt/modules/"
echo "== installed $REPO/prebuilt/modules/mt6375_beryl.ko"

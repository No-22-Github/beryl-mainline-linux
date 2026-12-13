#!/bin/bash
# Build the out-of-tree MT6369 VMCH/VMC SD-card regulator module against the
# kernel tree in the mt6855-linux-src Docker volume and install it into
# prebuilt/modules.
#
# Depends on beryl_pmif (run scripts/build_beryl_pmif.sh first).
#
# Usage: scripts/build_mt6369_sdcard.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC=${SRC:-"$REPO/drivers/mt6369_sdcard"}
[ -d "$SRC" ] || { echo "missing $SRC" >&2; exit 1; }
SYMVERS=${SYMVERS:-"$REPO/prebuilt/modules/beryl_pmif.symvers"}
[ -f "$SYMVERS" ] || {
    echo "missing $SYMVERS: run scripts/build_beryl_pmif.sh first" >&2
    exit 1
}
SCRATCH=${SCRATCH:-/tmp/beryl-sdcard-build}
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/src" "$SCRATCH/out"
cp -R "$SRC/." "$SCRATCH/src/"
cp "$REPO/drivers/compat_inc/beryl_pmif.h" "$SCRATCH/src/"
cp "$SYMVERS" "$SCRATCH/out/beryl_pmif.symvers"
chmod -R u+w "$SCRATCH"

docker run --rm \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    "$IMAGE" bash -c 'set -e
        make -C /src/linux M=/work/src \
            KBUILD_EXTRA_SYMBOLS=/work/out/beryl_pmif.symvers modules
        cp /work/src/mt6369_sdcard.ko /work/out/
        echo "built:"; ls -lh /work/out/mt6369_sdcard.ko'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/mt6369_sdcard.ko" "$REPO/prebuilt/modules/"
echo "== installed $REPO/prebuilt/modules/mt6369_sdcard.ko"

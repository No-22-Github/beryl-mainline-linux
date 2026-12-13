#!/bin/bash
# Build the shared AP PMIF SWINF2 arbiter module (beryl_pmif) against the
# kernel tree in the mt6855-linux-src Docker volume and install it into
# prebuilt/modules.  Same pattern as scripts/build_mt6363_keys.sh and
# scripts/build_mt6369_vtp.sh (bind-mounted scratch dir; the .ko is tiny, so
# no docker cp is needed).
#
# This module must be built and installed first: mt6363_keys, mt6369_vtp,
# mt6685_rtc and wmt_drv link against its exported symbols, so their build
# scripts require prebuilt/modules/beryl_pmif.symvers.
#
# Usage: scripts/build_beryl_pmif.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC=${SRC:-"$REPO/drivers/beryl_pmif"}
HDR=${HDR:-"$REPO/drivers/compat_inc/beryl_pmif.h"}
[ -d "$SRC" ] || {
    echo "missing $SRC" >&2
    exit 1
}
[ -f "$HDR" ] || {
    echo "missing $HDR" >&2
    exit 1
}
SCRATCH=${SCRATCH:-/tmp/beryl-pmif-build}
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/src" "$SCRATCH/out"
cp -R "$SRC/." "$SCRATCH/src/"
# The module uses #include "beryl_pmif.h", so stage the shared header next to
# the source instead of adding another -I to the build.
cp "$HDR" "$SCRATCH/src/"
chmod -R u+w "$SCRATCH"

docker run --rm \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    "$IMAGE" bash -c 'set -e
        make -C /src/linux M=/work/src modules
        cp /work/src/beryl_pmif.ko /work/out/
        cp /work/src/Module.symvers /work/out/beryl_pmif.symvers
        echo "built:"; ls -lh /work/out/beryl_pmif.ko /work/out/beryl_pmif.symvers'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/beryl_pmif.ko" "$REPO/prebuilt/modules/"
cp "$SCRATCH/out/beryl_pmif.symvers" "$REPO/prebuilt/modules/"
echo "== installed $REPO/prebuilt/modules/beryl_pmif.ko and beryl_pmif.symvers"

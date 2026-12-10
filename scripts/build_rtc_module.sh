#!/bin/bash
# Build the minimal MT6685 RTC module against the kernel in mt6855-linux-src.
#
# Usage: scripts/build_rtc_module.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SCRATCH=${SCRATCH:-/tmp/beryl-rtc-build}
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/src" "$SCRATCH/out"
cp -R "$REPO/drivers/mt6685_rtc/." "$SCRATCH/src/"
chmod -R u+w "$SCRATCH"

docker run --rm \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    "$IMAGE" bash -c 'set -e
        make -C /src/linux M=/work/src modules
        cp /work/src/mt6685_rtc.ko /work/out/
        echo "built:"; ls -lh /work/out/mt6685_rtc.ko'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/mt6685_rtc.ko" "$REPO/prebuilt/modules/"
echo "== installed $REPO/prebuilt/modules/mt6685_rtc.ko"

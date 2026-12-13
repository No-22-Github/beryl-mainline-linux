#!/bin/bash
# Build the minimal MT6685 RTC module against the kernel in mt6855-linux-src.
#
# The module links against beryl_pmif (shared AP PMIF arbiter), so build that
# first with scripts/build_beryl_pmif.sh.
#
# Usage: scripts/build_rtc_module.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SYMVERS=${SYMVERS:-"$REPO/prebuilt/modules/beryl_pmif.symvers"}
[ -f "$SYMVERS" ] || {
    echo "missing $SYMVERS: run scripts/build_beryl_pmif.sh first" >&2
    exit 1
}
SCRATCH=${SCRATCH:-/tmp/beryl-rtc-build}
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/src" "$SCRATCH/out"
cp -R "$REPO/drivers/mt6685_rtc/." "$SCRATCH/src/"
cp "$REPO/drivers/compat_inc/beryl_pmif.h" "$SCRATCH/src/"
cp "$SYMVERS" "$SCRATCH/out/beryl_pmif.symvers"
chmod -R u+w "$SCRATCH"

docker run --rm \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    "$IMAGE" bash -c 'set -e
        make -C /src/linux M=/work/src \
            KBUILD_EXTRA_SYMBOLS=/work/out/beryl_pmif.symvers modules
        cp /work/src/mt6685_rtc.ko /work/out/
        echo "built:"; ls -lh /work/out/mt6685_rtc.ko'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/mt6685_rtc.ko" "$REPO/prebuilt/modules/"
echo "== installed $REPO/prebuilt/modules/mt6685_rtc.ko"

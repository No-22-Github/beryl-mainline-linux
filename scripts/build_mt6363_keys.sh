#!/bin/bash
# Build the out-of-tree MT6363 PMIC key module (power + volume-up) against the
# kernel tree in the mt6855-linux-src Docker volume and install it into
# prebuilt/modules.  Same pattern as scripts/build_mt6369_vtp.sh and
# scripts/build_rtc_module.sh (bind-mounted scratch dir; the .ko is only a few
# tens of KB, so no docker cp is needed).
#
# The module links against beryl_pmif (shared AP PMIF arbiter), so build that
# first with scripts/build_beryl_pmif.sh.
#
# Usage: scripts/build_mt6363_keys.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC=${SRC:-"$REPO/drivers/mt6363_keys"}
[ -d "$SRC" ] || {
    echo "missing $SRC" >&2
    exit 1
}
SYMVERS=${SYMVERS:-"$REPO/prebuilt/modules/beryl_pmif.symvers"}
[ -f "$SYMVERS" ] || {
    echo "missing $SYMVERS: run scripts/build_beryl_pmif.sh first" >&2
    exit 1
}
SCRATCH=${SCRATCH:-/tmp/beryl-keys-build}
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
        cp /work/src/mt6363_keys.ko /work/out/
        echo "built:"; ls -lh /work/out/mt6363_keys.ko'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/mt6363_keys.ko" "$REPO/prebuilt/modules/"
echo "== installed $REPO/prebuilt/modules/mt6363_keys.ko"

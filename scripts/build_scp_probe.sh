#!/bin/bash
# Build the read-only SCP diagnostic module against the kernel tree in the
# mt6855-linux-src Docker volume.  The result is deliberately installed to
# prebuilt/scp-probe/, NOT prebuilt/modules: build_debian.sh copies every
# /modules/*.ko into userdata, and this probe must never be auto-loaded.
#
# Usage: scripts/build_scp_probe.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC=${SRC:-"$REPO/drivers/scp_probe"}
[ -d "$SRC" ] || {
    echo "missing $SRC" >&2
    exit 1
}
SCRATCH=${SCRATCH:-/tmp/beryl-scp-probe-build}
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
        cp /work/src/scp_probe.ko /work/out/
        echo "built:"; ls -lh /work/out/scp_probe.ko'

mkdir -p "$REPO/prebuilt/scp-probe"
cp "$SCRATCH/out/scp_probe.ko" "$REPO/prebuilt/scp-probe/"
echo "== installed $REPO/prebuilt/scp-probe/scp_probe.ko (manual insmod only)"

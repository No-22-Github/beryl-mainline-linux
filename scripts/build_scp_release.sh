#!/bin/bash
# Build the release-only SCP experiment against the kernel tree in the
# mt6855-linux-src Docker volume.  Result goes to prebuilt/scp-probe/, NOT
# prebuilt/modules: this must never be auto-loaded by the rootfs.
#
# Usage: scripts/build_scp_release.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC=${SRC:-"$REPO/drivers/scp_release"}
[ -d "$SRC" ] || {
    echo "missing $SRC" >&2
    exit 1
}
SCRATCH=${SCRATCH:-/tmp/beryl-scp-release-build}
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
        cp /work/src/scp_release.ko /work/out/
        echo "built:"; ls -lh /work/out/scp_release.ko'

mkdir -p "$REPO/prebuilt/scp-probe"
cp "$SCRATCH/out/scp_release.ko" "$REPO/prebuilt/scp-probe/"
echo "== installed $REPO/prebuilt/scp-probe/scp_release.ko (manual insmod only)"

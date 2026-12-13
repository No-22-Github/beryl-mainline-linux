#!/bin/bash
# Build the beryl SCP sensor transport against the kernel tree in the
# mt6855-linux-src Docker volume and install it into prebuilt/modules/.
#
# Must be built before scripts/build_sensorhub.sh, which links against
# prebuilt/modules/beryl_scp_transport.symvers.
#
# Usage: scripts/build_scp_transport.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC=${SRC:-"$REPO/drivers/scp_sensor"}
[ -d "$SRC/transport" ] || {
    echo "missing $SRC/transport" >&2
    exit 1
}
[ -d "$SRC/include" ] || {
    echo "missing $SRC/include" >&2
    exit 1
}
SCRATCH_SET=${SCRATCH:-}
if [ -n "$SCRATCH_SET" ]; then
    SCRATCH=$SCRATCH_SET
    CLEAN_SCRATCH=0
else
    # A unique directory per run avoids a Docker Desktop bind-mount quirk:
    # recreating the same path right after `rm -rf` can leave the container
    # looking at the deleted inode ("Directory nonexistent" from Kbuild).
    SCRATCH=$(mktemp -d "${TMPDIR:-/tmp}/beryl-scp-transport-build.XXXXXX")
    CLEAN_SCRATCH=1
fi
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

mkdir -p "$SCRATCH/include" "$SCRATCH/transport" "$SCRATCH/out"
cp -R "$SRC/include/." "$SCRATCH/include/"
cp -R "$SRC/transport/." "$SCRATCH/transport/"
chmod -R u+w "$SCRATCH"

docker run --rm \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    "$IMAGE" bash -c 'set -e
        make -C /src/linux M=/work/transport modules
        cp /work/transport/beryl_scp_transport.ko /work/out/
        if [ -f /work/transport/Module.symvers ]; then
            cp /work/transport/Module.symvers /work/out/
        fi
        echo "built:"; ls -lh /work/out/beryl_scp_transport.ko
        if command -v modinfo >/dev/null 2>&1; then
            modinfo /work/out/beryl_scp_transport.ko | grep -E "^vermagic:|^depends:|^license:" || true
        fi'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/beryl_scp_transport.ko" "$REPO/prebuilt/modules/"
if [ -f "$SCRATCH/out/Module.symvers" ]; then
    cp "$SCRATCH/out/Module.symvers" "$REPO/prebuilt/modules/beryl_scp_transport.symvers"
fi
echo "== installed $REPO/prebuilt/modules/beryl_scp_transport.ko and beryl_scp_transport.symvers"

if [ "$CLEAN_SCRATCH" = 1 ]; then
    rm -rf "$SCRATCH"
fi

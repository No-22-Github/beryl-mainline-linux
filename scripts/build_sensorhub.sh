#!/bin/bash
# Build the beryl SCP sensorhub + IIO module against the kernel tree in the
# mt6855-linux-src Docker volume and install it into prebuilt/modules/.
# Links against prebuilt/modules/beryl_scp_transport.symvers.
#
# Usage: scripts/build_scp_transport.sh && scripts/build_sensorhub.sh
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC=${SRC:-"$REPO/drivers/scp_sensor"}
SYMVERS=${SYMVERS:-"$REPO/prebuilt/modules/beryl_scp_transport.symvers"}
[ -d "$SRC/sensorhub" ] || {
    echo "missing $SRC/sensorhub" >&2
    exit 1
}
[ -d "$SRC/include" ] || {
    echo "missing $SRC/include" >&2
    exit 1
}
[ -f "$SYMVERS" ] || {
    echo "missing $SYMVERS: run scripts/build_scp_transport.sh first" >&2
    exit 1
}
SCRATCH=${SCRATCH:-/tmp/beryl-sensorhub-build}
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/include" "$SCRATCH/sensorhub" "$SCRATCH/out"
cp -R "$SRC/include/." "$SCRATCH/include/"
cp -R "$SRC/sensorhub/." "$SCRATCH/sensorhub/"
cp "$SYMVERS" "$SCRATCH/out/transport.symvers"
chmod -R u+w "$SCRATCH"

docker run --rm \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    "$IMAGE" bash -c 'set -e
        # vmlinux.symvers contains built-in exports that Module.symvers may
        # not have.  Passing it wholesale duplicates symbols; keep only the
        # ones missing from Module.symvers.
        awk -F"\t" "NR==FNR {seen[\$2]=1; next} !seen[\$2]" \
            /src/linux/Module.symvers /src/linux/vmlinux.symvers \
            > /work/out/vmlinux-extra.symvers
        make -C /src/linux M=/work/sensorhub \
            KBUILD_EXTRA_SYMBOLS="/work/out/transport.symvers /work/out/vmlinux-extra.symvers" modules
        cp /work/sensorhub/beryl_sensorhub.ko /work/out/
        if [ -f /work/sensorhub/Module.symvers ]; then
            cp /work/sensorhub/Module.symvers /work/out/
        fi
        echo "built:"; ls -lh /work/out/beryl_sensorhub.ko
        if command -v modinfo >/dev/null 2>&1; then
            modinfo /work/out/beryl_sensorhub.ko | grep -E "^vermagic:|^depends:|^license:" || true
        fi'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/beryl_sensorhub.ko" "$REPO/prebuilt/modules/"
echo "== installed $REPO/prebuilt/modules/beryl_sensorhub.ko"

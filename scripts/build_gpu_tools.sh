#!/bin/bash
# Build native arm64 GPU verification tools (beryl-gears, beryl-vulkan-info)
# against prebuilt/hybris/hybris-arm64.tar.gz and install to prebuilt/tools-arm64/.
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC="$REPO/tools/beryl-gpu"
HYBRIS_TAR="$REPO/prebuilt/hybris/hybris-arm64.tar.gz"
SCRATCH=${SCRATCH:-/tmp/beryl-gpu-tools-build}
IMAGE=${IMAGE:-debian:trixie-slim}

[ -f "$HYBRIS_TAR" ] || { echo "missing $HYBRIS_TAR (run scripts/build_libhybris.sh first)" >&2; exit 1; }

rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/src" "$SCRATCH/sysroot" "$SCRATCH/out"
cp "$SRC"/*.c "$SCRATCH/src/"
tar -C "$SCRATCH/sysroot" -xzf "$HYBRIS_TAR"

docker run --rm --platform linux/arm64 \
    -v "$SCRATCH":/work \
    "$IMAGE" bash -c 'set -euo pipefail
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -qq
        apt-get install -y -qq --no-install-recommends gcc libc6-dev libvulkan-dev >/dev/null
        gcc -O2 /work/src/beryl_gears.c \
            -I/work/sysroot/opt/hybris/include \
            -L/work/sysroot/opt/hybris/lib \
            -Wl,-rpath,/opt/hybris/lib \
            -lhybris-common -lm -o /work/out/beryl-gears
        gcc -O2 /work/src/beryl_vulkan_info.c \
            -L/work/sysroot/opt/hybris/lib \
            -Wl,-rpath,/opt/hybris/lib \
            -lhybris-common -o /work/out/beryl-vulkan-info
        ls -lh /work/out/beryl-gears /work/out/beryl-vulkan-info'

mkdir -p "$REPO/prebuilt/tools-arm64"
cp "$SCRATCH/out/beryl-gears" "$SCRATCH/out/beryl-vulkan-info" "$REPO/prebuilt/tools-arm64/"
echo "== installed prebuilt/tools-arm64/{beryl-gears,beryl-vulkan-info}"

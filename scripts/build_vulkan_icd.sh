#!/bin/bash
# Build standard Linux Vulkan ICD shim (libvulkan_beryl_pvr.so) and
# split-KMS GBM handle bridge (libberyl_kms_gbm.so) for Debian 13 arm64.
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SRC="$REPO/drivers/libhybris"
HYBRIS_TAR="$REPO/prebuilt/hybris/hybris-arm64.tar.gz"
SCRATCH=${SCRATCH:-/tmp/beryl-vk-icd-build}
IMAGE=${IMAGE:-debian:trixie-slim}

[ -f "$HYBRIS_TAR" ] || { echo "missing $HYBRIS_TAR (run scripts/build_libhybris.sh first)" >&2; exit 1; }

rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/src" "$SCRATCH/sysroot" "$SCRATCH/out"
cp "$SRC/beryl_pvr_icd.c" "$SRC/beryl_kms_gbm.c" "$SCRATCH/src/"
tar -C "$SCRATCH/sysroot" -xzf "$HYBRIS_TAR"

docker run --rm --platform linux/arm64 \
    -v "$SCRATCH":/work \
    "$IMAGE" bash -c 'set -euo pipefail
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -qq
        apt-get install -y -qq --no-install-recommends gcc libc6-dev libvulkan-dev libdrm-dev >/dev/null
        gcc -O2 -shared -fPIC -fvisibility=hidden /work/src/beryl_pvr_icd.c \
            -I/usr/include/libdrm \
            -L/work/sysroot/opt/hybris/lib \
            -Wl,-rpath,/opt/hybris/lib \
            -Wl,-z,nodelete \
            -lhybris-common -lpthread \
            -o /work/out/libvulkan_beryl_pvr.so
        gcc -O2 -shared -fPIC -fvisibility=hidden /work/src/beryl_kms_gbm.c \
            -ldl -pthread \
            -o /work/out/libberyl_kms_gbm.so
        ls -lh /work/out/libvulkan_beryl_pvr.so /work/out/libberyl_kms_gbm.so'

mkdir -p "$REPO/prebuilt/hybris"
cp "$SCRATCH/out/libvulkan_beryl_pvr.so" "$SCRATCH/out/libberyl_kms_gbm.so" "$REPO/prebuilt/hybris/"
echo "== installed prebuilt/hybris/{libvulkan_beryl_pvr.so,libberyl_kms_gbm.so}"

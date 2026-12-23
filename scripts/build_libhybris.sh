#!/bin/bash
# Build libhybris for Debian 13 (Trixie) arm64 with Halium 14 Android headers
# and install the tarball to prebuilt/hybris/hybris-arm64.tar.gz.
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
HYBRIS_SRC=${HYBRIS_SRC:-"$REPO/prebuilt/libhybris-src"}
HEADERS_SRC=${HEADERS_SRC:-"$REPO/prebuilt/android-headers"}
PATCH_DIR="$REPO/drivers/libhybris/patches"
SCRATCH=${SCRATCH:-/tmp/beryl-hybris-build}
IMAGE=${IMAGE:-debian:trixie-slim}

[ -d "$HYBRIS_SRC/hybris" ] || { echo "missing $HYBRIS_SRC" >&2; exit 1; }
[ -d "$HEADERS_SRC" ] || { echo "missing $HEADERS_SRC" >&2; exit 1; }

if [ "${CLEAN:-0}" = "1" ] || [ ! -d "$SCRATCH/libhybris/hybris" ]; then
    rm -rf "$SCRATCH"
    mkdir -p "$SCRATCH/out"
    cp -R "$HYBRIS_SRC" "$SCRATCH/libhybris"
    cp -R "$HEADERS_SRC" "$SCRATCH/android-headers"
fi

for p in "$PATCH_DIR"/*.patch; do
    [ -f "$p" ] || continue
    if patch -d "$SCRATCH/libhybris" -p1 -N --batch --dry-run -s < "$p" >/dev/null 2>&1; then
        patch -d "$SCRATCH/libhybris" -p1 -N --batch -s < "$p"
    fi
done

docker run --rm --platform linux/arm64 \
    -v "$SCRATCH":/work \
    "$IMAGE" bash -c 'set -euo pipefail
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -qq
        apt-get install -y -qq --no-install-recommends \
            build-essential autoconf automake libtool pkg-config \
            libwayland-dev libwayland-egl-backend-dev wayland-protocols libwayland-bin \
            libvulkan-dev libdrm-dev >/dev/null
        cd /work/libhybris/hybris
        if [ ! -f Makefile ]; then
            ./autogen.sh \
                --prefix=/opt/hybris \
                --enable-arch=arm64 \
                --enable-wayland \
                --enable-experimental \
                --with-android-headers=/work/android-headers \
                --with-default-egl-platform=null \
                --with-default-hybris-ld-library-path=/vendor/lib64/mt6855:/vendor/lib64/egl/mt6855:/vendor/lib64/hw/mt6855:/vendor/lib64:/vendor/lib64/egl:/vendor/lib64/hw:/system/lib64:/apex/com.android.runtime/lib64/bionic
        fi
        make -j$(nproc) CFLAGS="-O2 -D_GNU_SOURCE -Wno-error"
        make DESTDIR=/work/out install
        tar -C /work/out -czf /work/hybris-arm64.tar.gz opt/hybris
        ls -lh /work/hybris-arm64.tar.gz'

mkdir -p "$REPO/prebuilt/hybris"
cp "$SCRATCH/hybris-arm64.tar.gz" "$REPO/prebuilt/hybris/"
echo "== installed $REPO/prebuilt/hybris/hybris-arm64.tar.gz"

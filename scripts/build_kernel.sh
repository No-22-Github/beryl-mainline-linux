#!/bin/bash
# Build the mainline beryl kernel (Image + DTB) inside Docker and refresh the
# artifacts in the repo:
#
#   prebuilt/kernel/Image, Image.lz4, mt6855-xiaomi-beryl.dtb, kernel.config
#   prebuilt/boot-mainline.img
#   kernel/configs/mt6855_beryl_defconfig   (curated savedefconfig, minimal diff)
#
# The kernel source tree lives in the `mt6855-linux-src` Docker volume and is
# built incrementally, so a config tweak only recompiles what it affects.
# The tracked defconfig is the single source of truth for the configuration.
# It is curated: do not auto-regenerate it with `make savedefconfig` (see the
# comment above the install below).
#
# Usage: scripts/build_kernel.sh
# Env:   JOBS=8              override parallelism (default: host CPU count)
#        KDIR_VOL=name       kernel source volume (default mt6855-linux-src)
#        IMAGE=tag           kbuild image (default mt6855-kbuild:bookworm)
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}
JOBS=${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc)}
BASE=$(head -n 1 "$REPO/kernel/UPSTREAM_BASE.txt" | tr -d '[:space:]')

[ -n "$BASE" ] || { echo "cannot read base commit from kernel/UPSTREAM_BASE.txt" >&2; exit 1; }

if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    echo "== building $IMAGE =="
    docker build -t "$IMAGE" -f "$REPO/docker/Dockerfile.kbuild" "$REPO/docker"
fi

echo "== building kernel Image + DTB (jobs=$JOBS) =="
docker run --rm \
    -v "$KDIR_VOL":/src \
    -v "$REPO/kernel/configs/mt6855_beryl_defconfig":/config:ro \
    -v "$REPO/kernel/patches":/patches:ro \
    -e "JOBS=$JOBS" \
    -e "BASE=$BASE" \
    "$IMAGE" bash -c '
set -euo pipefail
cd /src/linux

# The tree must have been prepared by scripts/prepare_kernel_tree.sh.  The
# marker records the exact patch series that was applied; reverse-applying
# individual patches is not reliable because the series has files touched by
# more than one patch (0007/0010, 0017/0018).
SERIES_ID=$(cd /patches && sha256sum *.patch | sha256sum | cut -c1-64)
MARKER=/src/.beryl-patch-series
if [ ! -f "$MARKER" ] || [ "$(cat "$MARKER")" != "$SERIES_ID $BASE" ]; then
    echo "ERROR: /src/linux does not match the current patch series" >&2
    echo "       run scripts/prepare_kernel_tree.sh first" >&2
    exit 1
fi
[ -f arch/arm64/boot/dts/mediatek/mt6855-xiaomi-beryl.dts ] || {
    echo "ERROR: beryl DTS missing; run scripts/prepare_kernel_tree.sh" >&2
    exit 1
}

# Keep the curated defconfig.  `make savedefconfig` looks tempting but its
# "equal to default" logic drops CONFIG_INET/UNIX/IPV6 and the thermal stack
# once unrelated module options are pruned; that silently disables networking
# and LVTS.  Update the tracked file by hand (or re-add those symbols).
install -m644 /config arch/arm64/configs/mt6855_beryl_defconfig

# scripts/setlocalversion appends "+" unless the LOCALVERSION variable is set.
# CONFIG_LOCALVERSION="-beryl" already supplies the suffix; exporting an empty
# LOCALVERSION keeps the release string stable at 7.4.0-rc6-beryl.
export LOCALVERSION=
make mt6855_beryl_defconfig
make -j"$JOBS" Image dtbs
echo "== built:"
ls -lh arch/arm64/boot/Image arch/arm64/boot/dts/mediatek/mt6855-xiaomi-beryl.dtb
'

# Copy artifacts out with docker cp: copying multi-MB files to a macOS bind
# mount with cp can fail half-way ("error deallocating ... Invalid argument").
echo "== collecting artifacts =="
CID=$(docker create -v "$KDIR_VOL":/src "$IMAGE" true)
trap 'docker rm -f "$CID" >/dev/null 2>&1 || true' EXIT
out="$REPO/prebuilt/kernel"
rm -rf "$out"
mkdir -p "$out"
docker cp "$CID":/src/linux/arch/arm64/boot/Image "$out/Image"
docker cp "$CID":/src/linux/arch/arm64/boot/dts/mediatek/mt6855-xiaomi-beryl.dtb "$out/"
docker cp "$CID":/src/linux/.config "$out/kernel.config"
docker rm -f "$CID" >/dev/null 2>&1 || true
trap - EXIT

echo "== compressing =="
lz4 -l -9 -f "$out/Image" "$out/Image.lz4"

echo "== packing boot-mainline.img =="
python3 "$REPO/scripts/mkbootimg.py" \
    --header_version 4 \
    --kernel "$out/Image.lz4" \
    --cmdline "" \
    -o "$REPO/prebuilt/boot-mainline.img"

ls -lh "$out/Image" "$out/Image.lz4" "$REPO/prebuilt/boot-mainline.img"
echo "== done. Flash with:"
echo "   fastboot flash boot_a prebuilt/boot-mainline.img"

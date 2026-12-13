#!/bin/bash
# Build Buffyboard (postmarketOS TTY framebuffer keyboard) and beryl-osk-trigger
# natively inside a Debian 13 (Trixie) arm64 container matching the phone rootfs.
#
# Output:
#   prebuilt/buffyboard/buffyboard
#   prebuilt/buffyboard/beryl-osk-trigger
#
# Usage: scripts/build_buffyboard.sh [tag-or-branch]
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
REF=${1:-3.6.0}
OUT="$REPO/prebuilt/buffyboard"
SRC_VOL=${BUFFYBOX_VOL:-beryl-buffybox-src}
JOBS=${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc)}

mkdir -p "$OUT"

echo "== building buffyboard ($REF) + beryl-osk-trigger in Debian Trixie arm64 =="
CID=$(docker create --platform linux/arm64 \
    -v "$SRC_VOL":/src \
    -v "$REPO/tools/beryl-osk-trigger":/trigger:ro \
    -e "REF=$REF" \
    -e "JOBS=$JOBS" \
    debian:trixie-slim bash -c '
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends \
    ca-certificates git build-essential meson ninja-build pkg-config \
    libinput-dev libudev-dev libinih-dev libxkbcommon-dev libdrm-dev

if [ ! -d /src/buffybox/.git ]; then
    rm -rf /src/buffybox
    git clone --depth 1 --branch "$REF" --recurse-submodules --shallow-submodules \
        https://gitlab.postmarketos.org/postmarketOS/buffybox.git /src/buffybox
else
    cd /src/buffybox
    git fetch --depth 1 origin "$REF" 2>/dev/null || true
    git checkout -q FETCH_HEAD 2>/dev/null || git checkout -q "$REF" || true
    git submodule update --init --recursive --depth 1
fi

cd /src/buffybox
rm -rf _build
meson setup _build -Dbuildtype=release -Dman=false
ninja -C _build -j"$JOBS" buffyboard/buffyboard
strip _build/buffyboard/buffyboard

mkdir -p /out
install -m755 _build/buffyboard/buffyboard /out/buffyboard
gcc -O2 -Wall -Wextra -o /out/beryl-osk-trigger /trigger/beryl-osk-trigger.c
strip /out/beryl-osk-trigger
ls -lh /out/buffyboard /out/beryl-osk-trigger
ldd /out/buffyboard
')
trap 'docker rm -f "$CID" >/dev/null 2>&1 || true' EXIT

docker start -a "$CID"
docker cp "$CID":/out/buffyboard "$OUT/buffyboard"
docker cp "$CID":/out/beryl-osk-trigger "$OUT/beryl-osk-trigger"
docker rm -f "$CID" >/dev/null 2>&1 || true
trap - EXIT

chmod 755 "$OUT/buffyboard" "$OUT/beryl-osk-trigger"
ls -lh "$OUT/buffyboard" "$OUT/beryl-osk-trigger"

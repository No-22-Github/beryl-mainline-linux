#!/bin/bash
# check_patch_series.sh - apply the beryl kernel patch series one patch at a
# time and optionally build after each step.
#
# The series is applied as a unit by prepare_kernel_tree.sh, so nothing
# guarantees that an intermediate patch compiles on its own.  This script
# catches that before the series is submitted upstream or bisected: it resets
# the kernel tree to the configured base commit, applies the patches in glob
# order, and (by default) runs `make <BUILD_TARGET>` after every patch.
#
# The check runs in the mt6855-linux-src volume and overwrites it.  Do not
# keep manual changes there; at the end the tree is restored with
# `prepare_kernel_tree.sh` (RESET=1) unless NO_RESTORE=1.
#
# Usage:
#   scripts/check_patch_series.sh                 # apply + make Image each patch
#   BUILD=0 scripts/check_patch_series.sh         # apply-only (fast)
#   BUILD_TARGET=drivers/gpu/drm/mediatek/ ...    # compile only one directory
#
# Env: KDIR_VOL=mt6855-linux-src  IMAGE=mt6855-kbuild:bookworm  JOBS=<nproc>
#      BUILD=1|0  BUILD_TARGET=Image  NO_RESTORE=1
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}
JOBS=${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc)}
BUILD=${BUILD:-1}
BUILD_TARGET=${BUILD_TARGET:-Image}
BASE=$(head -n 1 "$REPO/kernel/UPSTREAM_BASE.txt" | tr -d '[:space:]')

[ -n "$BASE" ] || { echo "cannot read base commit from kernel/UPSTREAM_BASE.txt" >&2; exit 1; }

if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    echo "== building $IMAGE =="
    docker build -t "$IMAGE" -f "$REPO/docker/Dockerfile.kbuild" "$REPO/docker"
fi

docker volume inspect "$KDIR_VOL" >/dev/null 2>&1 ||
    { echo "ERROR: Docker volume $KDIR_VOL does not exist" >&2; exit 1; }

echo "== checking $(ls "$REPO"/kernel/patches/*.patch | wc -l | tr -d ' ') patches from $BASE"
echo "== build after each patch: $BUILD (target: $BUILD_TARGET)"

status=0
docker run --rm \
    -v "$KDIR_VOL":/src \
    -v "$REPO":/repo:ro \
    -e "BASE=$BASE" \
    -e "JOBS=$JOBS" \
    -e "BUILD=$BUILD" \
    -e "BUILD_TARGET=$BUILD_TARGET" \
    "$IMAGE" bash -c '
set -euo pipefail
cd /src/linux

if [ ! -d .git ]; then
    echo "ERROR: no kernel tree in the volume; run scripts/prepare_kernel_tree.sh first" >&2
    exit 1
fi
if [ -n "$(git status --porcelain)" ]; then
    echo "ERROR: kernel tree has uncommitted changes; refusing to reset it." >&2
    echo "       run scripts/prepare_kernel_tree.sh (or clean it) first." >&2
    exit 1
fi

echo "== resetting to $BASE"
git reset --hard -q "$BASE"
git clean -fdq
git config user.name "beryl-check"
git config user.email "beryl@localhost"

install -m644 /repo/kernel/configs/mt6855_beryl_defconfig \
    arch/arm64/configs/mt6855_beryl_defconfig
export LOCALVERSION=
if [ "$BUILD" = "1" ]; then
    make mt6855_beryl_defconfig >/dev/null
fi

for p in /repo/kernel/patches/*.patch; do
    name=$(basename "$p")
    echo "== $name"
    git apply "$p"
    git add -A
    git commit -qm "check: $name"

    if [ "$BUILD" = "1" ]; then
        if ! make -j"$JOBS" "$BUILD_TARGET" >/tmp/build.log 2>&1; then
            echo "ERROR: $name does not build with target \"$BUILD_TARGET\"" >&2
            echo "---- last 40 lines of the build log ----" >&2
            tail -n 40 /tmp/build.log >&2
            exit 1
        fi
    fi
done

if [ "$BUILD" = "1" ]; then
    echo "== all patches applied and built"
else
    echo "== all patches applied"
fi
' || status=$?

if [ "${NO_RESTORE:-0}" != "1" ]; then
    echo "== restoring prepared kernel tree"
    RESET=1 "$REPO/scripts/prepare_kernel_tree.sh" >/dev/null
fi

exit "$status"

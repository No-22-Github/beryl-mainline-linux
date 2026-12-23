#!/bin/bash
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
DDK_SRC=${DDK_SRC:-"$REPO/prebuilt/ddk25-src/gpu/gpu_rgx/m25.1RTM6715691"}
OVERLAY="$REPO/drivers/pvrsrvkm"
SCRATCH=${SCRATCH:-/tmp/beryl-pvrsrvkm-build}
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

[ -d "$DDK_SRC" ] || { echo "missing $DDK_SRC" >&2; exit 1; }
[ -f "$REPO/prebuilt/modules/beryl_pmif.symvers" ] || { echo "build beryl_pmif first" >&2; exit 1; }

if [ "${CLEAN:-0}" = "1" ] || [ ! -d "$SCRATCH/src/services" ]; then
    rm -rf "$SCRATCH"
    mkdir -p "$SCRATCH/src/beryl_inc" "$SCRATCH/out"
    cp -R "$DDK_SRC/." "$SCRATCH/src/"
    chmod -R u+w "$SCRATCH/src"
fi

# Always refresh our overlay files + beryl_pmif header/symvers
mkdir -p "$SCRATCH/src/beryl_inc" "$SCRATCH/out"
cp -R "$OVERLAY/beryl_inc/." "$SCRATCH/src/beryl_inc/"
cp "$REPO/drivers/compat_inc/beryl_pmif.h" "$SCRATCH/src/beryl_inc/"
cp "$OVERLAY/Kbuild" "$SCRATCH/src/Kbuild"
cp "$OVERLAY/mtk_mfgsys.h" "$SCRATCH/src/services/system/volcanic/rgx_mtk/mt6855/mtk_mfgsys.h"
cp "$OVERLAY/mtk_mfgsys.c" "$SCRATCH/src/services/system/volcanic/rgx_mtk/mt6855/mtk_mfgsys.c"
rm -f "$SCRATCH/src/services/system/volcanic/rgx_mtk/mt6855/mtk_mfgsys.o"
cp "$REPO/prebuilt/modules/beryl_pmif.symvers" "$SCRATCH/src/beryl_pmif.symvers"

# Apply any local patches if present
if [ -d "$OVERLAY/patches" ]; then
    for p in "$OVERLAY/patches"/*.patch; do
        [ -f "$p" ] || continue
        if patch -d "$SCRATCH/src" -p1 -N --batch --dry-run -s < "$p" >/dev/null 2>&1; then
            patch -d "$SCRATCH/src" -p1 -N --batch -s < "$p"
        fi
    done
fi

docker run --rm \
    -e MAKE_FLAGS="${MAKE_FLAGS:-}" \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    "$IMAGE" bash -c 'set -e
        make -C /src/linux M=/work/src KBUILD_EXTRA_SYMBOLS=/work/src/beryl_pmif.symvers ${MAKE_FLAGS:-} -j$(nproc) modules
        cp /work/src/pvrsrvkm_mt6855.ko /work/out/
        ls -lh /work/out/pvrsrvkm_mt6855.ko'

mkdir -p "$REPO/prebuilt/modules"
cp "$SCRATCH/out/pvrsrvkm_mt6855.ko" "$REPO/prebuilt/modules/"
echo "== installed $REPO/prebuilt/modules/pvrsrvkm_mt6855.ko"

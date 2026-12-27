#!/bin/bash
# Build the out-of-tree MediaTek CONNAC/WMT modules from this repo.
#
# The vendor Kbuild files hardcode /work/wifi_port/... paths (that is how the
# original port was built), so we stage a /work-compatible layout from
# drivers/ into a scratch dir and bind-mount it at /work inside the container.
# Nothing outside the repo and the scratch dir is touched.
#
# Usage: scripts/build_wifi_modules.sh [module...]
#        modules default to: btif_drv mtk_wifi_shim wmt_drv wmt_chrdev_wifi wlan_gen4m
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
SCRATCH=${SCRATCH:-/tmp/beryl-wifi-build}
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}     # docker volume with the built kernel tree
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}

MODULES=("$@")
if [ ${#MODULES[@]} -eq 0 ]; then
    MODULES=(btif_drv mtk_wifi_shim wmt_drv wmt_chrdev_wifi wlan_gen4m)
fi

# wmt_drv now reaches the PMIC through the shared beryl_pmif module, so its
# link needs beryl_pmif.symvers (same as the keys/VTP/RTC modules).
PMIF_SYMVERS=${PMIF_SYMVERS:-"$REPO/prebuilt/modules/beryl_pmif.symvers"}
[ -f "$PMIF_SYMVERS" ] || {
    echo "missing $PMIF_SYMVERS: run scripts/build_beryl_pmif.sh first" >&2
    exit 1
}

echo "== staging sources into $SCRATCH =="
rm -rf "$SCRATCH"
mkdir -p "$SCRATCH/wifi_port" "$SCRATCH/out/modules"
# wlan_gen4m is the one directory whose name differs between repo and build tree
cp -R "$REPO/drivers/btif_drv" "$REPO/drivers/mtk_wifi_shim" "$REPO/drivers/wmt_drv" \
      "$REPO/drivers/wmt_chrdev_wifi" "$REPO/drivers/compat_inc" "$SCRATCH/wifi_port/"
cp -R "$REPO/drivers/wlan_gen4m" "$SCRATCH/wifi_port/wlan_gen4m"
cp "$PMIF_SYMVERS" "$SCRATCH/out/modules/beryl_pmif.symvers"
chmod -R u+w "$SCRATCH"

echo "== building in container =="
docker run --rm \
    -v "$SCRATCH":/work \
    -v "$KDIR_VOL":/src \
    -e "WIFI_MODULES=${MODULES[*]}" \
    -e "WLAN_DBG_LEVEL=${WLAN_DBG_LEVEL:-0x03}" \
    "$IMAGE" bash -c '
set -e
cd /work/wifi_port

# invoke kbuild directly: the vendor wrapper Makefiles disagree on KERNEL_SRC
# vs KERNELDIR and on the CONFIG_* symbol each one needs.
build_one() {
    local dir="$1" cfg="${2:-}" kcflags="${3:-}" symvers="${4:-}"
    if [ ! -d "/work/wifi_port/$dir" ]; then return 0; fi
    echo "--- $dir"
    # NOTE: $cfg must be a plain, single-line string of make variables; $kcflags
    # and $symvers are passed as quoted words so spaces inside their values
    # survive. Never embed quotes in $cfg: the shell strips them and make would
    # see junk args (that bug silently dropped KCFLAGS for a whole session).
    make -C /src/linux M="/work/wifi_port/$dir" KCFLAGS="$kcflags" \
        ${symvers:+KBUILD_EXTRA_SYMBOLS="$symvers"} $cfg \
        modules >"/tmp/build-$dir.log" 2>&1 || {
        cp "/tmp/build-$dir.log" "/work/out/build-$dir.log" 2>/dev/null || true
        echo "BUILD FAILED: $dir (full log: out/build-$dir.log)"
        tail -30 "/tmp/build-$dir.log"; exit 1; }
    # kbuild emits Module.symvers inside the module dir and may place the .ko
    # in a subdirectory (btif_drv builds common/), so collect both explicitly.
    local found=0
    while IFS= read -r ko; do
        cp "$ko" /work/out/modules/ && found=1
    done < <(find "/work/wifi_port/$dir" -name '*.ko' -o -name '*.ko.debug' | grep '\.ko$')
    if [ -f "/work/wifi_port/$dir/Module.symvers" ]; then
        cp "/work/wifi_port/$dir/Module.symvers" "/work/out/modules/$dir.symvers"
    fi
    [ $found -eq 1 ] || { echo "no .ko produced for $dir"; tail -20 "/tmp/build-$dir.log"; exit 1; }
}

want() { case " ${WIFI_MODULES:-} " in *" $1 "*) return 0;; esac; return 1; }

# wlan_gen4m is built the way the vendor Android stack builds it: with
# MTK_ANDROID_WMT=y. That is what makes the Makefile add the ported WMT
# headers (compat_inc / wmt_drv / wmt_chrdev_wifi) to the include path and
# sets CFG_MTK_ANDROID_WMT=1, so gl_rst.c gets the real wmt_exp.h types.
# Building it with MTK_ANDROID_WMT unset drops those headers and the compiler
# cannot resolve the WMT reset API at all.
WLAN_GEN4M_CFG="WLAN_CHIP_ID=6855 MTK_COMBO_CHIP=SOC2_1X1 \
    CONFIG_MTK_COMBO_WIFI_HIF=axi WM_RAM=mobile MTK_ANDROID_WMT=y"
# Keep the kernel stack-protector guard opts out of this vendor module.
# CFG_DEFAULT_DBG_LEVEL is the vendor-supported knob for the printk
# verbosity of the driver (bits: ERROR|WARN|STATE|EVENT|TRACE|INFO|LOUD|TEMP = 0x01..0x80).
# 0x03 = ERROR|WARN: no per-second/per-packet INFO spam in dmesg; raise it at
# runtime with `echo 0xFF:0x2f > /proc/net/wlan/dbgLevel` when debugging.
WLAN_GEN4M_KCFLAGS="-fno-stack-protector \
    -DCFG_DEFAULT_DBG_LEVEL=${WLAN_DBG_LEVEL:-0x03}"
WLAN_GEN4M_SYMVERS="/work/out/modules/wmt_drv.symvers \
    /work/out/modules/wmt_chrdev_wifi.symvers \
    /work/out/modules/mtk_wifi_shim.symvers"

# wmt_drv exports/gets the AP PMIF helpers from beryl_pmif, alongside the
# btif_drv and mtk_wifi_shim transport symbols.
WMT_DRV_SYMVERS="/work/out/modules/btif_drv.symvers \
    /work/out/modules/mtk_wifi_shim.symvers \
    /work/out/modules/beryl_pmif.symvers"

# transport/shims first: wmt_drv needs their symvers
# wlan_gen4m modposts against the symbol versions of the other modules; a
# partial build (only wlan_gen4m requested) would fail with "undefined!" errors
# because the scratch dir is wiped on every run.
if want wlan_gen4m && ! want wmt_drv && [ ! -f /work/out/modules/wmt_drv.symvers ]; then
    echo "wlan_gen4m needs btif_drv/mtk_wifi_shim/wmt_drv/wmt_chrdev_wifi symvers first"
    echo "run without arguments to build the whole stack"
    exit 1
fi

want btif_drv         && build_one btif_drv CONFIG_MTK_BTIF=m
want mtk_wifi_shim    && build_one mtk_wifi_shim
want wmt_drv          && build_one wmt_drv "" "" "$WMT_DRV_SYMVERS"
want wmt_chrdev_wifi  && build_one wmt_chrdev_wifi
want wlan_gen4m       && build_one wlan_gen4m "$WLAN_GEN4M_CFG" \
                          "$WLAN_GEN4M_KCFLAGS" "$WLAN_GEN4M_SYMVERS"

# Deployment name used on the device. kbuild names the object after the Makefile
# target (wlan_6855_axi.ko); the on-device module is installed as
# wlan_drv_gen4m_6855.ko. Strip the debug info so it is not 3x bigger than the
# rest of the stack.
if [ -f /work/out/modules/wlan_6855_axi.ko ]; then
    cp /work/out/modules/wlan_6855_axi.ko \
       /work/out/modules/wlan_drv_gen4m_6855.ko
    aarch64-linux-gnu-strip --strip-debug \
        /work/out/modules/wlan_drv_gen4m_6855.ko 2>/dev/null || true
fi
echo "== all built =="
ls -la /work/out/modules/*.ko
'

echo "== artifacts in $SCRATCH/out/modules =="
ls -la "$SCRATCH/out/modules"

# Publish into prebuilt/modules so build_debian.sh (and the documented build
# order in AGENTS.md) pick up the freshly built stack.
mkdir -p "$REPO/prebuilt/modules"
for module in "$SCRATCH/out/modules/"*.ko; do
    # Keep the unstripped kbuild object in scratch for debugging only.
    [[ ${module##*/} == wlan_6855_axi.ko ]] && continue
    cp "$module" "$REPO/prebuilt/modules/"
done
echo "== installed into $REPO/prebuilt/modules"

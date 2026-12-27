#!/bin/bash
# Exercise the installer with real artifacts without writing an image or loading modules.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
docker run --rm -i --platform linux/arm64 \
    -v "${KDIR_VOL:-mt6855-linux-src}:/kern:ro" \
    -v "$repo/prebuilt/modules:/modules:ro" \
    -v "$repo/rootfs/debian13:/board:ro" \
    "${IMAGE:-mt6855-kbuild:bookworm}" bash -seu <<'TEST'
set -o pipefail
release=$(cat /kern/linux/include/config/kernel.release)
mkdir /tmp/input
cp /modules/*.ko /tmp/input/
touch /tmp/input/scp_probe.ko /tmp/input/scp_release.ko
stage() {
    mkdir -p "$1/etc"
    cp -r /board/etc/modules-load.d "$1/etc/"
    cp /board/gpu/etc/modules-load.d/beryl-gpu.conf "$1/etc/modules-load.d/"
    bash /board/install_modules.sh "$1" /tmp/input /kern/linux
}
stage /tmp/full
extra=/tmp/full/lib/modules/$release/extra
for file in scp_probe scp_release wlan_6855_axi; do
    [[ ! -e $extra/$file.ko ]]
done
resolve() {
    modprobe --show-depends -C /board/etc/modprobe.d -d /tmp/full -S "$release" "$1"
}
for conf in /tmp/full/etc/modules-load.d/beryl-*.conf; do
    while read -r name; do resolve "$name" >/dev/null; done < <(grep -vE '^(#|$)' "$conf")
done
wifi=$(resolve wlan_drv_gen4m_6855)
echo "$wifi"
for dep in beryl_pmif mtk_wifi_shim btif_drv wmt_drv wmt_chrdev_wifi wlan_drv_gen4m_6855; do
    [[ $wifi == *"/$dep.ko"* ]]
done
[[ $wifi == *nvram=WIFI_NVRAM.bin* ]]
GPU=0 stage /tmp/disabled
[[ ! -e /tmp/disabled/lib/modules/$release/extra/pvrsrvkm_mt6855.ko ]]
[[ ! -e /tmp/disabled/etc/modules-load.d/beryl-gpu.conf ]]
rm -f /tmp/input/pvrsrvkm_mt6855.ko
stage /tmp/base
[[ ! -e /tmp/base/etc/modules-load.d/beryl-gpu.conf ]]
reject() {
    if stage /tmp/bad > /tmp/error 2>&1; then
        echo "Unexpected success for $1" >&2
        exit 1
    fi
    grep -F "$1" /tmp/error
}
mv /tmp/input/mt6685_rtc.ko /tmp/rtc
reject "Missing module"
cp /tmp/input/mt6363_keys.ko /tmp/input/mt6685_rtc.ko
reject "expected name"
sed 's/vermagic=[0-9]/vermagic=X/' /tmp/rtc > /tmp/input/mt6685_rtc.ko
reject "does not match"
echo "Rootfs module checks passed"
TEST

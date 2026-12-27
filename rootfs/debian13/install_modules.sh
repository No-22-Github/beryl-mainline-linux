#!/bin/bash
# Run in the arm64 kbuild container against a freshly exported Debian tree.
set -euo pipefail
root=${1:?usage: install_modules.sh ROOTFS MODULES KERNEL_TREE}
src=${2:?missing modules directory}
kernel=${3:?missing kernel tree}
[[ -d $root && ! $root -ef / ]] || { echo "Expected a staging directory" >&2; exit 1; }
release=$(<"$kernel/include/config/kernel.release")
[[ -n $release && $release != */* ]] || { echo "Invalid kernel.release" >&2; exit 1; }

# Use deployment names, never glob the shared build output directory.
modules=(
    beryl_pmif mt6363_keys mt6369_vtp mt6369_sdcard mt6685_rtc
    beryl_scp_transport beryl_sensorhub
    btif_drv mtk_wifi_shim wmt_drv wmt_chrdev_wifi wlan_drv_gen4m_6855
)
if [[ ${GPU:-auto} != 0 && -f $src/pvrsrvkm_mt6855.ko ]]; then
    modules+=(pvrsrvkm_mt6855)
else
    echo "PowerVR disabled or module absent, skipping GPU autoload" >&2
    rm -f "$root/etc/modules-load.d/beryl-gpu.conf"
fi

dest="$root/lib/modules/$release"
install -d "$dest/extra"
reference=
for module in "${modules[@]}"; do
    file="$src/$module.ko"
    [[ -s $file ]] || { echo "Missing module: $file" >&2; exit 1; }
    expected=$module
    # kbuild embeds the original name even after stripping and renaming.
    if [[ $module == wlan_drv_gen4m_6855 ]]; then expected=wlan_6855_axi; fi
    name=$(modinfo -F name "$file")
    [[ $name == "$expected" ]] || {
        echo "$file: expected name $expected, got $name" >&2
        exit 1
    }
    magic=$(modinfo -F vermagic "$file")
    if [[ ${magic%% *} != "$release" || ( -n $reference && $magic != "$reference" ) ]]; then
        echo "$file: vermagic '$magic' does not match '${reference:-$release}'" >&2
        exit 1
    fi
    reference=$magic
    install -m644 "$file" "$dest/extra/"
done
for metadata in modules.builtin modules.builtin.modinfo; do
    if [[ -f $kernel/$metadata ]]; then install -m644 "$kernel/$metadata" "$dest/"; fi
done
printf 'extra/%s.ko\n' "${modules[@]}" > "$dest/modules.order"
depmod -b "$root" "$release"
echo "Installed ${#modules[@]} modules for $release"

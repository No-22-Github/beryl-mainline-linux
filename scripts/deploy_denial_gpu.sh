#!/bin/bash
# Update a running beryl installation with the Denial 0.7.7 settings wrapper.
set -euo pipefail
cd "$(dirname "$0")/.."
host=${1:-root@172.16.42.1}
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
layers="$stage/share/vulkan/implicit_layer.d"
mkdir -p "$layers"
cp prebuilt/hybris/denial/{beryl-wsi.json,libVkLayer_window_system_integration.so} "$layers/"
cp prebuilt/hybris/denial/{deniald,*LICENSE} prebuilt/hybris/{libberyl_kms_gbm,libvulkan_beryl_pvr}.so \
    rootfs/debian13/gpu/usr/local/bin/beryl-denial{,-settings} rootfs/debian13/gpu/etc/powervr.ini "$stage/"
tar -xzOf prebuilt/hybris/hybris-arm64.tar.gz opt/hybris/lib/libhybris/linker/q.so >"$stage/q.so"
chmod 755 "$stage" "$stage"/beryl-denial* "$stage"/deniald "$stage"/*.so
cat >"$stage/20-beryl-gpu.conf" <<'CONF'
[Service]
BindReadOnlyPaths=/opt/beryl-denial/beryl-denial:/usr/local/bin/beryl-denial
BindReadOnlyPaths=/opt/beryl-denial/beryl-denial-settings:/usr/lib/denial-apps/settings
BindReadOnlyPaths=/opt/beryl-denial/q.so:/opt/hybris/lib/libhybris/linker/q.so
BindReadOnlyPaths=/opt/beryl-denial/libvulkan_beryl_pvr.so:/opt/hybris/lib/libvulkan_beryl_pvr.so
BindReadOnlyPaths=/opt/beryl-denial/libberyl_kms_gbm.so:/opt/hybris/lib/libberyl_kms_gbm.so
BindReadOnlyPaths=/opt/beryl-denial/powervr.ini:/etc/powervr.ini
CONF
COPYFILE_DISABLE=1 tar -C "$stage" -cf - . | ssh "$host" 'set -eu
test "$(dpkg-query -W -f="\${Version}" denial)" = 0.7.7-1
test -x /usr/lib/denial-apps/settings.real
tmp=$(mktemp -d)
trap "rm -rf $tmp" EXIT
tar -C "$tmp" -xf -
dst=/opt/beryl-denial
drop=/etc/systemd/system/beryl-denial.service.d
install -d "$dst" "$drop"
cp -a --remove-destination "$tmp/." "$dst/"
install -m644 "$dst/20-beryl-gpu.conf" "$drop/"
systemctl daemon-reload
systemctl restart beryl-denial'

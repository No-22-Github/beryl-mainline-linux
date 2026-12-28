#!/bin/bash
# Build the Debian 13 (Trixie) ARM64 userdata image for beryl.
#
#   prebuilt/userdata-debian.img   ext4 image, label beryl-debian (FS=ext4)
#   prebuilt/userdata-btrfs.img    BTRFS image, label beryl-debian (FS=btrfs)
#
# The image carries:
#   - systemd as PID 1 (the initramfs execs /sbin/init directly)
#   - NetworkManager + wpa_supplicant + iw  (nmcli-managed Wi-Fi, USB profile)
#   - Docker (docker.io/containerd/runc) with the netfilter config from
#     kernel/configs/mt6855_beryl_defconfig
#   - the out-of-tree beryl modules from prebuilt/modules
#   - board firmware from prebuilt/firmware (+ Wi-Fi/BT/connsys blobs
#     snapshotted from the stock /vendor/firmware in prebuilt/firmware/vendor)
#
# Requires: Docker (arm64) and prebuilt/modules/*.ko built against the kernel.
#
# Usage: rootfs/debian13/build_debian.sh
# Env:   GPU=auto|0     include available PowerVR assets or omit the GPU stack
#        INCLUDE_DIAGNOSTICS=1  include manual display recovery tool
#        FS=ext4|btrfs  image filesystem (default ext4)
#        SIZE=...       initial image size; grows online to the full partition
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
OUT="$REPO/prebuilt"
BASE="$OUT/rootfs-build"
TAR="$BASE/debian-base.tar"
FS=${FS:-ext4}
GPU=${GPU:-auto}
case "$GPU" in
    auto|0) ;;
    *) echo "GPU must be auto or 0" >&2; exit 1 ;;
esac
INCLUDE_DIAGNOSTICS=${INCLUDE_DIAGNOSTICS:-0}
case "$INCLUDE_DIAGNOSTICS" in
    0|1) ;;
    *) echo "INCLUDE_DIAGNOSTICS must be 0 or 1" >&2; exit 1 ;;
esac
case "$FS" in
ext4)
    KSIZE=${SIZE:-1500M}
    IMG_NAME=${IMG_NAME:-userdata-debian.img}
    ;;
btrfs)
    KSIZE=${SIZE:-2G}
    IMG_NAME=${IMG_NAME:-userdata-btrfs.img}
    ;;
*)
    echo "FS must be ext4 or btrfs" >&2
    exit 1
    ;;
esac
IMAGE=mt6855-kbuild:bookworm
KDIR_VOL=${KDIR_VOL:-mt6855-linux-src}

mkdir -p "$BASE" "$OUT"

for f in "$OUT/modules/wlan_drv_gen4m_6855.ko"; do
    [ -f "$f" ] || {
        echo "missing $f" >&2
        echo "run scripts/build_wifi_modules.sh first" >&2
        exit 1
    }
done
[ -f "$OUT/firmware/WIFI_NVRAM.bin" ] || { echo "missing prebuilt/firmware/WIFI_NVRAM.bin" >&2; exit 1; }
[ -x "$OUT/docker-cli/docker" ] || {
    echo "missing prebuilt/docker-cli/docker (trixie docker.io has no CLI)" >&2
    echo "run scripts/fetch_docker_cli.sh first" >&2
    exit 1
}
[ -x "$OUT/buffyboard/buffyboard" ] && [ -x "$OUT/buffyboard/beryl-osk-trigger" ] || {
    echo "missing prebuilt/buffyboard binaries" >&2
    echo "run scripts/build_buffyboard.sh first" >&2
    exit 1
}
[ -x "$OUT/tools-arm64/beryl-sensors" ] || {
    echo "missing prebuilt/tools-arm64/beryl-sensors" >&2
    echo "run scripts/build_sensors_tool.sh first" >&2
    exit 1
}

SSH_PUBKEY=""
[ -f "$HOME/.ssh/id_ed25519.pub" ] && SSH_PUBKEY=$(cat "$HOME/.ssh/id_ed25519.pub")

echo "== building base rootfs (arm64) =="
docker build --platform linux/arm64 \
    -t beryl-debian-rootfs:trixie \
    -f "$HERE/Dockerfile" "$HERE"

echo "== exporting base rootfs =="
CID=$(docker create --platform linux/arm64 beryl-debian-rootfs:trixie /bin/true)
trap 'docker rm -f "$CID" >/dev/null 2>&1 || true' EXIT
docker export "$CID" > "$TAR"
docker rm -f "$CID" >/dev/null 2>&1 || true
trap - EXIT
ls -lh "$TAR"

echo "== installing overlay, firmware, modules and building $FS image =="
if ! docker image inspect "$IMAGE" >/dev/null 2>&1 ||
   ! docker run --rm "$IMAGE" sh -c 'command -v mkfs.btrfs' >/dev/null 2>&1; then
    docker build -t "$IMAGE" -f "$REPO/docker/Dockerfile.kbuild" "$REPO/docker"
fi

docker run --rm --platform linux/arm64 \
    -v "$BASE":/work \
    -v "$HERE/etc":/overlay-etc:ro \
    -v "$HERE/usr":/overlay-usr:ro \
    -v "$OUT/firmware":/firmware:ro \
    -v "$HERE/install_modules.sh":/install_modules.sh:ro \
    -v "$REPO/tools/diagnostics":/diagnostics:ro \
    -e "INCLUDE_DIAGNOSTICS=$INCLUDE_DIAGNOSTICS" \
    -v "$OUT/modules":/modules:ro \
    -v "$OUT/docker-cli":/docker-cli:ro \
    -v "$OUT/buffyboard":/buffyboard:ro \
    -v "$OUT/tools-arm64":/tools-arm64:ro \
    -v "$HERE/gpu":/gpu:ro \
    -e "GPU=$GPU" \
    -v "$OUT/hybris":/hybris:ro \
    -v "$KDIR_VOL":/kern:ro \
    -e "SSH_PUBKEY=$SSH_PUBKEY" \
    -e "KSIZE=$KSIZE" \
    -e "FS=$FS" \
    -e "IMG_NAME=$IMG_NAME" \
    "$IMAGE" bash -c '
set -euo pipefail
rm -rf /tmp/rootfs
mkdir -p /tmp/rootfs
tar xf /work/debian-base.tar -C /tmp/rootfs

echo "--- overlay /etc and /usr"
cp -a /overlay-etc/. /tmp/rootfs/etc/
cp -a /overlay-usr/. /tmp/rootfs/usr/
if [ "$FS" = "btrfs" ]; then
    sed -i "s|^LABEL=beryl-debian.*|LABEL=beryl-debian  /  btrfs  defaults,noatime,compress=zstd:1  0 1|" \
        /tmp/rootfs/etc/fstab
else
    sed -i "s|^LABEL=beryl-debian.*|LABEL=beryl-debian  /  ext4  defaults,noatime  0 1|" \
        /tmp/rootfs/etc/fstab
fi
chmod 755 /tmp/rootfs/usr/local/sbin/beryl-battery-log \
    /tmp/rootfs/usr/local/sbin/beryl-resize \
    /tmp/rootfs/usr/local/sbin/beryl-wifi-screen \
    /tmp/rootfs/usr/local/sbin/beryl-screen /tmp/rootfs/usr/local/sbin/beryl-usb-gadget \
    /tmp/rootfs/usr/local/sbin/beryl-update-issue \
    /tmp/rootfs/usr/local/sbin/beryl-osk
if [ "$INCLUDE_DIAGNOSTICS" = 1 ]; then
    install -m755 /diagnostics/beryl-display-reset /tmp/rootfs/usr/local/sbin/
fi
chown root:root /tmp/rootfs/etc/NetworkManager/dispatcher.d/90-beryl-issue
chmod 755 /tmp/rootfs/etc/NetworkManager/dispatcher.d/90-beryl-issue
chmod 600 /tmp/rootfs/etc/NetworkManager/system-connections/*.nmconnection 2>/dev/null || true
chmod 644 /tmp/rootfs/etc/udev/rules.d/99-beryl-usb0.rules

# docker.io in trixie does not ship the CLI; install the static one.
install -m755 /docker-cli/docker /tmp/rootfs/usr/bin/docker
# Buffyboard TTY on-screen keyboard + volume/gesture trigger daemon.
install -m755 /buffyboard/buffyboard /tmp/rootfs/usr/local/bin/buffyboard
install -m755 /buffyboard/beryl-osk-trigger /tmp/rootfs/usr/local/sbin/beryl-osk-trigger
# Real-time sensor HUD (bubble level + compass + IMU/ALS) and GPU tools.
install -m755 /tools-arm64/beryl-sensors /tmp/rootfs/usr/local/bin/beryl-sensors
if [ "$GPU" != 0 ]; then
    cp -a /gpu/. /tmp/rootfs/
    chown -R root:root /tmp/rootfs/opt/beryl-gpu
    chmod 755 /tmp/rootfs/usr/local/bin/{beryl-denial,beryl-denial-settings,beryl-gpu-run} \
        /tmp/rootfs/usr/local/sbin/beryl-mount-android-blobs
    if [ -f /hybris/hybris-arm64.tar.gz ]; then
        tar -C /tmp/rootfs -xzf /hybris/hybris-arm64.tar.gz
    fi
    for so in libvulkan_beryl_pvr.so libberyl_kms_gbm.so; do
        [ -f "/hybris/$so" ] && install -m755 "/hybris/$so" "/tmp/rootfs/opt/hybris/lib/$so"
    done
    if [ -x /hybris/denial/deniald ]; then
        dst=/tmp/rootfs/opt/beryl-denial
        layers="$dst/share/vulkan/implicit_layer.d"
        install -d "$layers"
        install -m755 /hybris/denial/deniald "$dst/"
        install -m755 /hybris/denial/libVkLayer_window_system_integration.so "$layers/"
        install -m644 /hybris/denial/beryl-wsi.json "$layers/"
        install -m644 /hybris/denial/*LICENSE "$dst/"
        apps=/tmp/rootfs/usr/lib/denial-apps
        if [ -x "$apps/settings" ]; then
            if [ ! -e "$apps/settings.real" ]; then
                mv "$apps/settings" "$apps/settings.real"
            fi
            install -m755 /gpu/usr/local/bin/beryl-denial-settings "$apps/settings"
        fi
    fi
    for t in beryl-gears beryl-vulkan-info; do
        [ -f "/tools-arm64/$t" ] && install -m755 "/tools-arm64/$t" "/tmp/rootfs/usr/local/bin/$t"
    done
fi

# Docker leaves /.dockerenv in the exported filesystem.  systemd would then
# detect the phone as a "docker" container: it generates console-getty (which
# fights getty@tty1) and systemd-zram-generator refuses to create zram swap.
rm -f /tmp/rootfs/.dockerenv /tmp/rootfs/.dockerinit

echo "--- board firmware -> /vendor/firmware"
mkdir -p /tmp/rootfs/vendor/firmware
cp -a /firmware/vendor/. /tmp/rootfs/vendor/firmware/ 2>/dev/null || true
cp -f /firmware/WIFI_NVRAM.bin /tmp/rootfs/vendor/firmware/WIFI_NVRAM.bin
if [ -f /firmware/WIFI_CUSTOM.bin ]; then
    cp -f /firmware/WIFI_CUSTOM.bin /tmp/rootfs/vendor/firmware/
fi
if [ "$GPU" != 0 ] && [ -f /firmware/powervr/rgx.fw ]; then
    mkdir -p /tmp/rootfs/lib/firmware
    cp -f /firmware/powervr/rgx.fw /firmware/powervr/rgx.sh /tmp/rootfs/lib/firmware/
    ln -sf rgx.fw /tmp/rootfs/lib/firmware/rgx.fw.35.3.408.101
    ln -sf rgx.sh /tmp/rootfs/lib/firmware/rgx.sh.35.3.408.101
fi

echo "--- out-of-tree modules"
bash /install_modules.sh /tmp/rootfs /modules /kern/linux

echo "--- enable services (offline systemctl inside the rootfs)"
SYSTEMD_OFFLINE=1 chroot /tmp/rootfs /bin/systemctl enable \
    NetworkManager.service ssh.service docker.service containerd.service \
    systemd-timesyncd.service beryl-usb-gadget.service beryl-hwclock.service \
    beryl-resize.service beryl-udhcpd.service beryl-issue.service \
    beryl-wifi-screen.service beryl-battery-log.timer \
    buffyboard.service beryl-osk-trigger.service >/dev/null
SYSTEMD_OFFLINE=1 chroot /tmp/rootfs /bin/systemctl set-default multi-user.target >/dev/null
# console-getty and getty@tty1 share the same VT; keep only the tty1 getty.
SYSTEMD_OFFLINE=1 chroot /tmp/rootfs /bin/systemctl mask console-getty.service >/dev/null
SYSTEMD_OFFLINE=1 chroot /tmp/rootfs /bin/systemctl is-enabled \
    NetworkManager.service docker.service ssh.service beryl-resize.service beryl-wifi-screen.service beryl-battery-log.timer

echo "--- misc system configuration"
echo "Asia/Shanghai" > /tmp/rootfs/etc/timezone
ln -snf /usr/share/zoneinfo/Asia/Shanghai /tmp/rootfs/etc/localtime
mkdir -p /tmp/rootfs/var/lib/systemd /tmp/rootfs/var/log/journal /tmp/rootfs/var/lib/misc
touch /tmp/rootfs/var/lib/misc/udhcpd.leases
: > /tmp/rootfs/etc/machine-id
chmod 644 /tmp/rootfs/etc/machine-id
printf "nameserver 223.5.5.5\nnameserver 119.29.29.29\n" > /tmp/rootfs/etc/resolv.conf
if [ -n "$SSH_PUBKEY" ]; then
    mkdir -p /tmp/rootfs/root/.ssh
    chmod 700 /tmp/rootfs/root/.ssh
    printf "%s\n" "$SSH_PUBKEY" > /tmp/rootfs/root/.ssh/authorized_keys
    chmod 600 /tmp/rootfs/root/.ssh/authorized_keys
fi

echo "--- $FS image ($KSIZE, $IMG_NAME)"
rm -f "/work/$IMG_NAME"
truncate -s "$KSIZE" "/work/$IMG_NAME"
case "$FS" in
ext4)
    mke2fs -t ext4 -L beryl-debian -d /tmp/rootfs "/work/$IMG_NAME" >/dev/null
    dumpe2fs -h "/work/$IMG_NAME" 2>/dev/null |
        grep -E "Block count|Free blocks|Filesystem label"
    ;;
btrfs)
    mkfs.btrfs -L beryl-debian --rootdir /tmp/rootfs "/work/$IMG_NAME" >/dev/null
    btrfs filesystem show "/work/$IMG_NAME" 2>/dev/null |
        grep -E "Label|Total devices|size"
    ;;
esac
sync
ls -lh "/work/$IMG_NAME"
'

# /work is the scratch dir; publish the image at the documented path.
mv "$BASE/$IMG_NAME" "$OUT/$IMG_NAME"

echo "== done: $OUT/$IMG_NAME"
echo "   fastboot flash userdata prebuilt/$IMG_NAME"
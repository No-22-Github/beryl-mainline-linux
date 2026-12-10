#!/bin/bash
set -euo pipefail

BASE="/Users/no22/.gemini/antigravity/scratch/beryl-debian"
OUT="$BASE/out"
mkdir -p "$OUT"

SSH_PUBKEY=""
if [ -f "$HOME/.ssh/id_ed25519.pub" ]; then
    SSH_PUBKEY=$(cat "$HOME/.ssh/id_ed25519.pub")
fi

cat << 'DOCKER_EOF' > "$BASE/Dockerfile"
FROM --platform=linux/arm64 debian:trixie-slim

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    openssh-server \
    wpasupplicant \
    iw \
    iproute2 \
    iputils-ping \
    dhcpcd-base \
    udhcpd \
    rfkill \
    net-tools \
    dnsutils \
    e2fsprogs \
    kmod \
    busybox-static \
    procps \
    htop \
    vim-tiny \
    curl \
    wget \
    ca-certificates \
    sudo \
    tmux \
    fastfetch \
    usbutils \
    pciutils \
    locales \
    && rm -rf /var/lib/apt/lists/*

# Configure OpenSSH for seamless root access over USB/LAN
RUN mkdir -p /run/sshd /root/.ssh && \
    chmod 700 /root/.ssh && \
    sed -i 's/^#\?PermitRootLogin.*/PermitRootLogin yes/' /etc/ssh/sshd_config && \
    sed -i 's/^#\?PermitEmptyPasswords.*/PermitEmptyPasswords yes/' /etc/ssh/sshd_config && \
    sed -i 's/^#\?PasswordAuthentication.*/PasswordAuthentication yes/' /etc/ssh/sshd_config && \
    sed -i 's/^#\?UsePAM.*/UsePAM no/' /etc/ssh/sshd_config && \
    passwd -d root && \
    ssh-keygen -A

# udhcpd config for USB CDC-ECM (172.16.42.1/24)
RUN mkdir -p /var/lib/misc && touch /var/lib/misc/udhcpd.leases && \
    printf "start 172.16.42.2\nend 172.16.42.20\ninterface usb0\nopt subnet 255.255.255.0\nopt lease 86400\n" > /etc/udhcpd.conf

# Generate en_US.UTF-8 locale
RUN sed -i 's/^# *en_US.UTF-8/en_US.UTF-8/' /etc/locale.gen && locale-gen
DOCKER_EOF

echo "=== Building Debian 13 (Trixie) ARM64 base container ==="
docker build --platform linux/arm64 -t beryl-debian-rootfs:trixie "$BASE"

echo "=== Exporting rootfs and building ext4 image (1.2 GB, auto-resizes to 107.2 GB on boot) ==="
CID=$(docker create --platform linux/arm64 beryl-debian-rootfs:trixie /bin/true)
trap 'docker rm -f "$CID" >/dev/null 2>&1 || true' EXIT

docker export "$CID" > "$OUT/debian-base.tar"
docker rm -f "$CID" >/dev/null 2>&1 || true

# Install the repo's init script as PID 1 (it is generated/maintained as
# rootfs/debian13/debian-init; /sbin/alpine-init is a symlink to it).
cp "$(dirname "$0")/debian-init" "$BASE/debian-init"
chmod 755 "$BASE/debian-init"

# Build the ext4 userdata image inside Docker (so mke2fs -d preserves all Linux permissions/symlinks/device nodes!)
docker run --rm --platform linux/arm64 \
    -v "$BASE:/work" \
    -v "$(dirname "$0")/etc:/etc_overlay:ro" \
    -v "$(dirname "$0")/../../prebuilt/firmware:/firmware_overlay:ro" \
    -v "/Users/no22/.gemini/antigravity/scratch/mt6855-mainline/out/modules:/wifi_mods:ro" \
    -e "SSH_PUBKEY=$SSH_PUBKEY" \
    mt6855-kbuild:bookworm bash -c '
set -euo pipefail
apt-get update -qq && apt-get install -y -qq e2fsprogs kmod >/dev/null 2>&1 || true
rm -rf /tmp/rootfs
mkdir -p /tmp/rootfs
tar xf /work/out/debian-base.tar -C /tmp/rootfs
# Overlay /vendor firmware, /lib/modules (6.12), wifi-up.sh, wpa_supplicant.conf
tar xzf /work/beryl-vendor-overlay.tar.gz -C /tmp/rootfs
# Pre-install the out-of-tree CONNAC modules into the layout modprobe expects
# (/lib/modules/<vermagic>/extra) and let depmod build the dependency graph.
KVER=$(strings /wifi_mods/wlan_drv_gen4m_6855.ko 2>/dev/null | sed -n "s/^vermagic=\(.*\) .*/\1/p" | head -1)
[ -n "$KVER" ] || KVER=$(uname -r)
echo "installing modules for kernel $KVER"
mkdir -p "/tmp/rootfs/lib/modules/$KVER/extra"
cp /wifi_mods/*.ko "/tmp/rootfs/lib/modules/$KVER/extra/" 2>/dev/null || true
# standard module configuration for the WiFi stack
install -D -m 644 /etc_overlay/modprobe.d/beryl-wifi.conf /tmp/rootfs/etc/modprobe.d/beryl-wifi.conf
install -D -m 644 /etc_overlay/modules-load.d/beryl-wifi.conf /tmp/rootfs/etc/modules-load.d/beryl-wifi.conf
# board NVRAM record (real MAC + RF calibration), extracted from stock nvram
if [ -f /firmware_overlay/WIFI_NVRAM.bin ]; then
    install -D -m 644 /firmware_overlay/WIFI_NVRAM.bin /tmp/rootfs/vendor/firmware/WIFI_NVRAM.bin
else
    echo "warning: WIFI_NVRAM.bin missing, WiFi will use a random MAC" >&2
fi
depmod -b /tmp/rootfs "$KVER"
# Install reboot-fastboot helper
cat << "RFB_EOF" > /tmp/rootfs/usr/local/bin/reboot-fastboot
#!/bin/sh
MISC=$(for d in /sys/block/sdc/sdc*/uevent; do grep -q "^PARTNAME=misc$" "$d" && echo "/dev/$(basename $(dirname $d))"; done)
if [ -z "$MISC" ]; then
    echo "misc partition not found" >&2
    exit 1
fi
printf "reboot-bootloader\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0" | dd of="$MISC" bs=32 count=1 conv=notrunc,fsync 2>/dev/null
sync
reboot -f
RFB_EOF
chmod 755 /tmp/rootfs/usr/local/bin/reboot-fastboot
# Install debian-init as /sbin/debian-init and symlink /sbin/alpine-init -> debian-init (so init_boot_a works unchanged!)
echo "beryl-debian" > /tmp/rootfs/etc/hostname
printf "127.0.0.1 localhost beryl-debian\n::1 localhost beryl-debian\n" > /tmp/rootfs/etc/hosts
printf "nameserver 223.5.5.5\nnameserver 119.29.29.29\n" > /tmp/rootfs/etc/resolv.conf
cp /work/debian-init /tmp/rootfs/sbin/debian-init
chmod 755 /tmp/rootfs/sbin/debian-init
ln -sf debian-init /tmp/rootfs/sbin/alpine-init
# Add Mac SSH pubkey
if [ -n "$SSH_PUBKEY" ]; then
    mkdir -p /tmp/rootfs/root/.ssh
    chmod 700 /tmp/rootfs/root/.ssh
    echo "$SSH_PUBKEY" > /tmp/rootfs/root/.ssh/authorized_keys
    chmod 600 /tmp/rootfs/root/.ssh/authorized_keys
fi
# Create ext4 image (1200 MB, expands online to 107.2 GB on first boot)
rm -f /work/out/userdata-debian.img
truncate -s 1200M /work/out/userdata-debian.img
mke2fs -t ext4 -L beryl-debian -d /tmp/rootfs /work/out/userdata-debian.img
ls -lh /work/out/userdata-debian.img
'

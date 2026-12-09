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

cat << 'INIT_EOF' > "$BASE/debian-init"
#!/bin/sh
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t tmpfs -o mode=0755 tmpfs /dev
mkdir -p /dev/pts /dev/shm /run /run/sshd /tmp
mount -t devpts devpts /dev/pts
mount -t tmpfs tmpfs /dev/shm
mount -t tmpfs tmpfs /run
mkdir -p /run/sshd
mount -t tmpfs tmpfs /tmp
mount -t configfs configfs /sys/kernel/config 2>/dev/null || true

mknod -m 666 /dev/null c 1 3 2>/dev/null || true
mknod -m 666 /dev/zero c 1 5 2>/dev/null || true
mknod -m 600 /dev/console c 5 1 2>/dev/null || true
mknod -m 666 /dev/tty c 5 0 2>/dev/null || true
mknod -m 666 /dev/tty0 c 4 0 2>/dev/null || true
mknod -m 666 /dev/ptmx c 5 2 2>/dev/null || true
mknod -m 666 /dev/urandom c 1 9 2>/dev/null || true
mknod -m 666 /dev/random c 1 8 2>/dev/null || true

exec </dev/null >/var/log/debian-init.log 2>&1
KVER=$(uname -r)
echo "=== Debian 13 (Trixie) ARM64 on Redmi Note 14 5G ($KVER) ==="
hostname -F /etc/hostname

# Populate /dev using busybox mdev
busybox mdev -s
busybox mdev -d 2>/dev/null || true

# Online-expand ext4 userdata to full 107.2 GB on first boot
if [ ! -f /var/lib/beryl-resized ]; then
    for dev in /dev/sdc73; do
        if [ -b "$dev" ]; then
            resize2fs "$dev" && touch /var/lib/beryl-resized
        fi
    done
fi

# Save per-kernel boot logs
dmesg > "/var/log/dmesg-$KVER.log" 2>/dev/null || true
cp /var/log/initramfs.log "/var/log/initramfs-$KVER.log" 2>/dev/null || true

# Kick hardware watchdog
for wd in /dev/watchdog /dev/watchdog0; do
    if [ -c "$wd" ]; then
        busybox watchdog -t 10 -T 60 "$wd" 2>/dev/null || true
        break
    fi
done

# Bring up loopback + USB CDC-ECM network
ip link set lo up
ip link set usb0 up 2>/dev/null || true
ip addr replace 172.16.42.1/24 dev usb0 2>/dev/null || true

# Start DHCP server on usb0 + OpenSSH server + busybox telnetd fallback
touch /var/lib/misc/udhcpd.leases
udhcpd /etc/udhcpd.conf 2>/dev/null || true
chmod 755 /run/sshd
/usr/sbin/sshd -D -e >/var/log/sshd.log 2>&1 &
busybox telnetd -l /bin/bash -p 23 2>/dev/null || true
sleep 1

# Bring up Wi-Fi on 6.12 GKI; show live Debian dashboard on Mainline 7.4
case "$KVER" in
    6.12*)
        if [ -x /usr/local/bin/wifi-up.sh ]; then
            /usr/local/bin/wifi-up.sh >/var/log/wifi-up.log 2>&1 &
        fi
        ;;
    *)
        if [ -c /dev/tty0 ]; then
            {
                printf "\033[2J\033[H"
                echo "========================================================"
                echo "  Redmi Note 14 5G (MT6855) - Debian 13 + Mainline 7.4!"
                echo "========================================================"
                echo ""
                fastfetch --pipe 2>/dev/null || uname -a
                echo ""
                echo "--- Network & Storage ---"
                ip -br addr
                df -h /
                echo "--- SSH / Ports ---"
                ss -tlnp 2>/dev/null | head -n 6
                cat /var/log/sshd.log 2>/dev/null | tail -n 4
            } > /dev/tty0 2>&1
        fi
        ;;
esac

if [ -w /sys/class/leds/lcd-backlight/brightness ]; then
    echo 120 > /sys/class/leds/lcd-backlight/brightness 2>/dev/null || true
fi

sync

# Keep PID 1 alive (and spawn shell on USB serial if present)
while true; do
    if [ -c /dev/ttyGS0 ]; then
        setsid sh -c 'exec /bin/bash -l </dev/ttyGS0 >/dev/ttyGS0 2>&1'
    fi
    sleep 5
done
INIT_EOF
chmod 755 "$BASE/debian-init"

# Build the ext4 userdata image inside Docker (so mke2fs -d preserves all Linux permissions/symlinks/device nodes!)
docker run --rm --platform linux/arm64 \
    -v "$BASE:/work" \
    -v "/Users/no22/.gemini/antigravity/scratch/mt6855-mainline/out/modules:/wifi_mods:ro" \
    -e "SSH_PUBKEY=$SSH_PUBKEY" \
    mt6855-kbuild:bookworm bash -c '
set -euo pipefail
apt-get update -qq && apt-get install -y -qq e2fsprogs >/dev/null 2>&1 || true
rm -rf /tmp/rootfs
mkdir -p /tmp/rootfs
tar xf /work/out/debian-base.tar -C /tmp/rootfs
# Overlay /vendor firmware, /lib/modules (6.12), wifi-up.sh, wpa_supplicant.conf
tar xzf /work/beryl-vendor-overlay.tar.gz -C /tmp/rootfs
# Pre-install all 5 Mainline 7.4.0-rc6 Wi-Fi modules
mkdir -p /tmp/rootfs/lib/modules/7.4.0-rc6-mainline
cp /wifi_mods/*.ko /tmp/rootfs/lib/modules/7.4.0-rc6-mainline/ 2>/dev/null || true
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

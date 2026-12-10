#!/bin/bash
# Build the beryl initramfs (init_boot-linux.img) in Docker.
#
# The initramfs is a plain busybox initramfs: it mounts userdata, moves the API
# filesystems into the new root and execs systemd.  The USB gadget, DHCP and
# telnet only exist on the rescue path.
#
# Output: prebuilt/init_boot-linux.img
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
IMAGE=${IMAGE:-mt6855-kbuild:bookworm}
OUT="$REPO/prebuilt"

if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    docker build -t "$IMAGE" -f "$REPO/docker/Dockerfile.kbuild" "$REPO/docker"
fi

docker run --rm \
    -v "$REPO/rootfs/initramfs":/src:ro \
    -v "$REPO/scripts":/scripts:ro \
    "$IMAGE" bash -c '
set -euo pipefail
rm -rf /tmp/ir /tmp/init_boot.img /tmp/ramdisk.lz4
mkdir -p /tmp/ir/bin /tmp/ir/proc /tmp/ir/sys /tmp/ir/dev/pts /tmp/ir/dev/shm \
         /tmp/ir/run /tmp/ir/tmp /tmp/ir/newroot

install -m755 /bin/busybox /tmp/ir/bin/busybox
# Symlink all busybox applets into /bin, pointing at /bin/busybox.
chroot /tmp/ir /bin/busybox --install -s /bin >/dev/null 2>&1
install -m755 /src/init /tmp/ir/init

cd /tmp/ir
find . -mindepth 1 | sed "s|^\./||" | cpio -o -H newc --quiet | lz4 -l -9 > /tmp/ramdisk.lz4
python3 /scripts/mkbootimg.py --header_version 4 \
    --ramdisk /tmp/ramdisk.lz4 -o /tmp/init_boot.img
ls -lh /tmp/ramdisk.lz4 /tmp/init_boot.img >&2
tar cf - -C /tmp init_boot.img
' > /tmp/beryl-init_boot.tar

rm -rf /tmp/beryl-init_boot
mkdir -p /tmp/beryl-init_boot
tar xf /tmp/beryl-init_boot.tar -C /tmp/beryl-init_boot
install -m644 /tmp/beryl-init_boot/init_boot.img "$OUT/init_boot-linux.img"
rm -rf /tmp/beryl-init_boot /tmp/beryl-init_boot.tar

ls -lh "$OUT/init_boot-linux.img"
echo "== done: fastboot flash init_boot_a prebuilt/init_boot-linux.img"

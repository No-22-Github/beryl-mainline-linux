#!/bin/bash
set -euo pipefail

BASE="/Users/no22/.gemini/antigravity/scratch/beryl-linux"
INITRD="$BASE/build/initrd"
OUT="$BASE/out"

rm -rf "$INITRD"
mkdir -p "$INITRD/sbin" "$INITRD/proc" "$INITRD/sys" "$INITRD/dev" "$INITRD/tmp" "$INITRD/newroot" "$INITRD/run" "$OUT"

cp "$BASE/downloads/bb_extract/bin/busybox.static" "$INITRD/sbin/busybox"
chmod 755 "$INITRD/sbin/busybox"
ln -s busybox "$INITRD/sbin/sh"

cat << 'INIT_EOF' > "$INITRD/init"
#!/sbin/sh
BB=/sbin/busybox
export PATH=/sbin:/usr/sbin:/bin:/usr/bin

$BB mount -t proc proc /proc
$BB mount -t sysfs sysfs /sys
$BB mount -t tmpfs -o mode=0755 tmpfs /dev
$BB mkdir -p /dev/pts /dev/shm /run /tmp
$BB mount -t devpts devpts /dev/pts
$BB mount -t tmpfs tmpfs /tmp
$BB mount -t tmpfs tmpfs /run
$BB mount -t configfs configfs /sys/kernel/config 2>/dev/null || true

$BB mknod -m 666 /dev/null c 1 3 2>/dev/null || true
$BB mknod -m 666 /dev/zero c 1 5 2>/dev/null || true
$BB mknod -m 600 /dev/console c 5 1 2>/dev/null || true
$BB mknod -m 666 /dev/tty c 5 0 2>/dev/null || true
$BB mknod -m 666 /dev/ptmx c 5 2 2>/dev/null || true
$BB mknod -m 666 /dev/urandom c 1 9 2>/dev/null || true
$BB mknod -m 666 /dev/random c 1 8 2>/dev/null || true

exec </dev/null >/tmp/init.log 2>&1
echo "=== beryl-linux initramfs v2 starting ==="

# Load first-stage modules from vendor_boot (/lib/modules/modules.load)
# 3 passes resolves out-of-order dependencies in modules.load (e.g. musb_boost before musb_hdrc)
# Must keep aee_aed.ko & mrdump.ko because musb_hdrc & mediatek_drm_v1 depend on them!
if [ -f /lib/modules/modules.load ]; then
    for pass in 1 2 3; do
        while IFS= read -r mod; do
            [ -z "$mod" ] && continue
            case "$mod" in
                \#*|aee_hangdet.ko|monitor_hang.ko)
                    continue ;;
            esac
            if [ -f "/lib/modules/$mod" ]; then
                $BB insmod "/lib/modules/$mod" 2>/dev/null || true
            fi
        done < /lib/modules/modules.load
    done
fi

$BB mdev -s
$BB sleep 1
$BB mdev -s

# Kick watchdog if present
for wd in /dev/watchdog /dev/watchdog0; do
    if [ -c "$wd" ]; then
        $BB watchdog -t 10 -T 60 "$wd" 2>/dev/null || true
        break
    fi
done

# Force USB role to device/peripheral if usb_role class exists
for role in /sys/class/usb_role/*/role; do
    [ -w "$role" ] && echo device > "$role" 2>/dev/null || true
done

# Single-function CDC-ECM USB Ethernet Gadget (native macOS support, low endpoint count for musb-hdrc)
setup_usb_ecm() {
    G=/sys/kernel/config/usb_gadget/g1
    $BB mkdir -p "$G"
    echo 0x1d6b > "$G/idVendor"
    echo 0x0104 > "$G/idProduct"
    echo 0x0100 > "$G/bcdDevice"
    echo 0x0200 > "$G/bcdUSB"
    echo 0x02 > "$G/bDeviceClass"
    $BB mkdir -p "$G/strings/0x409"
    echo "beryl-linux-01" > "$G/strings/0x409/serialnumber"
    echo "Redmi" > "$G/strings/0x409/manufacturer"
    echo "Beryl Native Linux" > "$G/strings/0x409/product"

    $BB mkdir -p "$G/configs/c.1/strings/0x409"
    echo "CDC ECM" > "$G/configs/c.1/strings/0x409/configuration"
    echo 500 > "$G/configs/c.1/MaxPower"

    $BB mkdir -p "$G/functions/ecm.usb0"
    echo "02:11:22:33:44:55" > "$G/functions/ecm.usb0/dev_addr"
    echo "02:11:22:33:44:56" > "$G/functions/ecm.usb0/host_addr"
    $BB ln -s "$G/functions/ecm.usb0" "$G/configs/c.1/"

    UDC=""
    for i in 1 2 3 4 5 6 7 8; do
        UDC=$($BB ls /sys/class/udc 2>/dev/null | $BB head -n 1)
        [ -n "$UDC" ] && break
        $BB sleep 1
    done
    echo "UDC=$UDC"
    if [ -n "$UDC" ]; then
        echo "" > "$G/UDC" 2>/dev/null || true
        echo "$UDC" > "$G/UDC" && echo "USB ECM bound to $UDC OK" || echo "USB ECM bind FAILED"
    fi
}

setup_usb_ecm
$BB sleep 1
$BB mdev -s

# Bring up usb0
$BB ip link set lo up 2>/dev/null || true
$BB ip link set usb0 up 2>/dev/null || true
$BB ip addr replace 172.16.42.1/24 dev usb0 2>/dev/null || true

# Blink backlight once to signal USB gadget init done
BL=/sys/class/leds/lcd-backlight/brightness
if [ -w "$BL" ]; then
    echo 20 > "$BL" 2>/dev/null || true
    $BB sleep 1
    echo 150 > "$BL" 2>/dev/null || true
fi

# Find and mount userdata (Alpine Linux ext4 rootfs)
USERDATA_DEV=""
for i in 1 2 3 4 5; do
    for ue in /sys/class/block/*/uevent; do
        if $BB grep -q '^PARTNAME=userdata$' "$ue" 2>/dev/null; then
            DEVNAME=$($BB sed -n 's/^DEVNAME=//p' "$ue")
            [ -n "$DEVNAME" ] && USERDATA_DEV="/dev/$DEVNAME" && break
        fi
    done
    [ -n "$USERDATA_DEV" ] && break
    $BB sleep 1
    $BB mdev -s
done

echo "USERDATA_DEV=$USERDATA_DEV"

if [ -n "$USERDATA_DEV" ] && [ -b "$USERDATA_DEV" ]; then
    if $BB mount -t ext4 -o rw,noatime "$USERDATA_DEV" /newroot; then
        $BB mkdir -p /newroot/var/log
        $BB cp /tmp/init.log /newroot/var/log/initramfs.log 2>/dev/null || true
        $BB dmesg > /newroot/var/log/initramfs-dmesg.log 2>/dev/null || true
        if [ -x /newroot/sbin/alpine-init ]; then
            echo "Switching root to Alpine Linux on $USERDATA_DEV"
            $BB umount /sys/kernel/config 2>/dev/null || true
            $BB umount /dev/pts 2>/dev/null || true
            $BB umount /dev 2>/dev/null || true
            $BB umount /tmp 2>/dev/null || true
            $BB umount /run 2>/dev/null || true
            $BB umount /sys 2>/dev/null || true
            $BB umount /proc 2>/dev/null || true
            exec $BB switch_root /newroot /sbin/alpine-init
        fi
    fi
fi

# Fallback: stay in initramfs with live USB telnetd + udhcpd
echo "Entering initramfs rescue shell"
$BB cat << 'DHCP_EOF' > /tmp/udhcpd.conf
start 172.16.42.2
end 172.16.42.20
interface usb0
opt subnet 255.255.255.0
opt lease 86400
DHCP_EOF
$BB udhcpd /tmp/udhcpd.conf 2>/dev/null || true
$BB telnetd -l /sbin/sh -p 23 2>/dev/null || true
while true; do
    $BB sleep 10
done
INIT_EOF
chmod 755 "$INITRD/init"

# Pack without leading ./ to match stock init_boot cpio layout
(cd "$INITRD" && find . -mindepth 1 | sed 's|^\./||' | cpio -o -H newc --quiet | lz4 -l -9 > "$OUT/ramdisk.lz4")
python3 "$BASE/downloads/mkbootimg.py" \
    --header_version 4 \
    --ramdisk "$OUT/ramdisk.lz4" \
    -o "$OUT/init_boot-linux.img"
ls -lh "$OUT/init_boot-linux.img"

#!/bin/sh
set -u
dmesg -n 3 2>/dev/null || true
MOD=/lib/modules/7.4.0-rc6-mainline

insmod "$MOD/btif_drv.ko" 2>/dev/null || true
insmod "$MOD/mtk_wifi_shim.ko" 2>/dev/null || true
insmod "$MOD/wmt_drv.ko" 2>/dev/null || true

timeout 15 /vendor/bin/wmt_loader >/var/log/wmt_loader.log 2>&1 || true
nohup env LD_PRELOAD=/vendor/lib64/libfakeprop.so /vendor/bin/wmt_launcher -p /vendor/firmware/ -o 1 </dev/null >/var/log/wmt_launcher.log 2>&1 &
sleep 3

insmod "$MOD/wmt_chrdev_wifi.ko" 2>/dev/null || true
insmod "$MOD/wlan_drv_gen4m_6855.ko" 2>/dev/null || true
sleep 1

{ printf "WR-BUF:NVRAM"; dd if=/dev/zero bs=1024 count=1 2>/dev/null; } | dd of=/dev/wmtWifi bs=2048 count=1 2>/dev/null || true
echo 1 > /dev/wmtWifi 2>/dev/null || true

for i in $(seq 1 10); do
    ip link show wlan0 >/dev/null 2>&1 && break
    sleep 1
done

if ip link show wlan0 >/dev/null 2>&1; then
    ip link set wlan0 up
    nohup wpa_supplicant -i wlan0 -c /etc/wpa_supplicant/wpa_supplicant.conf </dev/null >/var/log/wpa_supplicant.log 2>&1 &
    for i in $(seq 1 15); do
        iw dev wlan0 link 2>/dev/null | grep -q "Connected to" && break
        sleep 1
    done
    dhcpcd -4 -1 wlan0 >/var/log/dhcpcd.log 2>&1 || true
    ntpdate -u ntp.aliyun.com >/dev/null 2>&1 || true
fi

if [ -c /dev/tty0 ]; then
    {
        printf "\033[2J\033[H"
        echo "========================================================"
        echo "  Redmi Note 14 5G (MT6855) - Debian 13 + Mainline 7.4!"
        echo "========================================================"
        echo ""
        fastfetch --pipe 2>/dev/null || uname -a
        echo ""
        echo "--- Network ---"
        ip -br addr
        echo ""
        iw dev wlan0 link 2>/dev/null || true
    } > /dev/tty0 2>&1
fi

# systemd + Docker + NetworkManager on beryl (MT6855)

This documents the userspace switch from the old `debian-init` PID 1 script to
systemd, and what was needed in the kernel.

## Kernel changes (kernel/configs/mt6855_beryl_defconfig)

The 7.4 config already had cgroups v2, namespaces, seccomp, overlayfs, veth,
bridge and tun. Added for Docker / NetworkManager:

| Area | Config |
| --- | --- |
| nftables (iptables-nft, Docker default on Debian 13) | `NF_TABLES_INET/IPV4/IPV6/ARP/BRIDGE`, `NFT_CT/MASQ/NAT/REDIR/REJECT/FIB/COMPAT`, `NF_NAT_MASQUERADE`, `NF_CONNTRACK_MARK` |
| legacy iptables (iptables-legacy) | `NETFILTER_XTABLES_LEGACY`, `IP_NF_IPTABLES_LEGACY`, `IP6_NF_IPTABLES_LEGACY`, `IP_NF_{FILTER,NAT,MANGLE,RAW}`, `IP6_NF_{FILTER,NAT,MANGLE,RAW}`, masquerade/reject/redirect targets |
| docker networks | `MACVLAN=y`, `IPVLAN=y`, `VXLAN=y`, `DUMMY=y`, `VLAN_8021Q=y`, `BRIDGE_VLAN_FILTERING=y`, `NET_SCH_INGRESS/CLS_ACT/CLS_BPF/ACT_BPF` |
| routing | `IP_ADVANCED_ROUTER`, `IP_MULTIPLE_TABLES`, `IPV6_MULTIPLE_TABLES`, `IPV6_SUBTREES` |
| cgroups / systemd | `PSI`, `CGROUP_MISC`, `BLK_DEV_THROTTLING`, `TMPFS_XATTR`, `FS_POSIX_ACL`, `EXT4_FS_POSIX_ACL/SECURITY` |
| swap | `ZRAM=y` (lzo-rle), `ZSMALLOC=y` |
| userspace crypto (iwd / WPA3 capable tooling) | `CRYPTO_USER_API_HASH/SKCIPHER/AEAD`, `KEY_DH_OPERATIONS` |
| diagnostics | `INET_DIAG`, `PACKET_DIAG`, `UNIX_DIAG` |

The pre-existing cgroup v2 setup (`CONFIG_MEMCG_V1` off, `CGROUP_SCHED/PIDS/
FREEZER/DEVICE/HUGETLB/BLK_CGROUP/BPF` on) is what Docker uses; no controller
changes were needed.

Rebuild:

```sh
scripts/build_kernel.sh              # Image + DTB -> prebuilt/, boot-mainline.img
scripts/build_wifi_modules.sh        # CONNAC/WMT stack
scripts/fetch_docker_cli.sh          # arm64 docker CLI (not shipped by trixie docker.io)
rootfs/debian13/build_debian.sh      # userdata-debian.img
```

## Gotchas found on the first real boot

- **`/.dockerenv` must not end up in the image.** Docker creates it in the
  container root and `docker export` carries it over. systemd then detects the
  phone as a `docker` container: it generates `console-getty.service` (which
  fights `getty@tty1` for the VT and both die with SIGHUP) and
  `systemd-zram-generator` exits early ("Found container virtualization
  docker") instead of creating swap. `build_debian.sh` deletes it and masks
  `console-getty.service` as a belt-and-braces measure.
- **Debian 13's `docker.io` has no `/usr/bin/docker`.** The CLI is only a
  `Recommends: docker-cli`, and `docker-cli` has no candidate in trixie. The
  build installs the official static CLI (`scripts/fetch_docker_cli.sh`,
  version 27.5.1, cached in `prebuilt/docker-cli/`).
- **NetworkManager marks USB gadget netdevs unmanaged** through
  `/usr/lib/udev/rules.d/85-nm-unmanaged.rules`
  (`ENV{DEVTYPE}=="gadget", ENV{NM_UNMANAGED}="1"`). beryl relies on `usb0`,
  so `/etc/udev/rules.d/99-beryl-usb0.rules` clears the flag (99 sorts after
  85).
- **`ip6tables: true` requires Docker experimental mode.** It is not needed for
  the default bridge, so `daemon.json` only enables `iptables`.

## Watchdog: why RuntimeWatchdogSec=15

`drivers/watchdog/mtk_wdt.c` has `WDT_MAX_TIMEOUT 31` and the LK-enabled timer
runs with a 35 s window. systemd pings at half the configured value, so 15 s
leaves plenty of margin; 60 s (the common desktop setting) would be rejected
and could reset the phone mid-boot.

systemd only discovers the device through `/sys/class/watchdog`, so
`CONFIG_WATCHDOG_SYSFS=y` is required for PID 1 to open `/dev/watchdog`
(otherwise it stays silent and the kernel auto-kick keeps the timer alive via
`WATCHDOG_HANDLE_BOOT_ENABLED=y`). With sysfs enabled, the boot log shows:

```
systemd[1]: Using hardware watchdog 'mtk-wdt', version 0, device /dev/watchdog
systemd[1]: Set hardware watchdog to 15s.
```

The kernel's own auto-kick remains the fallback until systemd opens the device.

## NetworkManager

`NetworkManager` starts `wpa_supplicant` itself over D-Bus with the nl80211
driver; nothing else may own the interface.

- `/etc/NetworkManager/NetworkManager.conf`
  - `dns=default`, `rc-manager=file` — NetworkManager writes `/etc/resolv.conf`
    (no systemd-resolved, which also keeps DNS working inside Docker containers)
  - `wifi.scan-rand-mac-address=no` — the MT6631 MAC comes from the board NVRAM
  - `wifi.powersave=2` — vendor firmware is more stable with PS off
  - `p2p0`/`p2p1` unmanaged
- `/etc/NetworkManager/system-connections/usb0.nmconnection` — static
  `172.16.42.1/24`, `never-default`, so USB CDC-ECM SSH keeps working
- `/etc/NetworkManager/system-connections/beryl-wifi.nmconnection` — WPA-PSK
  profile baked at build time from the (gitignored) local file

Useful commands:

```sh
nmcli device status
nmcli device wifi list
nmcli device wifi connect "<SSID>" password "<PSK>"
nmcli connection show
iw dev wlan0 link
iw dev wlan0 scan | grep SSID
```

`iw` works for nl80211 diagnostics and for dropping into manual control
(`nmcli device set wlan0 managed no`), but WPA2/WPA3 association still needs
`wpa_supplicant`; NetworkManager is the normal path.

`beryl-udhcpd.service` waits for the usb0 address and serves
`172.16.42.2-20` to the USB host.

## systemd units added

| Unit | Purpose |
| --- | --- |
| `beryl-usb-gadget.service` | creates the USB CDC-ECM gadget on configfs and binds it to the UDC, before NetworkManager starts |
| `beryl-resize.service` | online `resize2fs` of the userdata partition on first boot (flags `/var/lib/beryl-resized`) |
| `beryl-udhcpd.service` | DHCP for the USB CDC-ECM link |
| `beryl-hwclock.service` | writes the system clock to the MT6685 RTC on shutdown (`busybox hwclock -u -w`) |
| `beryl-console.service` | boot dashboard on `/dev/tty0` |
| `systemd-timesyncd` | NTP (falls back to the RTC when offline); servers `ntp.aliyun.com` |
| `systemd-zram-generator` | zram0 swap, `min(ram/2, 4 GiB)`, zstd |

## Boot chain

```
boot_a (Image) + init_boot_a (busybox initramfs) + vendor_boot_a (DTB)
  → /init mounts userdata (tries BTRFS then ext4, found by GPT name), moves /dev /proc /sys /run
  → exec switch_root /newroot /sbin/init
  → systemd: modules-load.d (wifi/battery/rtc) → beryl-usb-gadget → NetworkManager
```

The initramfs has no beryl-specific services on the normal path; only the
rescue path (root mount failed) creates the USB gadget, runs udhcpd/telnetd and
keeps the watchdog alive. The old `debian-init`/`alpine-init` scripts are gone.

The `usb0` netdev appears from `beryl-usb-gadget.service` *before* NM starts,
so NM activates `/etc/NetworkManager/system-connections/usb0.nmconnection`
normally (no "externally configured" state). NetworkManager's generic rule that
marks gadget netdevs unmanaged is overridden by
`/etc/udev/rules.d/99-beryl-usb0.rules`.

## Hardware RTC (MT6685)

`drivers/mt6685_rtc` is a minimal out-of-tree driver: MT6685 is SPMI SID 9 and
mainline has no MT6855 SPMI controller, so the driver uses the shared
`beryl_pmif` AP PMIF SWINF2 arbiter (proven on this board). It implements
`read_time`/`set_time` and registers `rtc0`; alarms/power-off alarms are not
implemented.

- `softdep mt6685_rtc pre: beryl_pmif` — the shared SWINF2 arbiter must be up
  first; `wmt_drv` is no longer a dependency.
- Register protocol follows MediaTek's downstream `rtc-mt6685.c`
  (BBPU reload + WRTGR trigger; year 0 = 1968).
- On module probe the kernel's RTC class sets the system clock from the RTC;
  `systemd-timesyncd` corrects it once the network is up.
- `beryl-hwclock.service` stores the current time back on shutdown.

Check it with:

```sh
busybox hwclock -u -r
cat /sys/class/rtc/rtc0/{date,time}
```

## Entering fastboot from Linux

The misc `boot-bootloader` command is ignored by this LK. The boot mode is the
MTK TOPRGU register (stock DTS `syscon-reboot-mode`: offset `0x24`, mask `0x0f`,
bootloader = `0x03`). `reboot-fastboot` writes it through `/dev/mem`:

```sh
reboot-fastboot     # busybox devmem 0x1c007024, set low nibble to 3, reboot
```

## Docker

Packages: `docker.io`, `containerd`, `runc` (Debian 13). Daemon config
`/etc/docker/daemon.json` pins `overlay2`, rotates json-file logs (10 MB × 3)
and enables `iptables`. `ip6tables` is intentionally off: Docker only accepts
it together with experimental mode, and the default bridge does not need it.

Validation after boot:

```sh
systemctl status docker
docker info | grep -E "Storage Driver|Cgroup"
docker run --rm --network host alpine uname -a
docker run --rm -p 8080:80 nginx   # exercises bridge + NAT
```

Storage lives in `/var/lib/docker` on the 108 GB BTRFS userdata (overlay2
backing BTRFS works in testing, but is not Docker's officially recommended
configuration).

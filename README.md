# beryl-mainline-linux

Mainline Linux (`7.4.0-rc6`) + **Debian 13 (Trixie) ARM64** port for **Xiaomi Redmi Note 14 5G** (codename `beryl`, model `24094RAD4C`, MediaTek **MT6855** / Dimensity 7025-Ultra + **MT6631** CONNAC 1.x Wi-Fi).

Boots Debian directly on bare metal with full 108 GB UFS storage, 1080×2400 AMOLED console, USB CDC-ECM Ethernet, working onboard Wi-Fi (`wlan0`), touchscreen, keys, cpufreq and thermal sensors.

The kernel is upstream Linux `7.4.0-rc6` plus the documented patch series in
`kernel/patches/0001`–`0048` and ported out-of-tree Wi-Fi modules. For the
verified feature matrix, build/flash commands and known blockers, see
[`docs/STATUS.md`](docs/STATUS.md); display is KMS route 2 (DSC) at 60 Hz
(compressed 8 bpp) with the LK-handover/`simpledrm` path as fallback. PowerVR acceleration uses
libhybris and Android GPU/Bionic libraries mounted read-only from the original
`super` partition. See [GPU setup](docs/DENIAL_GPU.md).

---

## Hardware Support Matrix

| Subsystem | Status | Notes |
| --- | --- | --- |
| **CPU (MT6855, 2×A78 + 6×A55)** | ✅ Working | All 8 cores online, PSCI SMP, ARMv8 Arch Timer |
| **RAM (8 GB LPDDR4X)** | ✅ Working | 7.3 GiB usable (~140 MiB used at boot with Debian 13) |
| **cpufreq (2 clusters)** | ✅ Working | `mediatek-cpufreq-hw` + LK-programmed LUT; A55 500 MHz–2.0 GHz, A78 500 MHz–2.2 GHz; LUT clipped to the board maximum |
| **Thermal (LVTS)** | ✅ Working | 22 thermal zones (`cpu_big1`, `cpu_little1`, `gpu1`, …) |
| **Touchscreen** | ✅ Working | FocalTech FT3519T on I2C0 `0x38`, MT-B 10 slots; native controller coordinates (no software calibration) |
| **Power / volume keys** | ✅ Working | VOL-DOWN via `mtk-kpd`; VOL-UP/POWER via the PMIC `mt6363_keys` module |
| **Display (1080×2400 AMOLED)** | ✅ KMS 60 Hz | `mediatek-drm` KMS route 2: OVL0→DSC0→DSI0, DSC 1.1/8bpp/2 slices, `mediatekdrmfb` console, 1080×2400@60. `simpledrm` stays as an fb1 fallback. |
| **Hardware backlight / brightness** | ✅ Working | DCS `0x51/0x53` through the panel driver (KMS or LK handover); `/sys/class/backlight/o17-38-0c-0a`, 0..4095 with a minimum of 16; `bl_power` = `0x28/0x10` screen off and `0x11/0x29` wake; Orbital's brightness slider works |
| **Refresh rate** | ✅ 60 Hz | Panel supports 60/90/120 Hz; KMS route 2 DSC runs 60 Hz. 90/120 Hz is deferred on purpose: without a GPU (all rendering is CPU/software) the gain is small, and the DDIC needs panel FFC tables plus a cold power cycle to leave the high-rate trim state |
| **Software screen off** | ✅ Working | DCS `bl_power` is the preferred off/on path; `beryl-screen {off,on,orbital}` remains the software-blackout fallback |
| **UFS Storage (Samsung 128 GB)** | ✅ Working | `ufs-mediatek` + `sd`, full 108 GB BTRFS `userdata` (`/dev/sdc73`), grown online from a 2 GB image |
| **USB 2.0 Gadget (`musb-hdrc` + `phy-mtk-tphy`)** | ✅ Working | CDC-ECM USB Ethernet (`172.16.42.1/24`), OpenSSH over USB |
| **Hardware Watchdog (`mtk-wdt`)** | ✅ Working | systemd owns `/dev/watchdog` (`RuntimeWatchdogSec=15`, mtk-wdt max is 31 s) with `CONFIG_WATCHDOG_SYSFS=y`; kernel auto-kick (`WATCHDOG_HANDLE_BOOT_ENABLED=y`) remains the boot-time fallback |
| **Onboard Wi-Fi (MT6631 CONNAC 1.x)** | ✅ Working | `btif_drv` + `mtk_wifi_shim` + `wmt_drv` + `wmt_chrdev_wifi` + `wlan_drv_gen4m_6855` ported to Linux `7.4.0-rc6`. **Fully kernel-side**: ROM patch info resolved from `/vendor/firmware`, WMT/CONNSYS initialised by `wmt_drv` itself, WiFi powered on by the driver (`auto_power_on=1`) — no `wmt_loader`, no `wmt_launcher`, no custom bring-up script. Board NVRAM (real MAC + RF calibration) extracted from the stock `nvram` partition and loaded via `request_firmware` (`/vendor/firmware/WIFI_NVRAM.bin`), so the MAC is stable across boots. Modules auto-load through `modules-load.d`/`modprobe` dependencies; the network is managed by NetworkManager (which drives `wpa_supplicant` over D-Bus). Cold-boot verified: `wlan0` auto-associates, DHCP + DNS + HTTP/`apt` work. See `docs/WIFI_L1_PROGRESS.md` §6–§7 and `docs/SYSTEMD_DOCKER.md` |
| **Battery / Charger (MT6375 on `i2c@11b20000`)** | ✅ Working | In-tree driver (`kernel/patches/0025` → `drivers/power/supply/mt6375_beryl.c`, `CONFIG_BATTERY_MT6375_BERYL=y`): `/sys/class/power_supply/battery` exposes status/capacity/voltage/current/temp, and `charge_enable` gives switch-style charge stop/resume. Needs `kernel/patches/0002-i2c-mt65xx-mt6855-support.patch` so `i2c-mt65xx` probes (MT6855 has no mainline clock driver yet) |
| **Init / Service Manager** | ✅ Working | standard busybox initramfs (`mount` + `switch_root /sbin/init`) → systemd 257, udev, persistent journald, timesyncd, zram swap, PID-1 watchdog. See `docs/SYSTEMD_DOCKER.md` |
| **Network Management** | ✅ Working | NetworkManager 1.52 + wpa_supplicant (nl80211) + `iw`. Wi-Fi and USB profiles preconfigured; `nmcli` manages `wlan0`, `iw` provides full nl80211 diagnostics |
| **Docker** | ✅ Working | `docker.io` 26 (containerd/runc), overlay2 on the 108 GB BTRFS userdata (tested; not Docker's officially recommended backing), nftables + legacy iptables, bridge/veth/macvlan/vxlan kernel support. See `docs/SYSTEMD_DOCKER.md` |
| **Hardware RTC (MT6685 on SPMI)** | ✅ Working | minimal out-of-tree `drivers/mt6685_rtc` (SPMI SID 9 via the AP PMIF registers, same primitives as `wmt_drv`): read/set time, registered as `rtc0`; `beryl-hwclock.service` saves the clock on shutdown. Used by the kernel/`systemd-timesyncd` when NTP is unavailable |
| **Sensors (SCP sensor hub / IIO)** | ✅ Working | `beryl_scp_transport` + `beryl_sensorhub` attach to the LK-preloaded RV55 `scp.img` (secure SMC release + mbox3 direct IPI), enumerating 27 sensors and exposing standard IIO devices (`lsm6dsvq` accel/gyro, `qmc6308` mag + tilt-compensated compass, `sip1328_als` light, step counter) with triggered buffer & `iio-sensor-proxy` support |
| **USB Host / Type-C Hub** | 🚧 Partial | MUSB dual-role + MT6375 TCPC patches are in; gadget/`usb0` is stable, but the role switch reports `none` at boot and host mode needs a manual role switch. No reliable automatic ID/VBUS detection |
| **GPU (PowerVR BXM-8-256)** | ✅ Vulkan via vendor driver | DDK 25.1, libhybris and the beryl Vulkan ICD. Requires stock Android libraries. |

---

## Repository Layout

```text
.
├── AGENTS.md                                    # guide for coding agents / new developers
├── kernel/
│   ├── UPSTREAM_BASE.txt                        # Upstream Linux 7.4.0-rc6 base commit
│   ├── patches/
│   │   ├── 0001-mt6855-beryl-mainline-7.4.patch # framebuffer nomap, gated T-PHY quirk, UFS initcall workaround
│   │   ├── 0002-i2c-mt65xx-mt6855-support.patch # i2c compat + MT6855-gated 26 MHz fallback
│   │   ├── 0003–0013                            # pinctrl, LVTS/efuse, cpufreq, KPD, scpsys, I2C0 clocks
│   │   ├── 0014–0015                            # FocalTech FT3519 touchscreen driver + Kconfig
│   │   ├── 0016–0018                            # MT6375 TCPC + MUSB dual-role/default role
│   │   ├── 0019–0021                            # DT bindings: mt6983-i2c, mt6855 pinctrl/pmdomain
│   │   ├── 0022–0024                            # MT6855 MIPI-TX PHY, DSI LK handover, o17 panel/backlight
│   │   ├── 0025-power-supply-mt6375-beryl-battery.patch # built-in MT6375 battery/charger
│   │   ├── 0026–0039                            # KMS: mmsys/mutex/OVL/RDMA/DSI cold-init, DSC encoder, panel init
│   │   ├── 0040–0047                            # MT6375 locking/reporting, DSC and panel sequencing
│   │   ├── 0048                                 # Scope LK framebuffer and UFS workarounds
│   │   └── wip/                                 # DSC/PQ0/Goodix experiments (not applied)
│   ├── configs/
│   │   └── mt6855_beryl_defconfig               # Minimal savedefconfig (config source of truth)
│   └── dts/
│       ├── stock_mt6855_beryl_simplefb.dts      # Working base DTB (SimpleFB 4352 stride, UFS, USB, WDT, CONNSYS)
│       ├── live_mt6855_beryl.dts                # Reference copy of the live vendor DT
│       ├── fragments/                           # Verified DTS fragments (pinctrl/cpufreq/keys/thermal/scpsys/usb/touch/backlight-panel)
│       ├── fragments-base/                      # Source-merged into vendor_boot base (dsi0 clock stubs)
│       ├── fragments-kms/                       # Production KMS route 2 DSC fragments (build-kms.sh only)
│       ├── fragments-wip/                       # Abandoned DSI/Goodix experiments (not applied)
│       ├── mt6855.dtsi                          # Clean minimal SoC DTSI (WIP for upstreaming)
│       └── mt6855-xiaomi-beryl.dts              # Clean minimal board DTS (WIP for upstreaming)
├── drivers/
│   ├── beryl_pmif/                              # Shared AP PMIF SWINF2 arbiter (wmt_drv, mt6363_keys, mt6369_vtp, mt6685_rtc)
│   ├── mt6363_keys/                             # PMIC POWER / VOL-UP polling key driver
│   ├── mt6369_vtp/                              # MT6369 VTP 3.0 V regulator (touch supply)
│   ├── mt6685_rtc/                              # Minimal MT6685 hardware RTC (read/set time over SPMI PMIF)
│   ├── btif_drv/                                # AP <-> CONNSYS BTIF + APDMA transport
│   ├── mtk_wifi_shim/                           # Minimal no-op stubs for Android-only hooks
│   ├── wmt_drv/                                 # CONNSYS MTCMOS/SPMI/MT6685/MT6363/MT6369 + ROM patch loader
│   ├── wmt_chrdev_wifi/                         # CONNAC 1.x /dev/wmtWifi char device
│   ├── wlan_gen4m/                              # MediaTek Gen4m cfg80211 Wi-Fi driver (Linux 7.4)
│   └── compat_inc/                              # Linux 7.4 compatibility headers
├── rootfs/
│   ├── initramfs/
│   │   ├── init                                 # standard mount/switch_root init + USB rescue path
│   │   └── (built by scripts/build_initramfs.sh)
│   └── debian13/                                # Debian 13 (Trixie) ARM64 rootfs
│       ├── Dockerfile                           # systemd + NetworkManager + Docker base image
│       ├── build_debian.sh                      # builds prebuilt/userdata-debian.img
│       ├── etc/                                 # NM profiles, systemd units, modprobe.d, fstab
│       └── usr/local/                           # beryl-usb-gadget, beryl-resize, beryl-screen, reboot-fastboot
├── docker/Dockerfile.kbuild                     # ARM64 kernel & module build environment
├── scripts/
│   ├── prepare_kernel_tree.sh                   # upstream base + patches + DTS into the Docker volume
│   ├── build_kernel.sh                          # kernel Image -> boot-mainline.img (boot_a only)
│   ├── build_initramfs.sh                       # init_boot-linux.img (busybox initramfs)
│   ├── build_wifi_modules.sh                    # builds the 5 CONNAC/WMT modules (docker kbuild)
│   ├── build_rtc_module.sh                      # builds the MT6685 RTC module (docker kbuild)
│   ├── build_mt6363_keys.sh                     # builds the PMIC key module (docker kbuild)
│   ├── build_mt6369_vtp.sh                      # builds the VTP regulator module (docker kbuild)
│   ├── fetch_docker_cli.sh                      # arm64 docker CLI (trixie docker.io ships no CLI)
│   ├── mkbootimg.py                             # AOSP boot image packer (header v4)
│   ├── extract_mtk_wifi_nvram.py                # extracts board WIFI/BT NVRAM from the stock nvram partition
│   └── dtb/                                     # builds vendor_boot_a / dtbo_a (build-kms.sh for KMS, build-backlight.sh for fallback)
├── docs/STATUS.md                               # verified working / partial / blocked matrix
├── docs/PORTING_NOTES.md                        # Hardware addresses, LK notes, and bringup log
├── docs/SYSTEMD_DOCKER.md                       # systemd / NetworkManager / Docker / RTC notes
├── docs/ROADMAP.md                              # hardware/function matrix + priorities + clock estimate
├── docs/TECH_DEBT.md                            # hacks/tech-debt list + exit criteria (read before hacking)
└── prebuilt/                                    # Local prebuilt images & .ko modules (gitignored)
```

---

## Key Technical Notes

1. **Bootloader Warning (LK-patched unlock)**: Never flash stock `lk_a`, `lk_b`, `preloader*` or `vbmeta` if your device uses an LK-patched unlock. Only touch `boot_a`, `vendor_boot_a`, `dtbo_a`, `init_boot_a`, and `userdata` (the last one wipes data).
2. **Framebuffer (`0xfe0c0000`)**: LK allocates the live 60 Hz video-mode AMOLED framebuffer at `0xfe0c0000` with `MTK_FB_ALIGNMENT=32` (**`1088` px = `4352`-byte stride**) and marks it `map:1`. Marking it `nomap` inside `arm64_memblock_init()` avoids LK's `mblock` conflict check while allowing `simpledrm`'s `ioremap_wc()` to succeed.
3. **USB 2.0 Gadget (`phy-mtk-tphy.c`)**: MT6855 requires the phone-product `P2C_FORCE_VBUSVALID` + `FORCE_SUSPENDM` wake sequence in `u2_phy_instance_power_on()` and `CONFIG_MUSB_PIO_ONLY=y`.
4. **Onboard Wi-Fi (`MT6631` A-die)**:
   - Requires MT6855-specific D-die ↔ A-die SPI pinmux (`GPIO+0x470/0x480` + `IOCFG_RT 0x11EC0000`), direct SPMI PMIF writes to MT6363 (`VRFIO18`) / MT6369 (`VCN33_1`, `VCN33_2` @ 2.8V) / MT6685 clock unlock, `AP_RGU+0x200` bit 14 & `AP_RGU+0x208` bit 5 CPU reset release, direct `CONSYS_EMI_MAPPING` (`0x10001380`), and EMI ROM patch download (`mtk_wcn_soc_rom_patch_dwn`, `soc2_2_ram_*_1b_1_hdr.bin`) before releasing CONNSYS MCU reset.
   - ROM patch (`soc2_2_ram_*_1b_1_hdr.bin`) and RAM code (`WIFI_RAM_CODE_soc2_2_1b_1.bin`) come from stock `/vendor/firmware/`; the board NVRAM (`WIFI_NVRAM.bin`, extracted from the stock `nvram` partition) provides the real MAC and RF calibration.
   - Wi-Fi needs no Android loader. WMT is initialised in-kernel (`wmt_detect_kernel_init`), the driver powers the chip on itself, and only the generic `modules-load.d` / `modprobe.d` / `wpa_supplicant.conf` files are involved.

---

## Build (Docker)

```bash
scripts/prepare_kernel_tree.sh   # once per volume: base + patches + DTS
scripts/build_kernel.sh          # Image + DTB -> prebuilt/, packs boot-mainline.img
scripts/build_initramfs.sh       # busybox initramfs -> prebuilt/init_boot-linux.img
scripts/build_beryl_pmif.sh      # shared AP PMIF arbiter -> prebuilt/modules
scripts/build_wifi_modules.sh    # CONNAC/WMT stack -> prebuilt/modules
scripts/build_rtc_module.sh      # MT6685 RTC -> prebuilt/modules
scripts/build_mt6363_keys.sh     # PMIC keys -> prebuilt/modules
scripts/build_mt6369_vtp.sh      # VTP regulator -> prebuilt/modules
scripts/build_mt6369_sdcard.sh   # microSD regulators
scripts/build_scp_transport.sh   # SCP mbox/IPI transport -> prebuilt/modules
scripts/build_sensorhub.sh       # SCP sensorhub IIO -> prebuilt/modules
scripts/build_pvrsrvkm.sh       # optional, requires the PowerVR DDK source
scripts/build_buffyboard.sh
scripts/build_sensors_tool.sh
scripts/check_rootfs_modules.sh  # optional offline packaging and dependency checks
scripts/fetch_docker_cli.sh      # arm64 docker CLI (trixie docker.io ships no CLI)
rootfs/debian13/build_debian.sh  # systemd rootfs -> prebuilt/userdata-debian.img
```

[`install_modules.sh`](rootfs/debian13/install_modules.sh) lists the 12 required
modules and includes PowerVR when present. It checks module names, the kernel
release in the build volume and consistent vermagic. Rebuild modules after
kernel changes even when the release string stays the same. Only the deployed
Wi-Fi filename `wlan_drv_gen4m_6855.ko` goes into the image.

The default `GPU=auto` includes available PowerVR assets. For a console
image without the PowerVR driver, Android library mounts or libhybris, use
`GPU=0 FS=btrfs rootfs/debian13/build_debian.sh`. Both profiles retain
Wi-Fi firmware. [GPU clients](docs/DENIAL_GPU.md) request their own read-only
mounts. As root, use `beryl-gpu-run beryl-vulkan-info` for a device probe.

The manual [display recovery tool](tools/diagnostics/beryl-display-reset)
writes hardware registers directly. Set `INCLUDE_DIAGNOSTICS=1` when running
`build_debian.sh` to install it at `/usr/local/sbin/beryl-display-reset`.
The default image omits it. SCP probe and release modules remain manual-only.

The kernel tree is kept in the `mt6855-linux-src` Docker volume, so rebuilds are
incremental. `kernel/configs/mt6855_beryl_defconfig` is a curated savedefconfig
and the source of truth; it is not auto-regenerated because
`make savedefconfig` drops `CONFIG_INET/UNIX/IPV6` and the thermal stack.
`build_kernel.sh` produces the `boot_a` kernel
Image only; the runtime DTB lives in `vendor_boot_a`/`dtbo_a`.  The current
KMS route 2 DSC display setup uses the mmsys fragment
(`kernel/dts/fragments-kms/dts.fragment`) source-merged into the base plus the
`panel-full-init` dtbo fragment:

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-kms.sh     # -> scripts/dtb/out/kms/
```

For the fallback LK-handover/backlight setup use the dsi0 clock stubs from
`kernel/dts/fragments-base/backlight/` and the DCS panel fragment:

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-backlight.sh
```

`scripts/dtb/build-flashables.sh` is still the plain path for non-display DT
changes.  See `scripts/dtb/README.md` for the path A/B details and the stock
`dtbo_a` prerequisite.  The kernel side is patches `0022`–`0039`, `0041`–`0043`, `0045`–`0046`
(PHY / DSI handover / panel / KMS DSC) plus the display options in
`kernel/configs/mt6855_beryl_defconfig`.

---

## Quick Flash (Fastboot)

```bash
# Kernel
fastboot flash boot_a prebuilt/boot-mainline.img
fastboot flash init_boot_a prebuilt/init_boot-linux.img
# Runtime DTB (only when DT/fragments changed)
fastboot flash vendor_boot_a scripts/dtb/out/vendor_boot-mainline-merged.img
fastboot flash dtbo_a scripts/dtb/out/dtbo_a-beryl.img
# Rootfs (wipes userdata; bake the Wi-Fi profile first)
fastboot flash userdata prebuilt/userdata-debian.img
fastboot reboot
```

**Never flash** `lk_a`, `lk_b`, `preloader*` or `vbmeta`. Keep stock
`dtbo_a`/`vendor_boot_a` backups for recovery; see `scripts/dtb/README.md`.

After boot, connect via USB Ethernet (`172.16.42.1`) or your Wi-Fi LAN IP:
```bash
ssh root@172.16.42.1
```

## Using the systemd image

```bash
systemctl status                     # PID 1 online, watchdog kicked
nmcli device status                  # wlan0 / usb0
nmcli device wifi list
nmcli device wifi connect "<SSID>" password "<PSK>"
iw dev wlan0 link                    # nl80211 diagnostics
docker info
docker run --rm -p 8080:80 nginx     # bridge + NAT smoke test
zramctl; free -h                     # zram0 swap (min(ram/2, 4G), zstd)
busybox hwclock -u -r                # MT6685 hardware RTC
beryl-screen orbital [portrait|landscape]  # start Orbital on the KMS framebuffer
beryl-screen off                     # software screen off (AMOLED black pixels)
reboot-fastboot                      # reboot to fastboot (TOPRGU boot-mode)
```

The Wi-Fi profile baked into the image is taken from the gitignored
`rootfs/debian13/etc/NetworkManager/system-connections/beryl-wifi.nmconnection`
(see the `.example` next to it). Without it the phone still boots and is
reachable over USB; connect once with `nmcli` as above.

The USB CDC-ECM gadget is created by `beryl-usb-gadget.service` before
NetworkManager starts, so `usb0` is a normal NM-managed interface
(`/etc/udev/rules.d/99-beryl-usb0.rules` keeps NM from ignoring gadget netdevs).

## Touch debugging

The repository and image intentionally ship no GUI test panel.  Recommended
on-device tools instead:

- `evtest` (Debian package `evtest`) — raw MT-B slots, coordinates and
  pressure; the touchscreen is the `FocalTech FT3519 Touchscreen` device.
- `libinput-tools` — `libinput debug-events` for the same events after
  libinput processing.
- For a 1:1 pixel check, a small Qt 6 app on the same `linuxfb` +
  `evdevtouch` stack as Orbital (scale 1.0) works well; that is a local
  debugging aid and is not part of this repository or the image.

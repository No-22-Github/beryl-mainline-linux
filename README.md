# beryl-mainline-linux

Mainline Linux (`7.4.0-rc6`) + **Debian 13 (Trixie) ARM64** port for **Xiaomi Redmi Note 14 5G** (codename `beryl`, model `24094RAD4C`, MediaTek **MT6855** / Dimensity 7025-Ultra + **MT6631** CONNAC 1.x Wi-Fi).

Runs pure native ARM64 Linux directly on bare metal with **zero Android userspace**, full 108 GB UFS storage, 1080×2400 AMOLED console, USB CDC-ECM Ethernet, and **working onboard Wi-Fi (`wlan0`)** — using only **22 lines of diff** on top of upstream Linux `7.4.0-rc6` plus ported out-of-tree CONNAC 1.x Wi-Fi modules.

---

## Hardware Support Matrix

| Subsystem | Status | Notes |
| --- | --- | --- |
| **CPU (MT6855, 2×A78 + 6×A55)** | ✅ Working | All 8 cores online, PSCI SMP, ARMv8 Arch Timer |
| **RAM (8 GB LPDDR4X)** | ✅ Working | 7.3 GiB usable (~140 MiB used at boot with Debian 13) |
| **Display (1080×2400 AMOLED, 60 Hz)** | ✅ Working | Native `simpledrm` + `fbcon` (135×150 console, stride `4352` bytes / `1088` px, `memblock_mark_nomap(0xfe0c0000, 0x01f30000)`) |
| **UFS Storage (Samsung 128 GB)** | ✅ Working | `ufs-mediatek` + `sd`, full 108 GB ext4 `userdata` (`/dev/sdc73`) |
| **USB 2.0 Gadget (`musb-hdrc` + `phy-mtk-tphy`)** | ✅ Working | CDC-ECM USB Ethernet (`172.16.42.1/24`), OpenSSH over USB |
| **Hardware Watchdog (`mtk-wdt`)** | ✅ Working | Auto-kicked (`WATCHDOG_HANDLE_BOOT_ENABLED=y`), stable uptime |
| **Onboard Wi-Fi (MT6631 CONNAC 1.x)** | ✅ Working | `btif_drv` + `mtk_wifi_shim` + `wmt_drv` + `wmt_chrdev_wifi` + `wlan_drv_gen4m_6855` ported to Linux `7.4.0-rc6`. **Fully kernel-side**: ROM patch info resolved from `/vendor/firmware`, WMT/CONNSYS initialised by `wmt_drv` itself, WiFi powered on by the driver (`auto_power_on=1`) — no `wmt_loader`, no `wmt_launcher`, no custom bring-up script. Board NVRAM (real MAC + RF calibration) extracted from the stock `nvram` partition and loaded via `request_firmware` (`/vendor/firmware/WIFI_NVRAM.bin`), so the MAC is stable across boots. Modules auto-load through `modules-load.d`/`modprobe` dependencies; networking handled by stock `wpa_supplicant` + `dhcpcd`. Cold-boot verified: `wlan0` auto-associates, DHCP + DNS + HTTP/`apt` work. See `docs/WIFI_L1_PROGRESS.md` §6–§7 |
| **Battery / Charger (MT6375 on `i2c@11b20000`)** | ✅ Working | `drivers/mt6375_batt` ported driver: `/sys/class/power_supply/battery` exposes status/capacity/voltage/current/temp, and `charge_enable` gives switch-style charge stop/resume. Needs `kernel/patches/0002-i2c-mt65xx-mt6855-support.patch` so `i2c-mt65xx` probes (MT6855 has no mainline clock driver yet) |
| **Hardware RTC (MT6685 on SPMI)** | 🚧 Planned | Currently synced via `ntpdate` (`ntp.aliyun.com`) on Wi-Fi connect |
| **USB Host / Type-C Hub** | 🚧 Planned | Hardware supports USB 2.0 OTG; needs dual-role / TCPC (`mt6375`) |
| **GPU (PowerVR IMG BXM-8-256, `35.3.408.101`)** | 🚧 Planned | Upstream `drivers/gpu/drm/imagination` (`powervr`) + MFG power domain / clocks |

---

## Repository Layout

```text
.
├── kernel/
│   ├── UPSTREAM_BASE.txt                        # Upstream Linux 7.4.0-rc6 base commit
│   ├── patches/
│   │   ├── 0001-mt6855-beryl-mainline-7.4.patch # 22-line upstream kernel patch
│   │   └── 0002-i2c-mt65xx-mt6855-support.patch # i2c@11b20000 probe (mt6983 match + 26MHz clock fallback)
│   ├── configs/
│   │   └── mt6855_beryl_defconfig               # Working kernel .config
│   └── dts/
│       ├── stock_mt6855_beryl_simplefb.dts      # Working DTB (SimpleFB 4352 stride, UFS, USB, WDT, CONNSYS)
│       ├── mt6855.dtsi                          # Clean minimal SoC DTSI (WIP for upstreaming)
│       └── mt6855-xiaomi-beryl.dts              # Clean minimal board DTS (WIP for upstreaming)
├── drivers/
│   ├── mt6375_batt/                             # Out-of-tree MT6375 battery/charger driver (power_supply + charge switch)
│   ├── btif_drv/                                # AP <-> CONNSYS BTIF + APDMA transport
│   ├── mtk_wifi_shim/                           # Minimal no-op stubs for Android-only hooks
│   ├── wmt_drv/                                 # CONNSYS MTCMOS/SPMI/MT6685/MT6363/MT6369 + ROM patch loader
│   ├── wmt_chrdev_wifi/                         # CONNAC 1.x /dev/wmtWifi char device
│   ├── wlan_gen4m/                              # MediaTek Gen4m cfg80211 Wi-Fi driver (Linux 7.4)
│   └── compat_inc/                              # Linux 7.4 compatibility headers
├── rootfs/
│   ├── initramfs/build_init_only.sh             # BusyBox init_boot-linux.img builder
│   └── debian13/                                # Debian 13 (Trixie) ARM64 rootfs
│       ├── debian-init                          # PID 1: usb0/sshd/udhcpd, modules-load.d, WiFi daemons
│       └── etc/                                 # modprobe.d / modules-load.d / wpa_supplicant configs
├── docker/Dockerfile.kbuild                     # ARM64 kernel & module build environment
├── scripts/
│   ├── pack_mainline_images.py                  # boot_a / vendor_boot_a image packer
│   ├── build_wifi_modules.sh                    # builds the 5 CONNAC/WMT modules (docker kbuild)
│   └── extract_mtk_wifi_nvram.py                # extracts board WIFI/BT NVRAM from the stock nvram partition
├── docs/PORTING_NOTES.md                        # Hardware addresses, LK notes, and bringup log
└── prebuilt/                                    # Local prebuilt images & .ko modules (gitignored)
```

---

## Key Technical Notes

1. **Bootloader Warning (LK-patched unlock)**: Never flash stock `lk_a`, `lk_b`, or `preloader_raw_a/b` if your device uses an LK-patched unlock. Only touch `boot_a`, `vendor_boot_a`, `init_boot_a`, and `userdata`.
2. **Framebuffer (`0xfe0c0000`)**: LK allocates the live 60 Hz video-mode AMOLED framebuffer at `0xfe0c0000` with `MTK_FB_ALIGNMENT=32` (**`1088` px = `4352`-byte stride**) and marks it `map:1`. Marking it `nomap` inside `arm64_memblock_init()` avoids LK's `mblock` conflict check while allowing `simpledrm`'s `ioremap_wc()` to succeed.
3. **USB 2.0 Gadget (`phy-mtk-tphy.c`)**: MT6855 requires the phone-product `P2C_FORCE_VBUSVALID` + `FORCE_SUSPENDM` wake sequence in `u2_phy_instance_power_on()` and `CONFIG_MUSB_PIO_ONLY=y`.
4. **Onboard Wi-Fi (`MT6631` A-die)**:
   - Requires MT6855-specific D-die ↔ A-die SPI pinmux (`GPIO+0x470/0x480` + `IOCFG_RT 0x11EC0000`), direct SPMI PMIF writes to MT6363 (`VRFIO18`) / MT6369 (`VCN33_1`, `VCN33_2` @ 2.8V) / MT6685 clock unlock, `AP_RGU+0x200` bit 14 & `AP_RGU+0x208` bit 5 CPU reset release, direct `CONSYS_EMI_MAPPING` (`0x10001380`), and EMI ROM patch download (`mtk_wcn_soc_rom_patch_dwn`, `soc2_2_ram_*_1b_1_hdr.bin`) before releasing CONNSYS MCU reset.
   - ROM patch (`soc2_2_ram_*_1b_1_hdr.bin`) and RAM code (`WIFI_RAM_CODE_soc2_2_1b_1.bin`) come from stock `/vendor/firmware/`; the board NVRAM (`WIFI_NVRAM.bin`, extracted from the stock `nvram` partition) provides the real MAC and RF calibration.
   - No Android userspace at runtime: WMT is initialised in-kernel (`wmt_detect_kernel_init`), the driver powers the chip on itself, and only the generic `modules-load.d` / `modprobe.d` / `wpa_supplicant.conf` files are involved.

---

## Quick Flash (Fastboot)

```bash
fastboot --disable-verity --disable-verification flash vbmeta_a vbmeta.img
fastboot flash init_boot_a prebuilt/init_boot-linux.img
fastboot flash boot_a prebuilt/boot-mainline.img
fastboot flash vendor_boot_a prebuilt/vendor_boot-mainline.img
fastboot flash userdata userdata-debian.img
fastboot reboot
```

After boot, connect via USB Ethernet (`172.16.42.1`) or your Wi-Fi LAN IP:
```bash
ssh root@172.16.42.1
```

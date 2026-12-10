# Mainline Linux Porting Plan — Xiaomi Redmi Note 14 5G (`beryl`, MediaTek MT6855)

## 1. Hardware & Source Artifacts

- **Device**: Xiaomi Redmi Note 14 5G (`beryl`, MediaTek MT6855 / Dimensity 7025-Ultra)
- **Stock DTB extracted from**: `vendor_boot/dtb` (Android `DT_TABLE_MAGIC` `0xd7b7ab1e`, 64-byte header + single 266,331-byte FDT at offset `0x40`)
  - Decompiled DTS: `dtb_extracted/stock_mt6855_beryl.dts` (9,640 lines)
- **Downstream Kernel Reference**: `beryl-u-oss/` (`MiCode/Xiaomi_Kernel_OpenSource`, branch `beryl-u-oss`, shallow clone)
  - Base SoC DTS: `beryl-u-oss/arch/arm64/boot/dts/mediatek/mt6855.dts`
  - Board DTBO: `beryl-u-oss/arch/arm64/boot/dts/mediatek/beryl.dts`
  - Clock drivers: `beryl-u-oss/drivers/clk/mediatek/clk-mt6855*.c` & `include/dt-bindings/clock/mt6855-clk.h`
  - Pinctrl driver: `beryl-u-oss/drivers/pinctrl/mediatek/pinctrl-mt6855.c` & `pinctrl-mtk-mt6855.h`
  - Power domains: `beryl-u-oss/drivers/soc/mediatek/mtk-scpsys-mt6855.c` & `include/dt-bindings/power/mt6855-power.h`
- **Draft Mainline DTS**:
  - `dts/mt6855.dtsi`
  - `dts/mt6855-xiaomi-beryl.dts`

---

## 2. Verified MT6855 Register & Hardware Map (from Real Device DTB)

### 2.1 CPU Topology & Boot
- **Architecture**: ARMv8.2-A DynamIQ single-DSU layout (**MPIDR Aff1 = 0..7, Aff0 = 0**)
  - `cluster0` (6x Cortex-A55): `reg = <0x000>`, `<0x100>`, `<0x200>`, `<0x300>`, `<0x400>`, `<0x500>` — 2.0 GHz (`0x77359400`), `capacity-dmips-mhz = 407`
  - `cluster1` (2x Cortex-A78): `reg = <0x600>`, `<0x700>` — 2.2 GHz (`0x83215600`), `capacity-dmips-mhz = 1024`
  - *Critical note*: Using `0x0..0x5` + `0x100..0x101` will fail to bring up secondary cores; MT6855 puts the core index in Aff1 (`0x000`–`0x700`).
- **PSCI**: `arm,psci-1.0`, `method = "smc"`

### 2.2 Interrupt Controller & Timers
| Block | Compatible (Stock → Mainline) | Base Address | Size | Interrupts |
|---|---|---|---|---|
| **GICv3 Distributor** | `arm,gic-v3` | `0x0c000000` | `0x40000` | Maintenance: PPI 9 (`LEVEL_HIGH`) |
| **GICv3 Redistributor** | `arm,gic-v3` | `0x0c040000` | `0x200000` | *(1 redistributor region)* |
| **ARMv8 Arch Timer** | `arm,armv8-timer` | — | — | PPI 13, 14, 11, 10 (`LEVEL_HIGH`), **13 MHz** |
| **MediaTek Systimer** | `mediatek,mt6855-timer`, `mediatek,mt6765-timer` | `0x1c011000` | `0x1000` | SPI 249 (`LEVEL_HIGH`), `clk13m` |

> **Important GICv3 Binding Difference**: Downstream MediaTek uses `#interrupt-cells = <4>` (trailing `0` for PPI affinity). Mainline Linux `arm,gic-v3` uses `#interrupt-cells = <3>`, so all interrupt specifiers in `mt6855.dtsi` drop the trailing `0`.

### 2.3 Memory Map, Ramoops & Display / SimpleFB
- **DRAM Base**: `0x40000000` (LK patches actual RAM size in `/memory` at boot).
- **Ramoops / pstore**: `0x48090000`, size `0x000e0000` (896 KiB) — configured in `mt6855-xiaomi-beryl.dts` for headless early-boot log capture across warm reboots.
- **SimpleFB / Framebuffer (Verified Live)**:
  - Read directly from `/sys/firmware/devicetree/base/chosen/atag,videolfb` on the booted device:
    - **`fb_base = 0xfe0c0000`**, **`fb_size = 0x01df0000`**
    - Panel: **1080×2400 FHD+ AMOLED** (`dsi_panel_o17_38_0c_0a_fhdp_vdo_lcm_drv`, 60/90/120 Hz, 32bpp, stride `4320`, format `a8r8g8b8`)
  - Enabled in `dts/mt6855-xiaomi-beryl.dts` as `framebuffer@fe0c0000` (`simple-framebuffer`) with a matching `no-map` `reserved-memory` node `framebuffer@fe0c0000`.
  - Display hardware blocks (for future DRM bring-up): `dispsys_config` `0x14000000`, `disp_ovl0` `0x14002000` (SPI 304), `dsi0` `0x14017000` (SPI 325), `mipi_tx_config0` `0x11e50000`.

### 2.4 Serial / UART (`8250_mtk`)
| Block | Compatible | Base Address | Size | Interrupt | Clocks (Stock) |
|---|---|---|---|---|---|
| **UART0** | `mediatek,mt6577-uart` | `0x11001000` | `0x1000` | SPI 397 (`LEVEL_HIGH`) | `clk26m` (`baud`), `pericfg_ao CLK_PERAOP_UART0` (`bus`) |
| **UART1** | `mediatek,mt6577-uart` | `0x11002000` | `0x1000` | SPI 398 (`LEVEL_HIGH`) | `clk26m` (`baud`), `pericfg_ao CLK_PERAOP_UART1` (`bus`) |

### 2.5 Storage (UFS) & USB (MUSB + T-PHY v2)
| Block | Compatible (Stock) | Base Address | Size | Interrupt | Notes |
|---|---|---|---|---|---|
| **UFSHCI** | `mediatek,mt8183-ufshci` | `0x112b0000` | `0x2300` | SPI 393 (`LEVEL_HIGH`) | Clocks: `topckgen` (`aes_ufsfde_ck`, `ufs_ck`); PD: `UFS0_SHUTDOWN`; `vcc`: `mt6363_vemc` |
| **USB 2.0 (MUSB)** | `mediatek,mt6855-usb20` | `0x11210000` (MAC), `0x11e40000` (PHY) | `0x10000` each | SPI 384 (`LEVEL_HIGH`) | **MT6855 uses MUSB (not MTU3/xHCI)**! Mainline driver: `drivers/usb/musb/mediatek.c` (`mediatek,mtk-musb`) |
| **USB 2.0 T-PHY** | `mediatek,generic-tphy-v2` | `0x11e40000` (`u2port0`) | `0x700` | — | Ref clock: `clk26m`; mainline driver: `phy-mtk-tphy.c` |

### 2.6 Clocks, Pinctrl, Watchdog, Power Domains & PMIC
- **Fixed Oscillators**: `clk32k` (32 kHz), `clk13m` (13 MHz), `clk26m` (26 MHz), `ulposc` (260 MHz)
- **Core Clock Controllers**:
  - `topckgen`: `0x10000000` (`0x1000`) — `mediatek,mt6855-topckgen`
  - `infracfg_ao`: `0x10001000` (`0x1000`) — `mediatek,mt6855-infracfg_ao` (+ `infracfg_rst`)
  - `apmixedsys`: `0x1000c000` (`0x1000`) — `mediatek,mt6855-apmixedsys`
  - `pericfg_ao`: `0x11036000` (`0x1000`) — `mediatek,mt6855-pericfg_ao`
  - `vlpcfg_bus`: `0x1c00c000` (`0x1000`) — `mediatek,mt6855-vlpcfg_bus`
  - `vlp_cksys`: `0x1c013000` (`0x1000`) — `mediatek,mt6855-vlp_cksys`
  - `imp_iic_wrap0..3`: `0x11281000`, `0x11ed5000`, `0x11db5000`, `0x11b21000`
  - Multimedia/ISP/Display clocks: `afe` `0x11050000`, `mfg_pll_ctrl` `0x13fa0000`, `dispsys` `0x14000000`, `imgsys1` `0x15020000`, `imgsys2` `0x15820000`, `vdec` `0x1602f000`, `venc` `0x17000000`, `camsys_main` `0x1a000000`, `ipesys` `0x1b000000`, `mminfra` `0x1e800000`, `mdpsys` `0x1f000000`, `mdpsys1` `0x1f800000`
- **Pinctrl (`mediatek,mt6855-pinctrl`, 206 GPIOs = `0xce`)**:
  - 9 bases: `gpio` `0x10005000`, `iocfg_lb` `0x11b00000`, `iocfg_lm` `0x11b10000`, `iocfg_rb` `0x11c40000`, `iocfg_bl` `0x11d10000`, `iocfg_bm` `0x11d30000`, `iocfg_lt` `0x11e30000`, `iocfg_rm` `0x11eb0000`, `iocfg_rt` `0x11ec0000`
  - **EINT (`mediatek,mt6983-eint`, 226 pins = `0xe2`)**: `eint-w` `0x11e60000`, `eint-e` `0x11ce0000`, `eint-s` `0x11de0000`, `eint-c` `0x1c01e000`, SPI 239 (`LEVEL_HIGH`)
- **Power Domains (`scpsys`)**: `0x1c001000` (`0x1000`), `mediatek,mt6855-scpsys`
- **Watchdog / TOPRGU**: `0x1c007000` (`0x100`), `mediatek,mt6855-wdt` / `mediatek,mt6589-wdt` (reboot-mode at offset `0x24`, mask `0x0f`); legacy `toprgu@10007000` also mapped
- **PMIC / SPMI**: `spmi@1c804000` (`pmif` `0x1c804000` + `spmimst` `0x1c801000`), main PMIC `mediatek,mt6363` at `pmic@4` + sub-PMIC `mt6369`

---

## 3. Next Steps to Compile & Boot Mainline `Image.lz4`

### Phase 1: First Mainline Boot (`ramoops` + `SimpleFB` + `initramfs`)
1. **Cross-compilation toolchain on macOS (or Linux container/OrbStack/Docker)**:
   - macOS does not have `aarch64-linux-gnu-gcc` installed yet; the cleanest path on Apple Silicon macOS is either:
     - **Linux container** (Docker / OrbStack / Lima with `aarch64-linux-gnu-gcc` or `clang` + `lld` + `llvm`), which avoids macOS case-insensitive APFS collisions (`xt_MARK.h` vs `xt_mark.h`) and host-header issues (`elf.h` for `objtool`/scripts), **or**
     - A case-sensitive APFS disk image + `brew install llvm lld` (`LLVM=1 ARCH=arm64`).
2. **Shallow-clone mainline Linux** (e.g., `v6.12` LTS or latest `torvalds/linux`):
   ```bash
   git clone --depth 1 --branch v6.12 https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git
   ```
3. **Add `mt6855.dtsi` and `mt6855-xiaomi-beryl.dts`** into `arch/arm64/boot/dts/mediatek/` and add `dtb-$(CONFIG_ARCH_MEDIATEK) += mt6855-xiaomi-beryl.dtb` to `Makefile`.
4. **Read live `fb_base` from the phone** (when phone is free):
   - Dump `/sys/firmware/devicetree/base/chosen/atag,videolfb` (or `dmesg | grep -i videolfb`) and fill in `framebuffer0` in `mt6855-xiaomi-beryl.dts`.
5. **Configure & build `Image.lz4` + DTB**:
   - Start from `defconfig` and enable:
     - `CONFIG_ARCH_MEDIATEK=y`
     - `CONFIG_SERIAL_8250_MT6577=y`, `CONFIG_SERIAL_8250_CONSOLE=y`, `CONFIG_SERIAL_EARLYCON=y`
     - `CONFIG_PSTORE=y`, `CONFIG_PSTORE_RAM=y`, `CONFIG_PSTORE_CONSOLE=y`, `CONFIG_PSTORE_PMSG=y`
     - `CONFIG_FB_SIMPLE=y` or `CONFIG_DRM_SIMPLEDRM=y` + `CONFIG_FRAMEBUFFER_CONSOLE=y`
     - `CONFIG_MEDIATEK_TIMER=y`
   - Build:
     ```bash
     make ARCH=arm64 LLVM=1 -j$(nproc) Image dtbs
     lz4 -l -12 --favor-decSpeed arch/arm64/boot/Image Image.lz4
     ```
6. **Package & test-boot** (non-destructively via `fastboot boot` or `vendor_boot` DTB):
   - Note: Android boot header v4 on `beryl` stores the kernel in `boot` (`Image.lz4` or raw `Image`) and the DTB in `vendor_boot` (wrapped in Android `DT_TABLE_MAGIC` `mkdtimg` format!).
   - Verify boot output via **SimpleFB** on screen and/or **ramoops** (`0x48090000`) after rebooting back to stock/recovery.

### Phase 2: Interactive Shell Over USB Gadget (`MUSB` + `T-PHY v2`)
1. Enable `CONFIG_USB_MUSB_HDRC=y`, `CONFIG_USB_MUSB_MEDIATEK=y`, `CONFIG_PHY_MTK_TPHY=y`, `CONFIG_USB_CONFIGFS_RNDIS=y` / `CONFIG_USB_CONFIGFS_ECM=y` / `CONFIG_USB_CONFIGFS_ACM=y`.
2. Port minimal clock driver (`clk-mt6855-peri.c` + `clk-mt6855.c` from `beryl-u-oss`) or verify USB boots with `clk_ignore_unused` and `u2phy0` + `usb0` enabled.
3. Bring up USB Ethernet (`usb0` / `rndis0`) + SSH/serial shell in initramfs.

### Phase 3: Core SoC Drivers
1. **Clocks**: Port `clk-mt6855.c`, `clk-mt6855-peri.c`, `clk-mt6855-bus.c` to mainline `clk-mtk` API (`mtk_clk_simple_probe`).
2. **Pinctrl**: Port `pinctrl-mt6855.c` + `pinctrl-mtk-mt6855.h` (uses `pinctrl-paris`, which is already in mainline!).
3. **Power Domains & PMIC**: Port `mtk-scpsys-mt6855.c` to mainline `mtk-pm-domains.c`, plus `mt6855-spmi` / `mt6363` PMIC support.
4. **UFS Storage**: Enable `ufs-mediatek` (`ufshci@112b0000`) once clocks, power domains, and `mt6363_vemc` regulator are up.

---

## 4. Wi-Fi (MT6631 A-die / CONNAC 1.x) Mainline Forward-Porting Assessment

### 4.1 Hardware & Actual Stock Module Stack (Verified via `vendor_dlkm` `modinfo`)
- **Hardware**: Integrated **Connsys MT6631 A-die** (`soc2_2_ram_*_1b_1_hdr.bin`, `WIFI_RAM_CODE_soc2_2_1b_1.bin`).
- **Critical Architectural Finding**: Unlike newer MT6877/MT6895/MT6991 SoCs that use `conninfra.ko` (CONNAC 2.x/3.x), **MT6855 + MT6631 uses CONNAC 1.x (`wmt_drv` + `wmt_chrdev_wifi` + `wlan_drv_gen4m`)**:
  1. `connadp.ko` → depends on: `mtk_low_battery_throttling`
  2. `connfem.ko` → RF Front-End Module config (0 dependencies)
  3. `wmt_drv.ko` → Wireless Management Task (powers on Connsys, downloads `soc2_2_ram` firmware); depends on: `connadp`, **`btif_drv`** (real hardware serial/DMA bus to Connsys), `aee_aed`, `mtk_disp_notify`, `ccci_md_all`
  4. `wmt_chrdev_wifi.ko` → `/dev/wmtWifi` chardev; depends on: `wmt_drv`
  5. `wlan_drv_gen4m_6855.ko` → MediaTek Gen4m `cfg80211` Wi-Fi driver; depends on: **`cfg80211`** (mainline), `wmt_drv`, `wmt_chrdev_wifi`, `connadp`, plus optional MTK platform glue (`aee_aed`, `mddp`, `ccci_md_all`, `mtk_disp_notify`, `pmic_lbat_service`, `mtk-dvfsrc`)

### 4.2 Upstream & Out-of-Tree Source Availability
- **Mainline `mt76`**: Does **not** support integrated CONNAC 1.x (`soc2_2` / MT6631 over internal EMI + BTIF + WMT).
- **Android 16 (Linux 6.12) Forward-Ported Sources**:
  - `MotorolaMobilityLLC/vendor-mediatek-kernel_modules-connectivity-wlan-core-gen4m` (branch `android-16-release-w1vo36.88-36-7`) already contains Gen4m updated for **Linux 6.12 `cfg80211` APIs**.
  - `MotorolaMobilityLLC/vendor-mediatek-kernel_modules-connectivity-conninfra` (branch `android-16-release-w1vo36.88-36-7`) only contains CONNAC 2.x/3.x platforms (`mt6858`, `mt6877`, `mt6885`, `mt6893`, `mt6895`, `mt6991`, `mt6993`) — **not** MT6855 (`wmt_drv` is required instead).

### 4.3 Concrete Blockers & Forward-Porting Plan to Mainline
1. **Prerequisite SoC Drivers on Mainline** (hard blockers):
   - MT6855 clocks (`topckgen`, `infracfg_ao`, `apmixedsys`)
   - MT6855 power domains (`scpsys` Connsys power domain)
   - MT6855 pinctrl + SPMI/MT6363 PMIC regulators (VCN18/VCN33)
   - Reserved EMI shared memory (`consys_emi` in `reserved-memory`)
   - `btif_drv` (MTK BTIF hardware interface to Connsys MCU)
2. **Stubbable MTK Android Glue** (easy — ~100-line shim module or `#ifdef` strip):
   - `aee_aed` (crash dump), `mtk_disp_notify` (screen on/off power save), `ccci_md_all` (modem coex), `mddp` (modem direct data path), `pmic_lbat_service` / `mtk_low_battery_throttling` (battery throttle), `mtk-dvfsrc` (DRAMopp voting).
3. **Kernel API Delta (Linux 6.12 → Mainline 6.14+)**:
   - Minor `cfg80211_ops` / `net_device` / `timer_list` (`from_timer` → `timer_container_of`) / `strlcpy` cleanups in `wlan-core-gen4m` and `wmt_drv`.
4. **Verdict**: Forward-porting MT6631 Wi-Fi to mainline is **feasible as an out-of-tree DKMS/module stack** once Phase 3 SoC drivers (clocks, scpsys, pinctrl, MT6363 PMIC) are up. Until then, USB CDC-ECM networking provides reliable host connectivity on mainline, while the GKI 6.12 build already has working native MT6631 Wi-Fi.

### 4.4 现况（2026-12-10）：已移植成功，冷启动全自动连网

上面的评估已被实践完成。最终形态是**纯内核 + 标准系统配置**，运行时没有任何
Android 用户态或自定义 bring-up 脚本：

- `btif_drv` + `mtk_wifi_shim` + `wmt_drv` + `wmt_chrdev_wifi` + `wlan_drv_gen4m_6855`
  在 mainline `7.4.0-rc6` 构建/加载，`depmod` 用符号依赖自动排出加载顺序，由
  `/etc/modules-load.d/beryl-wifi.conf` 一行触发 `modprobe`。
- ROM patch 信息由内核解析（`wmt_ctrl_rom_patch_info_local`）；WMT/CONNSYS 由
  `wmt_drv` 在 `module_init` 里自举（`wmt_detect_kernel_init`），不再需要
  `/vendor/bin/wmt_loader`。
- WiFi 由驱动自己上电（`auto_power_on=1`），不需要写 `/dev/wmtWifi`。
- 板级 NVRAM（真实 MAC + RF 校准）从 stock `nvram` 分区提取为
  `/vendor/firmware/WIFI_NVRAM.bin`，由 `request_firmware` 加载 —— MAC 固定。
- 连网交给系统的 `wpa_supplicant`（配置文件里带 SSID/PSK）+ `dhcpcd`。

细节与复现步骤见 `docs/WIFI_L1_PROGRESS.md` §6（根因）和 §7（系统化）。

一条仍然成立的前提：`/vendor/firmware/WIFI_RAM_CODE_soc2_2__1.bin` 必须指向 1b 镜像
（`WIFI_RAM_CODE_soc2_2_1b_1.bin`），且 `soc2_2_ram_*_1b_1_hdr.bin` 与之同 release。

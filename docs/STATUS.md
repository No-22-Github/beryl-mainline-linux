# beryl 功能状态（2026-12-11）

> 基线：mainline Linux `7.4.0-rc6` + Debian 13 (Trixie) ARM64。
> 本文件记录**在真机上验证过**的能力；`docs/ROADMAP.md` 是后续计划，
> `docs/TECH_DEBT.md` 是仍保留的 hack 和退出条件。
>
> 状态：✅ 已验证可用 · 🚧 部分可用/有前提 · ⛔ 阻塞 · ❌ 未实现

## 1. 一句话结论

这台机器现在可以当一台**无 Android、纯主线内核的 Debian 小主机**使用：
systemd、USB SSH、Wi-Fi STA、Docker、RTC/看门狗/zram/NTP、触摸、按键、
cpufreq、温度传感器都工作；Orbital 用 simpledrm + Qt 软件渲染也能跑。

**还不是一台完整的手机**：没有 KMS/DRM 面板（DSI/panel 仍由 LK 留下的状态
驱动），没有 GPU、蓝牙、音频、摄像头、传感器、GNSS、红外和蜂窝。背光/亮度
已通过 LK DSI handover 工作（DCS `0x51/0x53`），关屏用 DCS `0x28/0x10`。

## 2. 已验证可用

| 子系统 | 状态 | 验证方式 / 备注 |
| --- | --- | --- |
| 启动 / systemd | ✅ | 标准 initramfs → `switch_root /sbin/init`；`systemctl is-system-running` = `running`，`systemctl --failed` 为空；冷启动约 9–10 s（kernel ~0.9 s，userspace ~7–9 s），`systemd-modules-load` ~2.2 s |
| CPU / 内存 | ✅ | 8 核（6×A55 + 2×A78），PSCI SMP，7.3 GiB 可用 |
| cpufreq | ✅ | `policy0`（A55）500 MHz–2.0 GHz，`policy6`（A78）500 MHz–2.2 GHz；`schedutil` 默认，`performance` 可切换；LUT 按板级上限裁剪 |
| 电源域 (scpsys) | ✅ | `mtk-pm-domains` 注册 DISP/MM_INFRA/MFG1/MFG2；CONN/UFS 不被 gate |
| 温度传感器 (LVTS) | ✅ | 22 个 thermal zone，`cpu_big1`/`cpu_little1`/`gpu1` 等可读；调试用 `CONFIG_MTK_LVTS_THERMAL_DEBUGFS=y` |
| 电源 / 音量键 | ✅ | VOL-DOWN 走 AP `mtk-kpd`；VOL-UP / POWER 走 PMIC `mt6363_keys` 模块（25 ms 轮询）；`evtest` 可见 `KEY_VOLUMEUP`/`KEY_VOLUMEDOWN`/`KEY_POWER` |
| 触摸屏 | ✅ | FocalTech FT3519T，I2C0 `0x38`，chip id `0x5452`，MT-B 10 槽；`/dev/input/event2`；原生控制器坐标（无软件校准）；重启后无需服务/重新绑定 |
| USB CDC-ECM / SSH | ✅ | `usb0` = `172.16.42.1/24`，`ssh root@172.16.42.1` 稳定 |
| Wi-Fi STA | ✅ | MT6631/CONNAC，`wlan0` 由 NetworkManager + wpa_supplicant(nl80211) 管理，2.4/5 GHz |
| Wi-Fi AP | 🚧 | 只能在独立的 `ap0` netdev 上做 AP；`wlan0` 原地 AP 会失败。AP-only 可用（`AP-ENABLED`），**不支持 STA+AP 并发**（连上 STA 后驱动会 `STOP_AP`） |
| Docker | ✅ | `docker.io` 26 + containerd/runc，overlay2，cgroup v2，nftables/iptables；108 GB ext4 userdata |
| 硬件 RTC | ✅ | MT6685，`rtc0`，读/设时间；`beryl-hwclock.service` 关机保存；依赖 `softdep mt6685_rtc pre: wmt_drv` |
| 看门狗 / zram / NTP | ✅ | systemd 持有 `/dev/watchdog0`，15 s；zram0 zstd；timesyncd |
| 控制台显示 | ✅ | `simpledrm` + `fbcon`，1080×2400；无 KMS；当前 LK DSI 流为 60 Hz |
| 硬件背光 / 亮度 | ✅ | DCS `0x51/0x53` 经 LK DSI handover；`/sys/class/backlight/o17-38-0c-0a`，0..4095（最小 16）；`bl_power` = `0x28/0x10` 关屏、`0x11/0x29` 唤醒；Orbital 亮度滑条可用 |
| Orbital | ✅ | `linuxfb` + `QT_QUICK_BACKEND=software`，simpledrm；触摸和软键盘可用；空闲时 CPU 约 2% |
| 软件关屏 | ✅ | `beryl-screen off/on/orbital` 仍是兜底；有背光时用 `bl_power` / Orbital 的 screen off 做真 DCS 关屏 |

## 3. 部分可用 / 有前提

### 3.1 USB Host / OTG

- 内核已带 `TYPEC_TCPCI_MT6375` 和 MUSB dual-role 补丁，`dr_mode = "otg"`，
  `role-switch-default-mode = "peripheral"`。
- **启动时角色节点可能报告 `none`**，但 gadget/`usb0` 仍正常；不要为了
  “修 role”去动 USB gadget 单元，否则会丢 SSH。
- 主机模式需要手动切换角色（`/sys/class/usb_role/.../role`）并外部供电/
  Type-C 转接；没有可靠的自动 ID/VBUS 检测，暂不作为默认能力。

### 3.2 显示 / 亮度

- 当前显示的像素仍来自 LK 初始化好的 DSI 视频流，内核用 `simpledrm` 映射
  framebuffer；没有 `mediatek-drm` KMS。
- 硬件背光已可用：`kernel/patches/0024` 的面板驱动在 `xiaomi,lk-handover`
  模式下不重配 DSI，只通过 DSI VM command engine 发 DCS `0x51/0x53`，
  注册 `/sys/class/backlight/o17-38-0c-0a`（0..4095，最小 16）。
  `bl_power=1` 发 `0x28/0x10` 真关屏，`0` 发 `0x11/0x29` 唤醒。
- 暖重启后 DDIC 可能仍处于 DCS sleep：驱动 probe 时按 `screen_on=false`
  处理，第一次 backlight 更新会重发 `0x11/0x29`（dmesg 里可见
  `panel-o17-38-0c-0a ... wake DDIC (0x11/0x29)`）。
- 没有 DRM DPMS；面板是 Samsung `S6E8FC3X01`（LK 名 `s6e8fc3`），
  1080×2400，4 lane，LK 保持 DSC 开启，主线 `mtk_dsi` 没有 DSC 支持。

### 3.3 RTC

- 依赖 `wmt_drv` 先初始化 PMIF；`softdep` 是有意保留的。没有 SPMI
  控制器驱动和 alarm 支持。

## 4. 不可用 / 阻塞

| 功能 | 状态 | 原因 / 结论 |
| --- | --- | --- |
| KMS/DRM 面板 | ⛔ | 背光已通过 LK handover 工作，但完整 KMS 仍不可用：LK 保持 DSC，mainline `mtk_dsi` 没有 DSC；重配 DSI/PHY 会整机硬挂。当前保留 `simpledrm` |
| 90/120 Hz | ⛔ | 面板支持 60/90/120（vendor mode 表）；当前 LK DSI 是 60 Hz（VFP 2452）。切 90/120 需要 KMS/FFC 和更高链路（或 DSC） |
| GPU (PowerVR BXM-8-256) | ⛔ | BVNC `35.3.408.101`；上游 `drm/imagination` 需要未公开的 `powervr/rogue_35.3.408.101_v1.fw`；OTA 里的 `rgx.fw` 是闭源 DDK 25.1 格式，FWIF ABI 不兼容。公开 vendor DDK KM 移植是数周–数月工程，已暂停 |
| 蓝牙 | ❌ | `btif_drv` 已有，缺 HCI（`stpbt`/`hci_mtk`）+ BT 固件 |
| 音频（扬声器/听筒/耳机/麦克风） | ❌ | 缺 ASoC machine/codec、MT6369 accdet |
| 传感器（加速度/陀螺/磁力/光感/距离） | ❌ | 型号和总线未确认 |
| GNSS | ❌ | 缺 CONNSYS GNSS 通道 + `drivers/gnss` 适配 |
| 红外 | ❌ | SPI7 `ir,ir_spi`；缺 `spi-mt65xx` MT6855 支持、pinctrl、DT |
| 摄像头 | ❌ | imgsys/isp + sensor/EEPROM/AF，工程量大 |
| 蜂窝（Modem/SIM/通话/数据） | ❌ | md1img + remoteproc/rpmsg/CCCI，工程量很大 |
| 指纹 | ❌ | 未移植 |
| SD 卡 | ❌ | DTS 有 `mmc0/mmc1`，未确认卡槽和 `sdhci-mtk` |
| Suspend / CPU idle | ❌ | 缺 PSCI idle + PMIC + 时钟/pinctrl 配合 |

## 5. 代码与镜像对应

### 5.1 内核

- `kernel/patches/0001`–`0025` 是当前工作系列，`scripts/prepare_kernel_tree.sh`
  会按文件名顺序全部应用；已在干净的 base 树上验证 25 个补丁可依次应用。
- `kernel/configs/mt6855_beryl_defconfig` 已从 base 重置，只打开验证过的
  符号：`ARM_MEDIATEK_CPUFREQ_HW`、`KEYBOARD_MTK_KPD`、`PINCTRL_MT6855`、
  `GPIO_SHARED_PROXY`、`MTK_LVTS_THERMAL_DEBUGFS`、
  `TOUCHSCREEN_FOCALTECH_FT3519`、`TYPEC_TCPCI`、`TYPEC_TCPCI_MT6375`、
  `USB_MUSB_DUAL_ROLE`（`USB_MUSB_GADGET` 关闭）、内置电池
  `BATTERY_MT6375_BERYL`，以及背光所需的
  `DRM_MEDIATEK`/`MTK_MMSYS`/`DRM_PANEL`/`DRM_MIPI_DSI`/`PHY_MTK_MIPI_DSI`/
  `DRM_PANEL_O17_38_0C_0A`/`BACKLIGHT_CLASS_DEVICE`（全部 `=y`）。
  完整 KMS/DSC 的 WIP 选项仍不默认打开。
- 注意：`build_kernel.sh` 只生成 `boot_a` 用的 kernel Image；**运行时 DTB
  不在 boot image 里**，由 `scripts/dtb/build-flashables.sh`（普通）或
  `scripts/dtb/build-backlight.sh`（dsi0 时钟桩 + 背光 dtbo）生成的
  `vendor_boot`/`dtbo_a` 提供。

### 5.2 Out-of-tree 模块

| 模块 | 构建脚本 | 作用 |
| --- | --- | --- |
| `mt6363_keys.ko` | `scripts/build_mt6363_keys.sh` | PMIC POWER / VOL-UP 轮询按键 |
| `mt6369_vtp.ko` | `scripts/build_mt6369_vtp.sh` | MT6369 VTP 3.0 V regulator（触摸供电） |
| Wi-Fi / WMT 系列 | `scripts/build_wifi_modules.sh` | MT6631 STA |
| `mt6685_rtc.ko` | `scripts/build_rtc_module.sh` | 硬件 RTC |

电池/充电已内核化：`kernel/patches/0025` 把 MT6375 驱动放进
`drivers/power/supply/mt6375_beryl.c`，`CONFIG_BATTERY_MT6375_BERYL=y`，
启动早期就能看到 `/sys/class/power_supply/battery`。硬件/寄存器说明见
`docs/MT6375_BATTERY.md`。

`mt6363_keys` 和 `mt6369_vtp` 的 `modules-load.d`/`modprobe.d` 已放进
`rootfs/debian13`；`mt6369_vtp` 通过 `MODULE_SOFTDEP("pre: wmt_drv")`
等待 PMIF 就绪，触摸驱动会对 `vtouch-supply` 做 deferred probe，因此
**不再需要 `beryl-touch-init.service` 或运行时 rebind**。

### 5.3 运行时 DTB

`kernel/dts/fragments/` 是已验证的功能片段（pinctrl、cpufreq、keys、
thermal、scpsys、usb-otg、touch）。KMS/显示片段已移到
`kernel/dts/fragments-wip/`，不参与当前可用镜像。

`scripts/dtb/build-flashables.sh` 以仓库里的
`kernel/dts/stock_mt6855_beryl_simplefb.dts` 为 base，并把片段分别合入：

- **path A**：`dtbo_a` = 原厂 dtbo entry + 追加片段；
- **path B**：`vendor_boot_a` = base DTB + base-safe 片段（LK 之后仍会
  重新应用原厂 `dtbo_a`）。

构建前需要本机的原厂镜像（gitignored，不在仓库）：

```sh
prebuilt/stock-dtbo_a.img        # 从设备 dtbo_a 分区或 OTA 提取
prebuilt/vendor_boot-mainline.img # 原厂 vendor_boot（recovery 用）
```

没有原厂 `dtbo_a` 时，脚本会直接报错。生成结果在 `scripts/dtb/out/`
（gitignored），清单在 `scripts/dtb/out/MANIFEST.txt`。

### 5.4 WIP（不参与默认构建）

`kernel/patches/wip/` 和 `kernel/dts/fragments-wip/` 保留了 KMS/DSI/panel、
DSC、背光 handover 和 Goodix 的实验补丁。它们**不会被
`prepare_kernel_tree.sh` 应用**，也不要和上面的工作系列一起编译：

- `001-phy-mipi-dsi-add-mt6855.patch`
- `002-drm-panel-add-o17-38-0c-0a.patch`
- `0001`–`0006` mediatek-drm/mmsys/ovl/rdma/dsi 系列
- `001-touchscreen-add-goodix-gt9896s.patch`（实际硬件是 FocalTech，已放弃）
- `002-spi-mt65xx-mt6983-clock-fallback.patch`

## 6. 构建 / 刷机 / 验证

### 6.1 构建

```sh
scripts/prepare_kernel_tree.sh   # 一次性：base + 0001–0025 + DTS
scripts/build_kernel.sh          # Image -> prebuilt/boot-mainline.img
scripts/build_initramfs.sh       # -> prebuilt/init_boot-linux.img
scripts/build_wifi_modules.sh
scripts/build_rtc_module.sh
scripts/build_mt6363_keys.sh
scripts/build_mt6369_vtp.sh
rootfs/debian13/build_debian.sh  # -> prebuilt/userdata-debian.img
```

### 6.2 运行时 DTB

当前显示/背光组合（dsi0 时钟桩 + `backlight-panel`）：

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-backlight.sh
```

普通非显示 DTB 改动：

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-flashables.sh
```

只重建 base-safe 的 `vendor_boot`：

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-flashables.sh --skip-dtbo
```

### 6.3 刷机（只碰安全分区）

```sh
fastboot flash boot_a      prebuilt/boot-mainline.img
fastboot flash dtbo_a      scripts/dtb/out/dtbo_a-beryl.img
fastboot flash vendor_boot_a scripts/dtb/out/vendor_boot-mainline-merged.img
fastboot flash init_boot_a prebuilt/init_boot-linux.img
# fastboot flash userdata prebuilt/userdata-debian.img   # 会清数据，非必要不刷
fastboot reboot
```

**永远不要刷** `lk_a`/`lk_b`/`preloader*`/`vbmeta`。刷 `userdata` 前先把
Wi-Fi profile  bake 进镜像；`*.nmconnection` 是 gitignored 的。

### 6.4 刷后检查

```sh
systemctl is-system-running; systemctl --failed
nmcli -t dev status
cat /sys/class/watchdog/watchdog0/timeout
busybox hwclock -u -r
zramctl; swapon --show
systemctl is-active docker
ping -c1 223.5.5.5

# 触摸
dmesg | grep -i ft3519
i2cdetect -y 0                 # 0x38 显示 UU
ls /dev/input/event*           # event2 通常是触摸

# 按键（evtest 会列出输入设备，选择 kp/keys 对应的 event）
evtest

# cpufreq / 温度
cat /sys/devices/system/cpu/cpufreq/policy0/scaling_available_frequencies
cat /sys/devices/system/cpu/cpufreq/policy6/scaling_available_frequencies
for z in /sys/class/thermal/thermal_zone*; do echo "$(cat $z/type) $(cat $z/temp)"; done
```

### 6.5 Orbital

```sh
beryl-screen orbital
# 或手动：
cd /opt/orbital
setsid ./run-orbital.sh --scale 2.2 --touch-input-path /dev/input/event2 \
  >/tmp/orbital.log 2>&1 < /dev/null &
```

不要给 Orbital 绑核：它的 CPU 页面按 per-CPU 读取，`taskset` 会让它只看到
部分核心。

## 7. 性能实测

条件：`performance` governor，停止 Orbital，sysbench 10 s，7z 内置 benchmark，
OpenSSL speed 5 s；温度约 32.7 °C。

| 项目 | 结果 |
| --- | --- |
| sysbench CPU 1T（A78, cpu6） | 2463 events/s |
| sysbench CPU 1T（A55, cpu0） | 1009 events/s |
| sysbench CPU 8T | 10983 events/s |
| 7z 1T（A78） | 4183 MIPS |
| 7z 8T | 18783 MIPS |
| OpenSSL AES-256-GCM 1T | ~1.94 GB/s |
| OpenSSL SHA-256 1T | ~1.38 GB/s |

8T 结果约等于 `6×1009 + 2×2463`，接近线性，说明 8 核调度和 cpufreq 正常。

## 8. 相关文档

- `docs/ROADMAP.md` — 后续功能和优先级
- `docs/TECH_DEBT.md` — 仍保留的 hack、风险和退出条件
- `docs/GPU_ORBITAL_FEASIBILITY.md` — GPU 固件/DDK 调研
- `docs/WIFI_L1_PROGRESS.md` — Wi-Fi 移植细节
- `scripts/dtb/README.md` — DTB/DTBO 构建与交付路径

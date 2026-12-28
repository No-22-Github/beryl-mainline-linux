# beryl 功能状态（2026-12-28）

> 基线：mainline Linux `7.4.0-rc6` + Debian 13 (Trixie) ARM64。
> 本文件记录**在真机上验证过**的能力；`docs/ROADMAP.md` 是后续计划，
> `docs/TECH_DEBT.md` 是仍保留的 hack 和退出条件。
>
> 状态：✅ 已验证可用 · 🚧 部分可用/有前提 · ⛔ 阻塞 · ❌ 未实现

## 1. 一句话结论

这台机器现在可以当一台**原生启动的 Debian 小主机**（内核含板级补丁，GPU 加速依赖 Android 库）使用：
systemd、USB SSH、Wi-Fi STA、Docker、RTC/看门狗/zram/NTP、触摸、按键、
cpufreq、温度传感器、**SCP 传感器（加速度/陀螺仪/磁力计/指南针/环境光）**、
**microSD/TF 卡槽（UHS-I SDR104）**、**TTY 软键盘（Buffyboard）与登录屏**
都工作；`mediatek-drm` KMS **route 2（DSC，60 Hz）**
已经点亮，Orbital 跑在 `mediatekdrmfb` 上。

**还不是一台完整的手机**：蓝牙、音频、摄像头、GNSS、红外和蜂窝尚未打通；
**GPU（PowerVR BXM-8-256）已通过 DDK 25.1 + `libhybris` + 标准 Linux Vulkan 1.3 ICD + Mesa Zink 打通**，
OpenGL 4.6 / OpenGL ES 3.2 / Vulkan 1.3.303 与 **Denial Mobile（Wayland 手机桌面，Vulkan 合成）**
均已在真机验证。90/120 Hz 暂缓；背光/亮度通过 DCS `0x51/0x53`，长时间 DCS 熄屏有[异常复位风险](BERYL_SCREEN_RESET.md)；
LK handover + `simpledrm` 仍是回退路径。

## 2. 已验证可用

| 子系统 | 状态 | 验证方式 / 备注 |
| --- | --- | --- |
| 启动 / systemd | ✅ | 标准 initramfs → `switch_root /sbin/init`；`systemctl is-system-running` = `running`，`systemctl --failed` 为空；冷启动约 9–10 s（kernel ~0.9 s，userspace ~7–9 s），`systemd-modules-load` ~2.2 s |
| CPU / 内存 | ✅ | 8 核（6×A55 + 2×A78），PSCI SMP，7.3 GiB 可用 |
| cpufreq | ✅ | `policy0`（A55）500 MHz–2.0 GHz，`policy6`（A78）500 MHz–2.2 GHz；`schedutil` 默认，`performance` 可切换；LUT 按板级上限裁剪 |
| 电源域 (scpsys) | ✅ | `mtk-pm-domains` 注册 DISP/MM_INFRA/MFG1/MFG2；CONN/UFS 不被 gate |
| 温度传感器 (LVTS) | ✅ | 22 个 thermal zone，`cpu_big1`/`cpu_little1`/`gpu1` 等可读；调试用 `CONFIG_MTK_LVTS_THERMAL_DEBUGFS=y` |
| 电池电量 | 🚧 | #111 已实测 MT6375 硬件库仑计、充放电方向与短时负载变化。#112 已验证 TE 关闭时的 EOC 满充参考，绝对精度待标定。见 [电池驱动](MT6375_BATTERY.md) |
| 电源 / 音量键 | ✅ | VOL-DOWN 走 AP `mtk-kpd`；VOL-UP / POWER 走 PMIC `mt6363_keys` 模块（25 ms 轮询）；`evtest` 可见 `KEY_VOLUMEUP`/`KEY_VOLUMEDOWN`/`KEY_POWER` |
| 触摸屏 | ✅ | FocalTech FT3519T，I2C0 `0x38`，chip id `0x5452`，MT-B 10 槽；`/dev/input/event2`；原生控制器坐标（无软件校准）；重启后无需服务/重新绑定 |
| USB CDC-ECM / SSH | ✅ | `usb0` = `172.16.42.1/24`，`ssh root@172.16.42.1` 稳定 |
| Wi-Fi STA | ✅ | MT6631/CONNAC，`wlan0` 由 NetworkManager + wpa_supplicant(nl80211) 管理，2.4/5 GHz |
| Wi-Fi AP | 🚧 | 只能在独立的 `ap0` netdev 上做 AP；`wlan0` 原地 AP 会失败。AP-only 可用（`AP-ENABLED`），**不支持 STA+AP 并发**（连上 STA 后驱动会 `STOP_AP`） |
| Docker | ✅ | `docker.io` 26 + containerd/runc，overlay2，cgroup v2，nftables/iptables；108 GB BTRFS userdata（2G 镜像首次启动在线扩到 108.9G），overlay2 backing btrfs 下 import/run/copy-up 已实测 |
| 额外文件系统 | ✅ | BTRFS 已作为 userdata 根（`CONFIG_BTRFS_FS=y` + 双模 initramfs + btrfs resize）；F2FS 内建（`CONFIG_F2FS_FS=y`）并完成 loop mount/write/fsck 验证；BTRFS zstd、snapshot、在线 resize 已验证 |
| 硬件 RTC | ✅ | MT6685，`rtc0`，读/设时间；`beryl-hwclock.service` 关机保存；依赖 `softdep mt6685_rtc pre: beryl_pmif` |
| 看门狗 / zram / NTP | ✅ | systemd 持有 `/dev/watchdog0`，15 s；zram0 zstd；timesyncd |
| 控制台显示 | ✅ | KMS route 2 DSC：`mediatek-drm` + `mediatekdrmfb`，1080×2400@60，DSC 8bpp（OVL0→DSC0→DSI0）；`simpledrm` 仍注册为 fb1 作为回退 |
| KMS/DRM (OVL0→DSC0→DSI0) | ✅ | `card0-DSI-1` connected/enabled；OVL0 4 层、DSC0 encoder、DSI0 burst 模式；fixed-clock 桩、无 IOMMU/CMDQ；详见 §3.2 |
| 硬件背光 / 亮度 | ⚠️ | DCS `0x51/0x53`；KMS 下由 panel 驱动直接发 DCS，handover 模式仍可用；`/sys/class/backlight/o17-38-0c-0a`（0..4095，最小 16）；更新 mt6363_keys 后测试见[息屏记录](BERYL_SCREEN_RESET.md) |
| Orbital | ✅ | `linuxfb` + `QT_QUICK_BACKEND=software`，KMS `mediatekdrmfb`；触摸和软键盘可用；**触摸亮屏**（Settings → Wake on touch，`display/wakeOnTouch`）；横屏场景旋转（`beryl-screen orbital landscape`）；DPMS 不可用（fbdev 客户端没有 DRM master），screen off 走 backlight |
| Pulsar 完整停流 | ✅ | #109 的 EGLFS/DRM master 路径，DPMS Off 时 CRTC inactive，OVL 和 GPU 中断不再增长，面板 reset、VCI 和 LED 使能拉低。未验证 Denial。 |
| 软件关屏 | ✅ | `beryl-screen off/on/orbital`；有背光时用 `bl_power` / Orbital 的 screen off 做真 DCS 关屏；Orbital 息屏后触摸/电源键短按唤醒，长按电源键关机 |
| 传感器（加速度/陀螺/磁力/罗盘/光感） | ✅ | `beryl_scp_transport` + `beryl_sensorhub` 开机自动加载，attach LK 预载的 RV55 `scp.img`（SMC `0xc2000528/op3` + mbox3 direct IPI），枚举出 27 个传感器：ST `lsm6dsvq` 加速度/陀螺仪、QST `qmc6308` 磁力计（自动下发 `CONFIG_CMD` `boardid1=3` 软铁矩阵）+ 倾斜补偿指南针、SI `sip1328_als` 环境光；sysfs 读数、IIO triggered buffer、`iio-sensor-proxy`（Accel/ALS/Compass）均冷启动实测通过；内置 `beryl-sensors` 20 Hz 终端水平仪/指南针 HUD |
| SD / TF 卡槽 | ✅ | `mmc@11240000`（主线 `mediatek,mt8183-mmc`）+ `mt6369_sdcard.ko`（PMIF 驱动 MT6369 `VMCH` 3.3 V / `VMC` 3.3 V↔1.8 V）+ 192 MHz `msdcpll_d2` 时钟桩 + GPIO14 CD；实测 58.2 GiB SDXC 以 UHS-I SDR104（192 MHz，4-bit，1.8 V）识别，128 MiB 连续读取与挂载零错误 |
| TTY 登录屏 / 软键盘 | ✅ | `beryl-update-issue` 手搓 FastFetch 风格 `/run/issue.d/50-beryl.issue`（NM dispatcher 在 IP 变化时自动 `agetty --reload` 原地刷新）；`buffyboard` 3.6.0（`CONFIG_INPUT_UINPUT=y`，开机默认展开，`fbdev_force_refresh=false`）+ `beryl-osk-trigger`（音量+切换、双指上滑呼出/下滑收起、`clear` 后 60 ms 自动重绘） |
| GPU (PowerVR BXM-8-256) | ✅ | DDK 25.1 `pvrsrvkm_mt6855.ko`（GPUEB IPI 动态 `ipi_magic` 上电，`rgx.fw.35.3.408.101` 冷启动自动加载）+ `libhybris`（含 Android 16 Bionic `__ctype_get_mb_cur_max` 与 ARM64 TLSDESC 修复）+ `beryl-android-blobs.service`（只读挂载 UFS `super` 的 `system_a`/`vendor_a`）；原生 OpenGL ES 3.2（`beryl-gears` 354 FPS）与 Vulkan 1.3.303（`beryl-vulkan-info`）均已冷启动实测通过；标准 Linux Vulkan ICD（`libvulkan_beryl_pvr.so`）+ Mesa 25.0 Zink 实测输出 **OpenGL 4.6 Core / OpenGL ES 3.2 / EGL 1.5 / GBM** |
| Wayland 手机桌面 (Denial Mobile) | 🚧 | [0.7.7-1 + Stagecraft 和 Wayland WSI 补丁](DENIAL_GPU.md) 已验证 PowerVR 合成、控制中心半透明模糊和设置硬件滚动。控制中心仍有长帧，自适应文字取样已关闭。240 Hz 触控、foot 与自动旋转可用。DSC 的 DRM DPMS 开关仍会花屏。 |
| 横屏 / 自动旋转 | 🚧 | 横屏布局已在真机验证（整场景旋转 90°，一屏完整，无滚动）；加速度计 IIO 与 `iio-sensor-proxy` 已就绪，Orbital 侧自动旋转与 `mount-matrix` 轴向校准待接 |

## 3. 部分可用 / 有前提

### 3.1 USB Host / OTG

- 内核已带 `TYPEC_TCPCI_MT6375` 和 MUSB dual-role 补丁，`dr_mode = "otg"`，
  `role-switch-default-mode = "peripheral"`。
- **启动时角色节点可能报告 `none`**，但 gadget/`usb0` 仍正常；不要为了
  “修 role”去动 USB gadget 单元，否则会丢 SSH。
- 主机模式需要手动切换角色（`/sys/class/usb_role/.../role`）并外部供电/
  Type-C 转接；没有可靠的自动 ID/VBUS 检测，暂不作为默认能力。

### 3.2 显示 / 亮度

**Route 2 DSC（当前，真机已验证 60 Hz）**：OVL0 → DSC0 → DSI0。

- `mediatek-drm` 绑定 OVL0、DSC0、DSI0，`card0-DSI-1` = connected，
  mode 1080×2400@60（clock 183859 kHz，vtotal 2432），
  `mediatekdrmfb` 接管 console；`simpledrm` 保留为 fb1 回退。
- 面板只接受 **DSC 压缩流**：route 1 的 1.103 Gbit/s 无压缩 KMS
  （OVL0→RDMA0→DSI0，白 framebuffer）在 DDIC 上仍纯黑，已确认不可行。
- DSC 配置：vendor `mtk_disp_dsc.c` 的 encoder 序列，参数不再写死在
  encoder 里——panel 持有 `struct drm_dsc_config` 并通过 `dsi->dsc` 发布，
  `mtk_dsi` 从中推导 `PS_WC/PS_SEL/SIZE_CON`，`mtk_crtc`/`mtk_ddp_comp`
  把同一个配置传给 DSC encoder（DSC 1.1，8 bpp，2×540×40 slice，
  chunk 540）。`DSC_CON=0x10081`（DSC_EN + UFOE_SEL），
  DSI `PS_WC=1080`、`PS_SEL=5`，`SIZE_CON=2400×360`（压缩行）。
- DT：`disp_dsc_wrap0` 使用 fixed-clock 桩，OVL0→DSC0→DSI0 的
  PQ0/DSC_WRAP0/MAIN0 mux 写进 `mt6855-mmsys` route 表；panel init 用
  `mipi_dsi_compression_mode_multi()` +
  `mipi_dsi_picture_parameter_set_multi()` 发 `0x9D/0x9E`（PPS 由
  `drm_dsc_pps_payload_pack()` 生成，与 vendor 的 89 字节逐字节一致）。
- 冷启动 panel 走 full reset + DSC init，不带 `xiaomi,lk-handover`；
  DSI 引擎由内核 stop/reset 后重新配置。
- 硬件背光由 panel 驱动发 DCS `0x51/0x53`；`bl_power=1` 发
  `0x28/0x10` 真关屏，`0` 发 `0x11/0x29`；KMS 下写入走 VM command
  engine（`0034`，保存/恢复 `DSI_INTEN`），不再为每条命令停/启视频流。
  `0x0A` 回读 `0x9F` 是 vendor ESD normal 值，`0x52` 随 brightness 变化。
- 真机验证：整屏白色 framebuffer、控制台日志、Orbital Dashboard 都能
  完整显示；`systemctl --failed` 为空，触摸/Wi-Fi/电池正常。

**回退路径**：`scripts/dtb/build-backlight.sh` 仍生成 LK handover +
`simpledrm` 的 DTB；该模式下 panel 不重配 DSI，只走 VM command engine。
两条 DTB 共用同一内核。

**尚未完成**：DRM DPMS（fbdev 客户端无 master，Orbital 日志会报
`no master fd`）；90/120 Hz 暂缓（无 GPU，纯 CPU 渲染收益小；DDIC 的
高刷 trim 需要冷断电复位，见 `kernel/patches/wip/README.md`）。
PPS 通过 mainline `drm_dsc_pps_payload_pack()` 生成，与 vendor 89 字节
逐字节一致，但标准 helper 会发完整 128 字节 PPS（其余为 0），DDIC 已实测接受。

### 3.3 RTC

- PMIF 由 LK 初始化，SWINF2 事务由共享 `beryl_pmif` 模块统一仲裁；
  `softdep` 现在指向 `beryl_pmif`，不再依赖 `wmt_drv`。没有 SPMI 控制器
  驱动和 alarm 支持。

## 4. 不可用 / 阻塞

| 功能 | 状态 | 原因 / 结论 |
| --- | --- | --- |
| KMS/DRM 面板 | ✅ | Route 2 DSC 已工作：OVL0→DSC0→DSI0，60 Hz，DSC 1.1/8bpp/2 slices，`mediatekdrmfb`；整屏白/控制台/Orbital 已真机拍照验证。DPMS 未完成 |
| 90/120 Hz | ⏸ 暂缓 | DSC 链路、encoder、PPS 已就绪；无 GPU（纯 CPU 渲染）收益很小；DDIC 需要 FFC 命令表（`0x60`/`0xF2`/`0xB2`/`0xB3`），且高刷 trim 状态必须冷断电才能清掉 |
| GPU (PowerVR BXM-8-256) | ✅ | 已通过 out-of-tree DDK 25.1（`pvrsrvkm_mt6855.ko`）+ `libhybris` + `libvulkan_beryl_pvr.so` + Mesa Zink 打通 Vulkan 1.3.303 / OpenGL 4.6 / GLES 3.2 与 60 FPS Wayland KMS 零拷贝直出；上游开源 `drm/imagination` + Mesa `pvr` Volcanic 支持仍待上游合入（长期替代方案） |
| 蓝牙 | ❌ | `btif_drv` 已有，缺 HCI（`stpbt`/`hci_mtk`）+ BT 固件 |
| 音频（扬声器/听筒/耳机/麦克风） | ❌ | 缺 ASoC machine/codec、MT6369 accdet |
| 传感器（加速度/陀螺/磁力/光感/罗盘） | ✅ | 已通过 `beryl_scp_transport` + `beryl_sensorhub` 接入标准 IIO 并冷启动验证；详见 §2 与 `docs/SENSOR_SCP_ASSESSMENT.md`（接近/计步与 `mount-matrix` 精调待补） |
| GNSS | ❌ | 缺 CONNSYS GNSS 通道 + `drivers/gnss` 适配 |
| 红外 | ❌ | SPI7 `ir,ir_spi`；缺 `spi-mt65xx` MT6855 支持、pinctrl、DT |
| 摄像头 | ❌ | imgsys/isp + sensor/EEPROM/AF，工程量大 |
| 蜂窝（Modem/SIM/通话/数据） | ❌ | md1img + remoteproc/rpmsg/CCCI，工程量很大 |
| 指纹 | ❌ | 未移植 |
| SD 卡 | ✅ | `mmc@11240000` 适配主线 `mediatek,mt8183-mmc` + `mt6369_sdcard.ko`（VMCH/VMC）+ 192 MHz 时钟桩；实测 UHS-I SDR104 (192 MHz, 4-bit, 1.8 V) 挂载读写零错误 |
| Suspend / CPU idle | 🚧 | #109 可见 psci_idle，CPU0 的 WFI、cpuoff_l、system_bus 有进入记录。未验证整机 suspend 及可靠唤醒。 |

## 5. 代码与镜像对应

### 5.1 内核

- `kernel/patches/0001`–`0050` 是当前工作系列，`scripts/prepare_kernel_tree.sh`
  会按文件名顺序全部应用（glob 顺序即应用顺序）。
  `0026`–`0039` 是 KMS（mmsys/mutex/OVL0/RDMA0/DSC/DSI cold-init、
  panel 全初始化时序、DCS debugfs、DSC encoder/PPS）。
  `0048` 限定 LK framebuffer 预留与 UFS 黑名单例外的生效范围（#110 已验证）。
  `0049` 以原厂 25°C 曲线初始化并跟踪 MT6375 库仑计（#111 已启动，绝对精度待验证）。
  `0050` 按实际恒压目标和低电流持续时间判断 EOC 满充，不写入充电配置。
  `0040`、`0044`、`0047` 涉及 MT6375 共享锁及电源状态上报，
  `0041`–`0043`、`0045`–`0046` 调整显示同步、面板时序及关屏流程。
- `kernel/configs/mt6855_beryl_defconfig` 已从 base 重置，只打开验证过的
  符号：`ARM_MEDIATEK_CPUFREQ_HW`、`KEYBOARD_MTK_KPD`、`PINCTRL_MT6855`、
  `GPIO_SHARED_PROXY`、`MTK_LVTS_THERMAL_DEBUGFS`、
  `TOUCHSCREEN_FOCALTECH_FT3519`、`TYPEC_TCPCI`、`TYPEC_TCPCI_MT6375`、
  `USB_MUSB_DUAL_ROLE`（`USB_MUSB_GADGET` 关闭）、内置电池
  `BATTERY_MT6375_BERYL`、KMS 所需
  `DRM_MEDIATEK`/`MTK_MMSYS`/`MTK_CMDQ` 关闭/`DRM_PANEL`/`DRM_MIPI_DSI`/
  `PHY_MTK_MIPI_DSI`/`DRM_PANEL_O17_38_0C_0A`/`BACKLIGHT_CLASS_DEVICE`
  （全部 `=y`，CMA 64 MB；DSC helper 由 panel Kconfig `select` 打开）。
- 注意：`build_kernel.sh` 只生成 `boot_a` 用的 kernel Image；**运行时 DTB
  不在 boot image 里**，由 `scripts/dtb/build-flashables.sh`（普通）或
  `scripts/dtb/build-backlight.sh`（dsi0 时钟桩 + 背光 dtbo）生成的
  `vendor_boot`/`dtbo_a` 提供。

### 5.2 Out-of-tree 模块

| 模块 | 构建脚本 | 作用 |
| --- | --- | --- |
| `beryl_pmif.ko` | `scripts/build_beryl_pmif.sh` | AP PMIF SWINF2 共享仲裁层（先构建） |
| `mt6363_keys.ko` | `scripts/build_mt6363_keys.sh` | PMIC POWER / VOL-UP 轮询按键 |
| `mt6369_vtp.ko` | `scripts/build_mt6369_vtp.sh` | MT6369 VTP 3.0 V regulator（触摸供电） |
| `mt6369_sdcard.ko` | `scripts/build_mt6369_sdcard.sh` | MT6369 VMCH/VMC regulator（TF 卡槽 3.3 V 供电与 1.8 V UHS-I 切换） |
| Wi-Fi / WMT 系列 | `scripts/build_wifi_modules.sh` | MT6631 STA |
| `mt6685_rtc.ko` | `scripts/build_rtc_module.sh` | 硬件 RTC |
| `beryl_scp_transport.ko` | `scripts/build_scp_transport.sh` | SCP mbox3/IPI 与 SMC release 传输层（先于 sensorhub 构建） |
| `beryl_sensorhub.ko` | `scripts/build_sensorhub.sh` | SCP sensorhub 协议与标准 IIO 前端（加速度/陀螺/磁力/罗盘/光感/计步） |

电池/充电已内核化：`kernel/patches/0025` 把 MT6375 驱动放进
`drivers/power/supply/mt6375_beryl.c`，`CONFIG_BATTERY_MT6375_BERYL=y`，
启动早期就能看到 `/sys/class/power_supply/battery`。`0040` 增加
`CONFIG_MT6375_PMU=y` 共享 0x34 互斥层，串行化电池与 TCPC 的读改写、
OTG 解锁窗口和 ADC 采样。硬件/寄存器说明见 `docs/MT6375_BATTERY.md`。

`mt6363_keys` 和 `mt6369_vtp` 的 `modules-load.d`/`modprobe.d` 已放进
`rootfs/debian13`；两者通过 `MODULE_SOFTDEP("pre: beryl_pmif")` 等待共享
PMIF 仲裁层就绪，`wmt_drv` 已不再是依赖。触摸驱动会对 `vtouch-supply`
做 deferred probe，因此**不再需要 `beryl-touch-init.service` 或运行时
rebind**。

### 5.3 运行时 DTB

`kernel/dts/fragments/` 是已验证的功能片段（pinctrl、cpufreq、keys、
thermal、scpsys、sdcard、usb-otg、touch，以及回退用的 `backlight-panel`）。
`kernel/dts/fragments-kms/` 是 **KMS route 2 DSC** 的专用生产片段
（`dts.fragment` + `panel-full-init.dts.fragment`），由
`scripts/dtb/build-kms.sh` 消费，不进入 `build-flashables.sh` 的默认片段集。
`kernel/dts/fragments-wip/` 只保留已放弃的实验片段（`dsi-panel`、
`touch-goodix`）。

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

`kernel/patches/wip/` 只保留未并入的/已放弃的实验补丁，**不会被
`prepare_kernel_tree.sh` 应用**，也不要和工作系列一起编译：

- `0003-soc-mediatek-mmsys-mt6855-enable-disp-gates.patch` — 强制开 gate，
  会把 LK 的 live 画面打成绿色条纹，仅历史参考；
- `001-touchscreen-add-goodix-gt9896s.patch` — 实际硬件是 FocalTech，已放弃；
- `002-spi-mt65xx-mt6983-clock-fallback.patch` — SPI7/红外备用，暂未纳入；
- `0044-drm-panel-o17-refresh-modes.patch` — 90/120 Hz FFC 参考；默认不要
  应用：DDIC 会保留高刷 trim，恢复必须冷断电（拔 USB、长按关机、再开机）。

## 6. 构建 / 刷机 / 验证

### 6.1 构建

```sh
scripts/prepare_kernel_tree.sh   # 一次性：base + 0001–0050 + DTS
scripts/build_kernel.sh          # Image -> prebuilt/boot-mainline.img
scripts/build_initramfs.sh       # -> prebuilt/init_boot-linux.img
scripts/build_beryl_pmif.sh
scripts/build_wifi_modules.sh
scripts/build_rtc_module.sh
scripts/build_mt6363_keys.sh
scripts/build_mt6369_vtp.sh
scripts/build_mt6369_sdcard.sh
scripts/build_scp_transport.sh
scripts/build_sensorhub.sh
scripts/build_pvrsrvkm.sh       # 可选，需 DDK 源码
scripts/check_rootfs_modules.sh  # 可选，离线检查模块打包与加载依赖
scripts/fetch_docker_cli.sh
scripts/build_buffyboard.sh
scripts/build_sensors_tool.sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img scripts/dtb/build-kms.sh
                                 # KMS DSC DTB -> scripts/dtb/out/kms/
rootfs/debian13/build_debian.sh  # -> prebuilt/userdata-debian.img
```

补丁系列单独编译检查（可选，较慢；`BUILD=0` 只检查能否依次应用）：

```sh
scripts/check_patch_series.sh
BUILD=0 scripts/check_patch_series.sh
```

### 6.2 运行时 DTB

当前显示的 **KMS route 2 DSC** 组合（mmsys 删属性 + fixed-clock 桩 +
`panel-full-init`）：

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-kms.sh
```

输出在 `scripts/dtb/out/kms/`，不会覆盖 `scripts/dtb/out/` 下的回退镜像。
KMS DTB 必须和 `prebuilt/boot-mainline.img`（含 0026–0039）一起刷。

回退的 LK handover + `simpledrm` + 背光组合（dsi0 时钟桩 +
`backlight-panel`）：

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
beryl-screen orbital                  # portrait
beryl-screen orbital landscape        # whole scene rotated +90°
beryl-screen orbital landscape-inverted
# 或手动（方向从 /etc/orbital/Orbital.conf 的 display/orientation 读取）：
cd /opt/orbital
setsid ./run-orbital.sh --scale 2.2 \
  --touch-input-path /dev/input/event2 >/tmp/orbital.log 2>&1 < /dev/null &
```

- 方向也可以在首页右滑侧栏里切换：**Drawer → Rotate**，按
  `Portrait → Landscape → Landscape -90` 循环；选择写入
  `display/orientation`，然后 Orbital 以 Exit 42 重启生效。竖屏用标准
  `Drawer`，横屏用场景内的自绘侧栏（标准 Drawer 是 Popup，在旋转场景里
  坐标会错位）。
- 触摸亮屏在 Settings → "Wake on touch" 控制；持久化键是
  `/etc/orbital/Orbital.conf` 的 `display/wakeOnTouch`。Orbital 直接监听
  触摸 evdev（`ORBITAL_TOUCH_INPUT_PATH`），面板 `bl_power=1` 时触摸控制器
  仍在出事件，所以不依赖按键。
- Qt 6.8 的 linuxfb 插件**没有** rotation 参数；横屏由 Orbital 自己把
  `window.contentItem` 尺寸交换并旋转 90°（连同 Overlay/Popup 一起），
  窗口尺寸变化时会重新应用（`onWidthChanged`/`onHeightChanged`）。
- 自动旋转需要加速度计；传感器在 SCP 固件后面，见 §4。横屏目前是手动模式。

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

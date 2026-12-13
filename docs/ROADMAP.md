# beryl 功能路线图（目标：postmarketOS 级别）

> 当前 = mainline Linux 7.4.0-rc6 + Debian 13 + systemd，无 Android userspace。
> **实际已验证可用/不可用见 `docs/STATUS.md`；本文件是后续计划。**
> 配置细节见 `docs/SYSTEMD_DOCKER.md`，寄存器/地址见 `docs/PORTING_NOTES.md`。
>
> 状态：✅ 可用 · 🚧 有基础/部分 · ❌ 未开始 · ⬜ 只差配置/验证 · N/A 未发现
> 优先级：P0 现在做 · P1 让它“能用” · P2 体验补全 · P3 长期/大工程

## 当前可用

| 子系统 | 状态 | 备注 |
| --- | --- | --- |
| 启动 / systemd | ✅ | 标准 initramfs → `switch_root /sbin/init`，udev/journald/timesyncd |
| CPU / 内存 | ✅ | 8 核、PSCI、7.3 GiB |
| cpufreq | ✅ | 两簇：A55 500 MHz–2.0 GHz，A78 500 MHz–2.2 GHz；LUT 按板级上限裁剪 |
| 电源域 / 温度 | ✅ | scpsys 注册 DISP/MM_INFRA/MFG1/MFG2；LVTS 22 个 thermal zone |
| 触摸 / 按键 | ✅ | FocalTech FT3519T（I2C0）；VOL-DOWN + PMIC VOL-UP/POWER |
| 显示（KMS） | ✅ | `mediatek-drm` OVL0→DSC0→DSI0，`mediatekdrmfb`，1080×2400@60；`simpledrm` 回退；DCS 背光可用 |
| UFS / 存储 | ✅ | 108 GB BTRFS，2G 初始镜像首次启动在线扩到 108.9G |
| USB CDC-ECM | ✅ | systemd 单元创建 gadget，NM 管理 `usb0` |
| Wi-Fi STA | ✅ | MT6631，NetworkManager + wpa_supplicant(nl80211)，2.4/5 GHz |
| 电池 / 充电 | ✅ | MT6375，状态/容量/电压/电流/温度 |
| 硬件 RTC | ✅ | MT6685（SPMI SID 9，经 PMIF），读/设时间，关机保存 |
| Docker | ✅ | overlay2、cgroup v2、nftables/iptables、bridge/veth |
| 看门狗 / zram / NTP | ✅ | systemd 持狗 15 s；zram zstd；timesyncd |

## 关于“亮屏和 2D”

屏幕已经通过 **KMS route 2（DSC）** 点亮：`mediatek-drm` 驱动
OVL0→DSC0→DSI0，DSC 1.1 / 8 bpp / 2×540×40 slice，`mediatekdrmfb` 接管
fbcon，1080×2400@60；Orbital 跑在 KMS fbdev 上，触摸也已工作。整屏白、
控制台日志和 Orbital Dashboard 都已用摄像头在真机上确认。

背光/关屏仍走 panel 的 DCS `0x51/0x53`、`0x28/0x10`、`0x11/0x29`，
LK handover + `simpledrm` 保留为回退。90/120 Hz 暂缓：GPU 没有驱动，桌面是
纯 CPU 渲染，提高到 90/120 的收益很小；而且 DDIC 需要 FFC 命令表
（`0x60`/`0xF2`/`0xB2`/`0xB3`），试验后必须冷断电才能清掉高刷新 trim
状态。DPMS 仍受 fbdev 无 DRM master 限制。详见 `docs/STATUS.md` §3.2/§4
和 `kernel/patches/wip/README.md`。

GPU（PowerVR BXM-8-256，`drm/imagination`）是体验优化，不是亮屏前提。GPU 当前
卡在未发布的 `rogue_35.3.408.101_v1.fw`；2026-12 Mesa 已合入 device info，备选是
移植公开的 vendor DDK 25.1（见 `GPU_ORBITAL_FEASIBILITY.md` §1.8）。

## 根阻塞：时钟 / 电源域 / pinctrl

MT6855 的 `clk` 没有主线驱动；`scpsys` 和 `pinctrl` 已有**最小工作移植**
（只覆盖触摸、按键、cpufreq、DISP/MFG 等当前用到的部分）。时钟仍靠 LK 初始化 +
`clk_ignore_unused` + 原厂 DTB 运行，所以 UFS/USB/WiFi 这类 LK 已点好的路径能工作；
显示、GPU、音频、摄像头和完整 DVFS 仍需内核自己开关时钟/电源域。

downstream 代码约 6000 行（`clk-mt6855.c` 2060 行含 5 个 PLL，gate 合计 ~386 个，
`mt6855-clk.h` 576 行约 400 个 ID；scpsys 363 行、pinctrl 1360 行）。大部分是表，
且 downstream 已是 CCF 风格，属于“裁剪+适配”。

| 目标 | 范围 | 专注 | 业余 |
| --- | --- | --- | --- |
| 最小按需时钟 | 只注册目标外设用到的 clock，频率沿用 LK（fixed-rate） | 2–4 天 | 4–7 天 |
| 核心时钟树 | topckgen + apmixed + infracfg_ao + pericfg_ao + vlp + 基础 gate | 4–6 天 | 1–2 周 |
| 核心 + 外设时钟 | 加 mmsys/mdp/vcodec/cam/img/adsp | +1–2 周 | +2–3 周 |
| 完整平台 | 时钟 + scpsys + pinctrl + DT 集成 | 3–4 周 | 6–8 周 |

风险：mux parent/clock ID 错一个就可能挂死；PLL 参数要逐项核对（第一阶段别做动态调频）；
UFS/DRAM/PMIC/CONNSYS 的 gate 关错会死机；WiFi 初始化会直接写 SPMI/时钟寄存器，不能抢；
时钟节点要进 DTB，等于同时推进干净 DTS。

## 硬件 / 功能总表

### SoC 基础设施

| 硬件 / 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| CPU | ✅ | — | — | — |
| 时钟树（topckgen/infracfg/pericfg/vlp） | ❌ | 移植 `clk-mt6855`；根前置 | 高 | **P1** |
| 电源域（MFG/DISP/ISP/CAM/VCODEC） | 🚧 | 已注册 DISP/MM_INFRA/MFG1/MFG2；其余域未移植 | 高 | **P1** |
| Pinctrl + EINT（206 GPIO/226 EINT） | ✅ | `pinctrl-mt6855` 最小工作集 + paris EINT；已用于触摸/按键 | — | — |
| SPMI 控制器 | ❌ | `spmi-mtk-pmif` 加 mt6855 兼容 + 可选时钟（RTC 已绕过） | 中 | P2 |
| PMIC regulator（MT6363/6369） | 🚧 | 仅 out-of-tree `mt6369_vtp`（VTP 3.0 V）；缺通用 regulator/MFD | 中 | P2 |
| CPU DVFS / OPP | ✅ | `mediatek-cpufreq-hw` + LK LUT；两簇工作，按板级上限裁剪 | — | — |
| CPU idle / suspend | ❌ | PSCI idle + PMIC + 时钟/pinctrl | 高 | P2 |
| 温度传感器（LVTS/auxadc） | ✅ | LVTS 22 zones；`cpu_big1`/`cpu_little1`/`gpu1` 等可读 | — | — |
| SCP sensor attach | ✅ | `beryl_scp_transport` + `beryl_sensorhub` 开机自动加载，SMC release + mbox3 direct IPI + 27 传感器枚举 + IIO | — | — |
| GPU（PowerVR BXM-8-256） | ❌ | **阻塞：** Volcanic 架构，Mesa `!46720` 已合入 `bxm-8-256.h`，上游 `drm/imagination` 尚无 Volcanic KM 与公开固件（已在 `imagination/linux-firmware` 提交 issue 跟踪）；备选是移植公开 DDK 25.1 KM | 高 | P2 |

### 显示与输入

| 硬件 / 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| 控制台（KMS + fbcon） | ✅ | `mediatekdrmfb`，1080×2400@60；`simpledrm` 回退 | — | — |
| 背光 / 亮度 | ✅ | DCS `0x51/0x53`；`/sys/class/backlight/o17-38-0c-0a`；`bl_power` 真关屏 | — | — |
| KMS/DRM（mmsys/mutex/ovl/dsc/dsi） | ✅ | Route 2 DSC 60 Hz（OVL0→DSC0→DSI0，fixed-clock、无 IOMMU/CMDQ）；DPMS 未完成 | 高 | **P1** |
| DSI PHY + panel / DSC | ✅ | full reset + DSC init + encoder + 标准 PPS（`drm_dsc_config`/`dsi->dsc`）已工作 | 高 | **P1** |
| 90/120 Hz | ⏸ 暂缓 | DSC 链路/encoder 已就绪；无 GPU、纯 CPU 渲染收益小；DDIC 高刷 trim 需要冷断电复位 | 高 | P2 |
| 触摸屏 | ✅ | FocalTech FT3519T，I2C0 `0x38`，MT-B 10 槽，原生坐标（无软件校准） | — | — |
| 电源 / 音量键 | ✅ | AP `mtk-kpd`（VOL-DOWN）+ PMIC `mt6363_keys`（VOL-UP/POWER） | — | — |
| 振动马达 | ❌ | `regulator-vibrator`（DTS 有节点） | 低 | P2 |
| 闪光灯 / 手电筒 | ❌ | flashlight LED 驱动（DTS 有 `flashlight_core`） | 中 | P2 |
| 指纹（Goodix） | ❌ | 移植 `goodix-fp` | 高 | P3 |
| 霍尔 / 翻盖 | N/A? | 基础 DTS 未见（可能在 dtbo） | 低 | P3 |

### 存储与 USB

| 硬件 / 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| UFS | ✅ | — | — | — |
| SD 卡 | 🚧 | DTS 有 `mmc0/mmc1`；确认卡槽 + `sdhci-mtk` | 中 | P3 |
| USB 设备模式（ECM） | ✅ | — | — | — |
| USB gadget 扩展（ACM/RNDIS/MTP） | 🚧 | configfs + systemd 单元扩展 | 低 | P1 |
| USB Host / OTG | 🚧 | `dr_mode=otg` + MUSB dual-role/TCPC 补丁已入；启动 role 报 `none`，host 需手动切换，无可靠 ID/VBUS | 中 | **P1** |
| Type-C / PD（MT6375 TCPC） | 🚧 | `TYPEC_TCPCI_MT6375` 驱动已编译；PD/角色切换未完整验证 | 高 | P2 |
| 充电控制 / 电量计 | ✅ | 策略/校准（可选） | 低 | P2 |

### 无线、定位与红外

| 硬件 / 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| Wi-Fi STA（2.4/5 GHz） | ✅ | — | — | — |
| Wi-Fi 热点（AP） | 🚧 | 只能独立 `ap0` netdev，AP-only 可用；`wlan0` 原地 AP 失败，**不支持 STA+AP 并发** | 低 | **P0** |
| Wi-Fi P2P | 🚧 | `p2p0/p2p1` 已注册；wpa_supplicant P2P 配置 | 低 | P3 |
| 蓝牙（BR/EDR + LE） | ❌ | HCI 层（`stpbt`/`hci_mtk`）+ BT 固件；`btif_drv` 已有 | 中 | **P1** |
| GNSS | ❌ | CONNSYS GNSS 通道 + `drivers/gnss/mtk.c` 适配 | 中 | P2 |
| NFC | ❌ | `mediatek,nfc-gpio-v2`（I2C）+ 驱动/DT | 中 | P3 |
| FM | ❌ | MT6631 FM + 驱动 | 低 | P3 |
| **红外遥控** | ❌ | **SPI7 `ir,ir_spi`**；主线 `ir-spi` + rc-core；`spi-mt65xx` 加 mt6983 兼容、时钟/pinctrl、DT；用户态 `ir-ctl`/LIRC | 中 | P2 |

### 音频与影像

| 硬件 / 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| 扬声器 / 听筒 | ❌ | ASoC machine + codec；DTS 有 `richtek,rt5512` 功放（i2c6） | 高 | P2 |
| 耳机 / 麦克风 | ❌ | MT6369 `accdet` + codec | 高 | P2 |
| 蓝牙音频 | ❌ | 先打通蓝牙 | 中 | P3 |
| 主摄 / 前摄 | ❌ | imgsys/isp + sensor（DTS 有 `camera_main@10`、EEPROM、AF） | 很高 | P3 |
| 相机 EEPROM / AF | ❌ | 同上 + V4L2 media controller | 高 | P3 |

### 蜂窝

| 硬件 / 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| Modem 启动 | ❌ | md1img + remoteproc/rpmsg + CCCI | 很高 | P3 |
| SIM / 通话 / SMS | ❌ | SIM 控制器、ModemManager/oFono、音频链路 | 很高 | P3 |
| 移动数据（rmnet） | ❌ | rmnet/CCCI 数据通路 | 很高 | P3 |
| VoLTE / IMS | ❌ | 运营商 IMS 配置 | 极高 | P3 |

### 传感器

| 硬件 / 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| 加速度 / 陀螺仪 | ✅ | ST `lsm6dsvq` 经 SCP IIO 已工作（sysfs + triggered buffer + `iio-sensor-proxy`）；后续补实机旋转 `mount-matrix` 校验与 Orbital 自动旋转接入 | — | — |
| 磁力计 / 罗盘 | ✅ | QST `qmc6308`（`CONFIG_CMD` `boardid1=3`）+ 倾斜补偿 `IIO_ROT` 已工作；后续可校准 `mount-matrix` 与硬铁偏置 | — | — |
| 环境光 / 接近 | 🚧 | SI `sip1328_als` 环境光已工作；`virtual_ps` 接近传感器未接 IIO 通道 | 低 | P2 |

### 系统与软件

| 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| systemd / NetworkManager / Docker | ✅ | buildx（可选） | 低 | P3 |
| 硬件 RTC / zram / 看门狗 / NTP | ✅ | 关机保存 unit 实测 | 低 | **P0** |
| rootfs 加密（dm-crypt） | ⬜ | 内核已开；需 initramfs 解锁流程 | 中 | P2 |
| OTA / A-B 升级 | ❌ | 分区方案 + 更新脚本 | 中 | P3 |
| postmarketOS / pmaports | ❌ | 设备包、boot-deploy、标准 initramfs | 中 | P3 |
| 上游 DTS / 时钟 / 电源域 | ❌ | 见“根阻塞” | 高 | **P1** |

## 优先级

**P0（现在）**：日常稳定性、Wi-Fi AP 的限制文档化/实测、RTC 关机保存实测。
**P1（能用）**：DPMS → `clk-mt6855` + 完整 scpsys → USB OTG → 蓝牙 HCI。
**P2（体验）**：音频、传感器、GNSS、红外、GPU、90/120 Hz（无 GPU 收益小，暂缓）、NFC/FM、SD、dm-crypt。
**P3（长期）**：Modem/通话、指纹、摄像头、suspend、OTA、pmOS 集成、上游化。

> 触摸、按键、cpufreq、温度、背光、KMS 60 Hz（DSC）已经完成；90/120 暂缓
> （无 GPU），DPMS 受 fbdev 无 master 限制。红外可以继续走“LK 已开
> 时钟 + `spi-mt65xx` 最小支持”的路线；GPU/音频/摄像头/Modem 绕不开完整
> 时钟/电源域/pinctrl。

## 相关文档

- `docs/STATUS.md` — 已验证可用/不可用、构建刷机、性能实测
- `docs/TECH_DEBT.md` — 邪门方案/技术债清单（改代码前先看）
- `docs/SYSTEMD_DOCKER.md` — systemd / NetworkManager / Docker / RTC 配置
- `docs/PORTING_NOTES.md` — 寄存器、地址、LK 备注
- `docs/WIFI_L1_PROGRESS.md` — Wi-Fi 移植细节

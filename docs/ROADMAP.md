# beryl 功能路线图（目标：postmarketOS 级别）

> 当前 = mainline Linux 7.4.0-rc6 + Debian 13 + systemd，无 Android userspace。
> 配置细节见 `docs/SYSTEMD_DOCKER.md`，寄存器/地址见 `docs/PORTING_NOTES.md`。
>
> 状态：✅ 可用 · 🚧 有基础/部分 · ❌ 未开始 · ⬜ 只差配置/验证 · N/A 未发现
> 优先级：P0 现在做 · P1 让它“能用” · P2 体验补全 · P3 长期/大工程

## 当前可用

| 子系统 | 状态 | 备注 |
| --- | --- | --- |
| 启动 / systemd | ✅ | 标准 initramfs → `switch_root /sbin/init`，udev/journald/timesyncd |
| CPU / 内存 | ✅ | 8 核、PSCI、7.3 GiB |
| 显示（控制台） | ✅ | `simpledrm` + `fbcon`，1080×2400 |
| UFS / 存储 | ✅ | 108 GB ext4，在线扩容 |
| USB CDC-ECM | ✅ | systemd 单元创建 gadget，NM 管理 `usb0` |
| Wi-Fi STA | ✅ | MT6631，NetworkManager + wpa_supplicant(nl80211)，2.4/5 GHz |
| 电池 / 充电 | ✅ | MT6375，状态/容量/电压/电流/温度 |
| 硬件 RTC | ✅ | MT6685（SPMI SID 9，经 PMIF），读/设时间，关机保存 |
| Docker | ✅ | overlay2、cgroup v2、nftables/iptables、bridge/veth |
| 看门狗 / zram / NTP | ✅ | systemd 持狗 15 s；zram zstd；timesyncd |

## 关于“亮屏和 2D”

屏幕已经点亮（simpledrm/fbcon），fbdev 软件绘制就是 2D。要跑 Wayland/Phosh 还缺：
**背光 → KMS/DRM（mediatek-drm + DSI + panel）→ 触摸**。GPU（PowerVR BXM-8-256，
`drm/imagination`）是体验优化，不是亮屏前提。

## 根阻塞：时钟 / 电源域 / pinctrl

MT6855 的 `clk`、`scpsys`、`pinctrl` 都没有主线驱动。现在靠 LK 开时钟 +
`clk_ignore_unused` + 原厂 DTB 运行，所以 UFS/USB/WiFi 这类 LK 已点好的路径能工作；
显示、GPU、音频、摄像头、cpufreq、传感器都需要内核自己开关时钟/电源域。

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
| 电源域（MFG/DISP/ISP/CAM/VCODEC） | ❌ | 移植 `mt6855-scpsys` | 高 | **P1** |
| Pinctrl + EINT（206 GPIO/226 EINT） | ❌ | 移植 `pinctrl-mt6855` | 高 | **P1** |
| SPMI 控制器 | ❌ | `spmi-mtk-pmif` 加 mt6855 兼容 + 可选时钟（RTC 已绕过） | 中 | P2 |
| PMIC regulator（MT6363/6369） | 🚧 | WMT 直接写 SPMI；缺 regulator 驱动 | 中 | P2 |
| CPU DVFS / OPP | ❌ | 时钟 + OPP + `cpufreq-dt` | 高 | P2 |
| CPU idle / suspend | ❌ | PSCI idle + PMIC + 时钟/pinctrl | 高 | P2 |
| 温度传感器（LVTS/auxadc） | 🚧 | 驱动已编入，缺 DT/时钟；当前仅 battery zone | 中 | P1 |
| SCP / ADSP | ❌ | remoteproc + 固件 | 高 | P2 |
| GPU（PowerVR BXM-8-256） | ❌ | `drm/imagination` + MFG 电源域/时钟 + `rgx.fw`/`rgx.sh` | 高 | P2 |

### 显示与输入

| 硬件 / 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| 控制台（simpledrm + fbcon） | ✅ | — | — | — |
| 背光 / 亮度 | ❌ | `mtk-leds`/PWM 驱动 + DT | 中 | **P0** |
| KMS/DRM（mmsys/mutex/ovl/rdma） | ❌ | 移植 `mediatek-drm` | 高 | **P1** |
| DSI PHY + panel | ❌ | `phy-mtk-mipi-dsi` + `o17_38_0c_0a` panel 驱动 | 高 | **P1** |
| 触摸屏 | ❌ | FocalTech `ft3519t`（总线待确认）+ INT/RST + pinctrl | 中 | **P1** |
| 电源 / 音量键 | ❌ | `gpio-keys` + pinctrl/EINT | 中 | **P1** |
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
| USB Host / OTG | ❌ | MUSB `dr_mode=otg` + ID/VBUS + 角色切换 | 中 | **P1** |
| Type-C / PD（MT6375 TCPC） | ❌ | 移植 TCPC 驱动 + DT | 高 | P2 |
| 充电控制 / 电量计 | ✅ | 策略/校准（可选） | 低 | P2 |

### 无线、定位与红外

| 硬件 / 功能 | 状态 | 还需要什么 | 难度 | 优先级 |
| --- | --- | --- | --- | --- |
| Wi-Fi STA（2.4/5 GHz） | ✅ | — | — | — |
| Wi-Fi 热点（AP） | 🚧 | `nmcli device wifi hotspot` + DHCP/NAT 实测 | 低 | **P0** |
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
| 加速度 / 陀螺仪 | ❌ | 从 dtbo 确认型号；i2c + pinctrl + 主线驱动 | 中 | P2 |
| 磁力计 | ❌ | 同上 | 中 | P2 |
| 接近 / 环境光 | ❌ | 同上 | 中 | P2 |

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

**P0（现在）**：背光、电源/音量键、Wi-Fi 热点实测、RTC 关机保存实测、温度传感器。
**P1（能用）**：时钟/电源域/pinctrl 最小驱动 → 触摸 + KMS/panel + 背光 → USB OTG + gadget 扩展 → 蓝牙 HCI。
**P2（体验）**：音频、传感器、GNSS、红外、GPU、NFC/FM、SD、dm-crypt。
**P3（长期）**：Modem/通话、指纹、摄像头、suspend/cpufreq、OTA、pmOS 集成、上游化。

> 背光、触摸、按键、红外可以先尝试“LK 已开时钟 + 最小 pinctrl/直接寄存器”先打通；
> KMS/GPU/音频/摄像头/Modem 绕不开时钟/电源域/pinctrl。

## 相关文档

- `docs/TECH_DEBT.md` — 邪门方案/技术债清单（改代码前先看）
- `docs/SYSTEMD_DOCKER.md` — systemd / NetworkManager / Docker / RTC 配置
- `docs/PORTING_NOTES.md` — 寄存器、地址、LK 备注
- `docs/WIFI_L1_PROGRESS.md` — Wi-Fi 移植细节

# 技术债 / 邪门方案清单（开发须知）

> 目的：把“能跑但不正规”的适配集中记录，避免下一步开发（时钟树、KMS、音频、Modem）
> 或换机器重build时踩坑。每项给出位置、原因、风险和正规替代方案。
>
> 🔴 载荷型：现在去掉会挂/无法启动，动之前必须理解
> 🟡 权宜：能用，但应被正规驱动替代
> 🟢 包装/环境：不影响设计，换环境时注意

## 1. 启动与内核补丁

| 项 | 位置 | 为什么 | 风险 | 正规做法 |
| --- | --- | --- | --- | --- |
| 🔴 原厂 DTB 启动 | `prebuilt/vendor_boot-mainline.img`（由 scratch 的 stock DTB 打包，不在仓库） | 与 LK/DTBO、简单 framebuffer、预留内存完全匹配 | DT 不可维护；改外设要改反编译 DTS | 完成 `mt6855.dtsi` + board DTS，自建 vendor_boot |
| 🔴 framebuffer `nomap` 硬编码 | `0001-...patch` → `arch/arm64/mm/init.c`：`0xfe0c0000 + 0x01f30000` | LK 的 video-mode framebuffer 与 memblock 冲突，`simpledrm` 需要 `ioremap_wc` | 地址/尺寸写死；换面板或 LK 版本会错 | 正确 `reserved-memory` + DRM/KMS |
| 🔴 UFS initcall 黑名单绕过 | `0001` → `init/main.c`：对 `ufshcd_core_init` 特判返回 false | 原厂 cmdline 带 `initcall_blacklist=ufshcd_core_init`，UFS 起不来 | 字符串特判很脆 | 改 cmdline/bootconfig，去掉黑名单 |
| 🔴 USB T-PHY 魔数序列 | `0001` → `phy-mtk-tphy.c`：`P2C_FORCE_VBUSVALID`/`SUSPENDM`/DTM1 位 | MT6855 手机产品需要该唤醒序列，否则 MUSB 枚举失败 | 魔数与 downstream 绑定 | 正确的 OTG/PHY 支持（含 TCPC） |
| 🟡 musb 调试打印 | `0001` → `musb_gadget.c` 的 `dev_info` | 调试残留 | 仅日志噪音 | 删除 |
| 🔴 i2c 时钟缺失兜底 | `0002` → `i2c-mt65xx.c`：无 main clock 时假设 26 MHz，并加 mt6983 兼容 | 没有 MT6855 时钟驱动，i2c 必须能 probe（电池依赖） | 频率假设；总线速率可能不准 | `clk-mt6855` 后去掉兜底 |
| 🔴 I2C0 gate 直接写 CLR 寄存器 | `0013-i2c-mt65xx-enable-i2c0-clocks.patch` | MT6855 的 I2C0 gate 在 IMP1，且 MTK SET 寄存器是“关”、CLR 是“开”；没有 clk 驱动 | 硬编码 topckgen/PERAO0 地址；与未来 clk 驱动冲突 | `clk-mt6855` gate provider + DT `clocks` |
| 🔴 `clk_ignore_unused pd_ignore_unused` | vendor_boot cmdline（`scripts/pack_mainline_images.py`） | 没有 clock/scpsys 驱动，靠 LK 开的时钟 | 掩盖时钟/电源域问题；功耗无法管理 | 时钟/电源域驱动就绪后移除 |
| 🟡 536 个 `=m` 未构建模块 | `kernel/configs/mt6855_beryl_defconfig` | defconfig 继承了大量选项 | 设备上并不存在这些 .ko，容易误判 | 用 `localmodconfig` 或裁剪成“只留 =y + 明确模块” |
| 🟡 `firmware_class.path=/vendor/firmware` | 原厂 cmdline | Android 固件布局（WiFi/RTC NVRAM） | 非标准路径 | 迁到 `/lib/firmware` + 打包 |
| 🟡 `wlandrv.oemcountry=common` / `wlan_drv_gen4m.hwc=CN` | 原厂 cmdline | 厂商驱动参数 | 隐式行为 | 模块参数/DT |
| 🟡 `CONFIG_LOCALVERSION_AUTO=y` + dirty 树 | defconfig / 构建 | 版本字符串 `7.4.0-rc6-<sha>-dirty` | 模块路径依赖该字符串 | 固定 `CONFIG_LOCALVERSION` |
| 🟢 空 cpio ramdisk 片段 | `scripts/pack_mainline_images.py` | 避免 LK 追加 init_boot 时 LZ4 流拼接损坏 | 打包技巧 | 保持，或改用未压缩 ramdisk |
| 🟢 MTK boot header v4 + DT table wrap | `scripts/mkbootimg.py` / pack | Android bootimage 格式 | 打包细节 | 保持 |

## 2. Wi-Fi / CONNSYS（最大的载荷型 hack）

| 项 | 位置 | 为什么 | 风险 | 正规做法 |
| --- | --- | --- | --- | --- |
| 🔴 WMT 直写 SPMI/MTCMOS/LDO/时钟/复位/EMI/ROM patch | `drivers/wmt_drv/common_main/platform/mt6835.c` | 没有 mainline 的 SPMI 控制器、regulator、clock、reset 驱动 | 与内核框架抢资源；时序脆弱；改时钟驱动可能冲突 | SPMI controller + MT6685 MFD + regulator/clock/reset 驱动，再重构 WMT |
| 🔴 `mtk_wifi_shim` 全是 no-op 桩 | `drivers/mtk_wifi_shim/` | 满足 Android-only 符号引用 | 掩盖真实依赖 | 上游化驱动，删除桩 |
| 🟡 vendor 模块构建参数 | `scripts/build_wifi_modules.sh`：`MTK_ANDROID_WMT=y`、`/work` 路径、`-fno-stack-protector`、手工 symvers | vendor Kbuild 只认这套 | 非标准、难维护 | 上游化/重写 Kbuild |
| 🟡 `auto_power_on=1` | WLAN 模块参数 | 没有 userspace `wmt_loader` | 驱动职责过多 | 正规 power sequence |
| 🟡 NVRAM/RAM code/ROM patch 来自 `/vendor/firmware` | `prebuilt/firmware/`（gitignored） | 板级校准/固件 | 新机器缺二进制就没有 WiFi | 文档化提取脚本 + firmware 包 |
| 🟡 `wlan_6855_axi.ko` 改名 `wlan_drv_gen4m_6855.ko` | `build_wifi_modules.sh` | 部署名与 kbuild 名不同 | 容易混淆 | 统一命名 |

## 3. RTC / 看门狗 / 重启

| 项 | 位置 | 为什么 | 风险 | 正规做法 |
| --- | --- | --- | --- | --- |
| 🟡 RTC 直接 PMIF 字节事务 | `drivers/mt6685_rtc/`：硬编码 SID 9、base `0x580`、PMIF `0x1c804000` | 没有 MT6855 SPMI 控制器 | 依赖 `wmt_drv` 已初始化 PMIF；无 alarm；与 WMT 共用硬件 | SPMI controller + MT6685 MFD + 完整 RTC 驱动 |
| 🟡 `softdep mt6685_rtc pre: wmt_drv` | `/etc/modprobe.d/beryl-rtc.conf` | RTC 的 PMIF 访问依赖 WMT 先初始化 | 顺序脆弱 | SPMI 控制器后去掉 |
| 🟡 RTC 模块 probe 时回拨系统时间 | 内核 `rtc_hctosys` + 模块加载 | 没有早期 RTC | 日志/时间跳变（实测跳到 2010） | 早期 RTC 或让 timesyncd 处理 |
| 🔴 initramfs 不能持有 `/dev/watchdog` | `rootfs/initramfs/init` | 否则 systemd 无法接管 | 曾出现 `busybox watchdog -T 60` 占狗 | 保持：正常路径不碰看门狗 |
| 🟢 `WATCHDOG_SYSFS=y` + `RuntimeWatchdogSec=15` | config / drop-in | systemd 通过 sysfs 枚举 watchdog；mtk-wdt 上限 31 s | 15 s 是安全值 | 保持 |
| 🟡 `/dev/mem` 写 TOPRGU 进 fastboot | `usr/local/bin/reboot-fastboot`：`0x1c007024 |= 3` | 这台 LK 不认 misc 的 `boot-bootloader` | 依赖 `/dev/mem`/STRICT_DEVMEM；很“硬件” | `syscon-reboot-mode`/reboot-mode 驱动 + 标准 reboot 命令 |

## 4. rootfs / systemd / Docker

| 项 | 位置 | 为什么 | 风险 | 正规做法 |
| --- | --- | --- | --- | --- |
| 🟢 删除 `/.dockerenv` | `rootfs/debian13/build_debian.sh` | Docker 导出残留会让 systemd 误判为容器（getty 抢 VT、zram-generator 跳过） | 忘删就复现旧 bug | 保持 |
| 🟢 mask `console-getty` | rootfs image | 与 `getty@tty1` 抢同一 VT | 无害 | 根因修好后可去掉 |
| 🟡 NM udev 规则覆盖 `NM_UNMANAGED` | `/etc/udev/rules.d/99-beryl-usb0.rules` | NM 默认把 USB gadget 网卡标 unmanaged | 依赖规则顺序 | 上游规则或明确 NM 配置 |
| 🟡 trixie 无 docker CLI，装静态 27.5.1 | `scripts/fetch_docker_cli.sh` | Debian 13 `docker.io` 不带 CLI | 版本漂移 | 固定版本/等 Debian 打包 |
| 🟡 `beryl-hwclock` 用 busybox hwclock | unit | trixie 没有 `util-linux-extra`（hwclock） | busybox 语义/选项不同 | 若可用则换 util-linux |
| 🟡 `udhcpd` + NM 静态 usb0 | units | USB 救援链路要固定 IP/DHCP | 两个网络管理组件 | NM shared/dnsmasq 单一路径 |
| 🟢 `beryl-console` 直写 `/dev/tty0` | unit | 开机仪表盘 | 会覆盖 getty 首屏 | plymouth/motd |
| 🟢 `fakeprop.c` 未使用 | `rootfs/debian13/fakeprop.c` | 历史 userspace WMT 的 LD_PRELOAD | 死代码 | 删除（或移到历史文档） |

## 5. 构建与可复现性（最需要补的）

| 项 | 位置 | 为什么 | 风险 | 正规做法 |
| --- | --- | --- | --- | --- |
| 🔴 **内核树是手工打补丁的** | Docker volume `mt6855-linux-src`：工作区有 6 个修改 + 2 个未跟踪 DTS | 历史搭建方式；`scripts/build_kernel.sh` 只覆盖 `.config` | 换机器/删 volume 后 build 出的内核不带 framebuffer/TPHY/i2c/UFS 补丁，直接不能启动 | 已提供 `scripts/prepare_kernel_tree.sh`（clone base → apply patch → 复制 DTS）；`build_kernel.sh` 现在有 preflight 检查 |
| 🔴 vendor_boot/DTB 不在构建链里 | `scripts/pack_mainline_images.py` 硬编码 `~/.gemini/.../scratch`，用预生成的 stock DTB | 原厂 DTB 是反编译+手工改的 | 无法从仓库重建 vendor_boot | 把 DTS 纳入仓库构建，生成 DTB 后打包 |
| 🟡 固件二进制不在仓库 | `prebuilt/firmware/`（gitignored） | 版权/体积 | 新环境没有 WiFi 固件 | 记录提取脚本与来源（已有 nvram 提取） |
| 🟢 `docker cp` 代替 `cp` | `build_kernel.sh` | macOS bind mount 拷贝大文件会失败 | 环境特定 | 保持 |
| 🟢 chroot + `SYSTEMD_OFFLINE=1` | `build_debian.sh` | 容器内离线 enable unit | 环境特定 | 保持 |
| 🟢 只构建 out-of-tree 模块 | 构建脚本 | in-tree 的 536 个 `=m` 没建 | 与第 1 节“未构建模块”呼应 | 裁剪 config |

## 6. 新开发者必读清单

1. **不要删** `clk_ignore_unused`/`pd_ignore_unused`，直到 clk/scpsys 驱动就绪。
2. **不要 gate** UFS/DRAM/PMIC/CONNSYS/PMIF 相关时钟；否则直接死机（可 fastboot 恢复）。
3. **initramfs 正常路径不要碰** `/dev/watchdog`；systemd 必须能拿到它。
4. **不要把 `usb0` 交给 NM 之外的组件**；否则 USB SSH 会断。
5. 改内核后**重编 out-of-tree 模块**（WiFi/电池/RTC），并确认 vermagic 一致。
6. 刷 `userdata` 会清数据；WiFi profile 要在镜像里 bake 好。
7. 只刷 `boot_a`/`vendor_boot_a`/`dtbo_a`/`init_boot_a`/`userdata`；**永远不要碰** `lk_a`/`lk_b`/`preloader*`/`vbmeta`。
8. 换机器/重建 volume 时，先跑 `scripts/prepare_kernel_tree.sh`（`build_kernel.sh` 会 preflight 检查，缺补丁会直接报错）。
9. 改 rootfs 时保留 `rm /.dockerenv`、udev 规则、gadget 单元，否则 systemd/网络会退化。
10. **DTB 不随 `boot_a` 更新**：改触摸/按键/cpufreq 等 DT 配置后，必须用
    `scripts/dtb/build-flashables.sh` 重建并刷 `vendor_boot_a`/`dtbo_a`。
11. 触摸依赖 MT6369 VTP（`mt6369_vtp`）和 WMT 初始化的 PMIF；不要单独卸载
    `wmt_drv`，也不要删 `softdep`。
12. **不要**为了背光强制开 DISP/DSI gate；已实测会破坏 LK 的 live 画面。
13. 显示仍是 `simpledrm`；关屏用 `beryl-screen off`，不要期待
    `/sys/class/backlight`。

## 7. 触摸 / 按键 / cpufreq / scpsys（2026-12-11）

| 项 | 位置 | 为什么 | 风险 | 正规做法 |
| --- | --- | --- | --- | --- |
| 🟡 MT6369 VTP regulator 走 PMIF | `drivers/mt6369_vtp/`：SPMI SID 5，EN `0x1c15`，VOSEL `0x1da5`，3.0 V | 没有 mainline SPMI/regulator；触摸 `vtouch-supply` 需要 3.0 V | 依赖 `wmt_drv` 先初始化 PMIF；always-on，不能调压 | SPMI controller + MT6369 MFD/regulator |
| 🟡 MT6363 按键 25 ms 轮询 | `drivers/mt6363_keys/`：PMIF SID 4，TOPSTATUS `0x1e` | vendor 的 PMIC 按键是 IRQ 驱动（release_irq）；mainline 没有 MT6363 key 驱动 | 轮询唤醒；极短按可能丢；debounce 固定 | MT6363 MFD + key IRQ 驱动 |
| 🟡 `softdep ... pre: wmt_drv` | `mt6363_keys`/`mt6369_vtp`/`mt6685_rtc` | PMIF 由 WMT 初始化 | 加载顺序脆弱 | SPMI controller 后去掉 |
| 🟡 触摸 X 轴板级校准 | `focaltech,x-max = <1057>` + 驱动 `ft3519_cal_x()` | 传感器有效 X 约 1057，panel 是 1080；不拉伸边缘不可用 | 板级常量；Y 未校准；换屏需重测 | panel geometry / DT 校准；必要时用户态校准 |
| 🟡 Shared GPIO proxy | defconfig `CONFIG_GPIO_SHARED_PROXY=y` | vendor `focaltech,reset-gpio` 和标准 `reset-gpios` 同时占用 GPIO3/22；panel `led-en-gpios` 也参与 | 双占用被 proxy 掩盖；行为依赖 vendor 属性 | 干净 DT，单一 owner；修 panel/touch pinctrl |
| 🟡 软件关屏 | `rootfs/debian13/usr/local/sbin/beryl-screen` | 没有 panel/backlight；只能清 framebuffer + 解绑 fbcon | 不是面板断电；其他写屏会复现；无亮度 | panel/backlight + KMS |
| 🟡 USB role 启动报 `none` | `0017/0018` + `fragments/usb-otg` | MUSB glue 只设 PHY，没有真正设 role switch；Android 语义与 mainline 不同 | host 需手动切；role 状态不可信 | TCPC/OTG 完整驱动 + 标准 role switch |
| 🔴 运行时 DTB 由重建 dtbo/vendor_boot 提供 | `scripts/dtb/` | stock dtbo 是 MTK 签名表；重建后 unsigned，依赖 LK-patched unlock | dtbo 错会 bootloop；必须保留 stock 备份 | 干净 DTS + 标准 boot flow |
| 🔴 不要强制开 DISP/DSI gate | `kernel/patches/wip/0003-...-enable-disp-gates.patch` | 曾为背光尝试直接开 gate | 会把 LK 的 live DSI 画面打成绿色条纹，甚至硬挂 | 等 DSC/KMS；不要用于生产 |
| 🟡 `=m` 模块噪声仍在 | `kernel/configs/mt6855_beryl_defconfig` | 继承 base 配置 | 设备上没有这些 .ko，容易误判 | `localmodconfig` / 裁剪 |

## 8. 退出条件（什么时候可以删掉这些 hack）

| 前置里程碑 | 可以移除 |
| --- | --- |
| `clk-mt6855` 核心时钟树 | `clk_ignore_unused`、i2c 26 MHz 兜底、I2C0 CLR gate 直写 |
| `mt6855-scpsys` 完整域 | `pd_ignore_unused`、部分直写电源域 |
| SPMI controller + MT6685/6369 MFD | RTC 的 PMIF 直写与 `softdep`、`mt6369_vtp`、WMT 的部分 SPMI 直写 |
| MT6363 MFD + key IRQ | `mt6363_keys` 轮询与 `softdep` |
| 干净 DTS + vendor_boot 构建 | 原厂 DTB、framebuffer `nomap` 硬编码（改 DRM）、shared GPIO proxy |
| `mediatek-drm` + panel + DSC | `simpledrm` 依赖、`nomap` 保留区、软件关屏、触摸 x-max 校准 |
| TCPC/OTG 驱动 | T-PHY 魔数序列、MUSB role 兜底（改为标准 OTG） |
| syscon-reboot-mode 驱动 | `/dev/mem` 写 TOPRGU |
| 上游化 WiFi/BT 驱动 | `mtk_wifi_shim`、vendor Kbuild 参数、改名部署 |

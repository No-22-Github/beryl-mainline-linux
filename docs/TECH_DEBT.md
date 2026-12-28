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
| 🔴 原厂 DTB 启动 | `kernel/dts/stock_mt6855_beryl_simplefb.dts` + `scripts/dtb`（clean DTS 仍未接管） | 与 LK/DTBO、简单 framebuffer、预留内存完全匹配 | DT 不可维护；改外设要改反编译 DTS | 完成 `mt6855.dtsi` + board DTS，自建 vendor_boot |
| 🔴 framebuffer `nomap` 硬编码 | `0001` + `0048` → `arch/arm64/mm/init.c`，匹配 MT6855/beryl 与 chosen 下 simple-framebuffer 的 `0xfe0c0000 + 0x01f30000` | LK 的 video-mode framebuffer 与 memblock 冲突，`simpledrm` 需要 `ioremap_wc` | 地址/尺寸写死；换面板或 LK 版本会错 | 正确 `reserved-memory` + DRM/KMS |
| 🔴 UFS initcall 黑名单绕过 | `0001` + `0048` → `init/main.c`，只在 MT6855/beryl 解析黑名单时跳过 `ufshcd_core_init` | LK 自带的 cmdline 含 `initcall_blacklist=ufshcd_core_init`，UFS 起不来 | 原厂 DT 根节点只标 SoC，同 SoC 上仍会跳过该项 | 改 LK/替换 bootloader，去掉黑名单 |
| 🔴 USB T-PHY 魔数序列 | `0001` → `phy-mtk-tphy.c`：`P2C_FORCE_VBUSVALID`/`SUSPENDM`/DTM1 位 | MT6855 手机产品需要该唤醒序列，否则 MUSB 枚举失败 | 魔数与 downstream 绑定；已按 board compatible gate，不再影响其他 SoC | 正确的 OTG/PHY 支持（含 TCPC） |
| 🔴 i2c 时钟缺失兜底 | `0002` → `i2c-mt65xx.c`：无 main/dma clock 时假设 26 MHz，并加 mt6983 兼容 | 没有 MT6855 时钟驱动，i2c 必须能 probe（电池依赖） | 频率假设；总线速率可能不准；已 gate 到 MT6855 | `clk-mt6855` 后去掉兜底 |
| 🔴 I2C0 gate 直接写 CLR 寄存器 | `0013-i2c-mt65xx-enable-i2c0-clocks.patch` | MT6855 的 I2C0 gate 在 IMP1，且 MTK SET 寄存器是“关”、CLR 是“开”；没有 clk 驱动 | 硬编码 topckgen/PERAO0 地址；与未来 clk 驱动冲突 | `clk-mt6855` gate provider + DT `clocks` |
| 🔴 `clk_ignore_unused pd_ignore_unused` | vendor_boot cmdline（`scripts/dtb/build-flashables.sh`） | 没有 clock/scpsys 驱动，靠 LK 开的时钟 | 掩盖时钟/电源域问题；功耗无法管理 | 时钟/电源域驱动就绪后移除 |
| 🟡 `fw_devlink=permissive` | vendor_boot cmdline（`scripts/dtb/build-flashables.sh`） | DTS 引用的 clock provider（topckgen/infracfg/mmsys）没有 mainline 驱动，默认 `fw_devlink=on` 把所有 consumer 卡在 10 s deferred-probe 超时；实测 i2c 控制器 1.5 s 才 probe、WMT/PMIC 顺延到 12 s+ | 掩盖真实的 supplier 依赖，probe 顺序不再由 fw_devlink 保证 | `clk-mt6855` + 完整时钟/电源域驱动后去掉 |
| 🟡 `firmware_class.path=/vendor/firmware` | 原厂 cmdline | Android 固件布局（WiFi/RTC NVRAM） | 非标准路径 | 迁到 `/lib/firmware` + 打包 |
| 🟡 `wlandrv.oemcountry=common` / `wlan_drv_gen4m.hwc=CN` | 原厂 cmdline | 厂商驱动参数 | 隐式行为 | 模块参数/DT |
| 🟢 空 cpio ramdisk 片段 | `scripts/dtb/build-flashables.sh` | 避免 LK 追加 init_boot 时 LZ4 流拼接损坏 | 打包技巧 | 保持，或改用未压缩 ramdisk |
| 🟢 MTK boot header v4 + DT table wrap | `scripts/mkbootimg.py` / `scripts/dtb/build-flashables.sh` | Android bootimage 格式 | 打包细节 | 保持 |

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
| 🟡 RTC 直接 PMIF 字节事务 | `drivers/mt6685_rtc/`：硬编码 SID 9、base `0x580`、PMIF `0x1c804000` | 没有 MT6855 SPMI 控制器 | 依赖 `beryl_pmif` 仲裁 SWINF2；无 alarm；与 WMT 共用硬件 | SPMI controller + MT6685 MFD + 完整 RTC 驱动 |
| 🟡 `softdep mt6685_rtc pre: beryl_pmif` | `/etc/modprobe.d/beryl-rtc.conf` | RTC 的 PMIF 访问依赖共享 SWINF2 仲裁层先就绪 | 仍有模块顺序依赖（depmod + softdep） | SPMI 控制器后去掉 |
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
| 🟡 userdata = BTRFS；Docker overlay2 on btrfs | `rootfs/initramfs/init` 双模、`build_debian.sh` `FS=btrfs`、`beryl-resize`、`daemon.json` | BTRFS 已迁移并验证；Docker 仍用 overlay2，官方推荐 backing 是 ext4/xfs，BTRFS 上可用但非官方支持 | fastboot 37 不能刷 userdata（AVB footer 读分区失败），必须用 platform-tools 34；overlay2 在 BTRFS 上的长期稳定性未大规模验证 | 优先保持 `prebuilt/tools/fastboot`；Docker 数据可改放 ext4 loop 继续 overlay2，或切 Docker btrfs driver（需独立 Btrfs 块设备）；ext4 回退镜像保留 |

## 5. 构建与可复现性（最需要补的）

| 项 | 位置 | 为什么 | 风险 | 正规做法 |
| --- | --- | --- | --- | --- |
| 🔴 **内核树是手工打补丁的** | Docker volume `mt6855-linux-src`：`prepare_kernel_tree.sh` 应用 `kernel/patches/*.patch` 为工作区修改 | 工作区补丁便于整套 reset/reapply，但树本身不提交 | 换机器/删 volume 后 build 出的内核不带补丁，直接不能启动 | 已提供 `prepare_kernel_tree.sh`（clone base → apply patch → 复制 DTS/defconfig）；`build_kernel.sh` 有 preflight 检查 |
| 🟡 运行 DTB 仍由 stock DTS + fragments 生成 | `scripts/dtb` + `kernel/dts/stock_mt6855_beryl_simplefb.dts` | 原厂 DTB 是反编译+手工改的；clean `mt6855.dtsi` 还没覆盖全部节点 | 两套 DTS 会漂移；改外设要同步 fragments | 把 stock DTS 纳入内核树，逐步用 `mt6855.dtsi` + board DTS 接管 |
| 🟡 固件二进制不在仓库 | `prebuilt/firmware/`（gitignored） | 版权/体积 | 新环境没有 WiFi 固件 | 记录提取脚本与来源（已有 nvram 提取） |
| 🟢 `docker cp` 代替 `cp` | `build_kernel.sh` | macOS bind mount 拷贝大文件会失败 | 环境特定 | 保持 |
| 🟢 chroot + `SYSTEMD_OFFLINE=1` | `build_debian.sh` | 容器内离线 enable unit | 环境特定 | 保持 |
| 🟢 只构建 out-of-tree 模块 | 构建脚本 | defconfig 是 curated savedefconfig（约 620 行；display 选项内置，只剩 `DRM_POWERVR=m` 及选中的 helper 模块）；显式保留 `INET/UNIX/IPV6` 和 LVTS 热区栈 | 不要用 `make savedefconfig` 自动回写，否则这些符号会被丢掉 | 保持 |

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
    `scripts/dtb/build-flashables.sh` 重建并刷 `vendor_boot_a`/`dtbo_a`；
    背光还要先跑 `scripts/dtb/build-backlight.sh`（dsi0 时钟桩）。
11. 触摸依赖 MT6369 VTP（`mt6369_vtp`）和共享 `beryl_pmif` 仲裁的 SWINF2；
    不要单独卸载 `beryl_pmif`，也不要删 `softdep`。`wmt_drv` 已不再是
    PMIF 依赖。
12. **不要**为了背光强制开 DISP/DSI gate；已实测会破坏 LK 的 live 画面。
    背光走 VM command/DSI_START，不需要开 gate。
13. 显示主路径是 KMS route 2（DSC，60 Hz）；`simpledrm` 仍注册为 fb1 回退。
    背光/关屏用 `/sys/class/backlight/o17-38-0c-0a` 的 `brightness`/`bl_power`，
    `beryl-screen` 软件黑屏是兜底。
14. 背光依赖 LK 的 DSI video stream 和 `fragments-base/backlight` 的 dsi0
    时钟桩；不要在 KMS 配置里给 dsi0 加 `xiaomi,lk-handover`，也不要重新
    打开 `dispsys_config`。

## 7. 触摸 / 按键 / cpufreq / scpsys / 背光（2026-12-11）

| 项 | 位置 | 为什么 | 风险 | 正规做法 |
| --- | --- | --- | --- | --- |
| 🟡 MT6369 VTP regulator 走 PMIF | `drivers/mt6369_vtp/`：SPMI SID 5，EN `0x1c15`，VOSEL `0x1da5`，3.0 V | 没有 mainline SPMI/regulator；触摸 `vtouch-supply` 需要 3.0 V | 依赖 `beryl_pmif` 仲裁 SWINF2；always-on，不能调压 | SPMI controller + MT6369 MFD/regulator |
| 🟡 MT6369 VMCH/VMC regulator + MSDC1 时钟桩 | `drivers/mt6369_sdcard/`（SID 5：VMCH `0x1c95`/`0x1da9`/清 `0x1ca3` EINT、VMC `0x1ca4`/`0x1dad`）+ `kernel/dts/fragments/sdcard/dts.fragment`（`mediatek,mt8183-mmc` + 192 MHz/136.5 MHz fixed-clock） | 没有 mainline SPMI/MT6369 regulator 和 `clk-mt6855`；复用 LK 放开的 `PERAO1` bit5/6 与 384 MHz `MSDCPLL`（`/2 = 192 MHz`） | 依赖 `beryl_pmif` 与 LK 保持 MSDCPLL/PERAO1 开启；清除 VMCH 硬件 EINT 改为由 `mmc_core` + GPIO14 `cd-gpios` 控制断电 | SPMI controller + MT6369 MFD/regulator 与 `clk-mt6855` 就绪后替换 |
| 🟡 `beryl-osk-trigger` 60 ms `/dev/fb0` 哨兵重绘 | `tools/beryl-osk-trigger/beryl-osk-trigger.c` | `clear`（`\033[3J`）触发内核 `fbcon_clear_margins()` 涂黑键盘区，Buffyboard 无感知；轮询 5 个背景像素检出纯黑后发 `SIGUSR1` 重绘 | Buffyboard 运行时每 60 ms 轻度唤醒（收起时 1.5 s）；依赖非纯黑键盘主题底色（如 `adwaita-dark` `0xff242424`） | 上游 Buffyboard 或 Wayland/DRM 合成器原生处理 |
| 🟡 MT6363 按键 25 ms 轮询 | `drivers/mt6363_keys/`：PMIF SID 4，读 TOPSTATUS `0x1e`，电源键跳变和空闲每秒检查 `0x91b`，只写 1 清除已置位的 bit 0/3 | 无 MT6363 IRQ 驱动，仅读电平会留下实体键中断，见 [复位记录](BERYL_SCREEN_RESET.md) | 极短按可能无 evdev 事件，W1C 禁止读改写，不能和 IRQ 驱动同时清除 | MT6363 MFD 接管 PSC 中断及确认后删除轮询和清除逻辑 |
| 🟡 `softdep ... pre: beryl_pmif` | `mt6363_keys`/`mt6369_vtp`/`mt6369_sdcard`/`mt6685_rtc` | SWINF2 由共享 `beryl_pmif` 仲裁 | 仍有模块顺序依赖（depmod + softdep） | 真正的 SPMI controller 就绪后去掉 |
| 🟡 `beryl_pmif` 共享 SWINF2 仲裁层 | `drivers/beryl_pmif/`：全局 spinlock + 裸 PMIF 寄存器；`wmt_drv` 仍单独 ioremap `PMIF_SPMI_M` 0x000–0x1ff | 主线没有 MT6855 SPMI controller，四个模块共用同一 SWINF2 通道 | 仍是裸寄存器访问；锁内忙等最坏 ~12 ms；与未来 `spmi-mtk-pmif` 争用风险 | `spmi-mtk-pmif` 加 MT6855 compatible + MT6363 MFD/regulator 就绪后，删除 `beryl_pmif` 及所有 softdep |
| 🟢 触摸坐标不校准 | 驱动 `focaltech-ft3519.c` + `fragments/touch` | 原先 `focaltech,x-max = <1057>` 把有效宽度拉伸到 1080；实测自然坐标更准，已删除校准和 DT 属性 | 边缘可能有 1–2% 的控制器/面板几何差异 | 保持自然坐标；若换屏再按 panel geometry 校准 |
| 🟡 Shared GPIO proxy | defconfig `CONFIG_GPIO_SHARED_PROXY=y` | vendor `focaltech,reset-gpio` 和标准 `reset-gpios` 同时占用 GPIO3/22；panel `led-en-gpios` 也参与 | 双占用被 proxy 掩盖；行为依赖 vendor 属性 | 干净 DT，单一 owner；修 panel/touch pinctrl |
| 🟡 背光走 LK DSI handover | `kernel/patches/0022–0024` + `fragments-base/backlight` + `fragments/backlight-panel` | 没有 DSC；复用 LK 的 video stream 和 DSI VM command engine 发 DCS `0x51/0x53`、`0x28/0x10/0x11/0x29` | VM engine/0x10 sleep 时序未文档化；DPMS 不可用；依赖 LK 的 DSI 初始化 | KMS route 2 DSC 已可用（60 Hz）；DPMS 后再换成标准 panel/backlight |
| 🟡 KMS DSC 的 fixed-clock / 无 IOMMU / 无 CMDQ | `kernel/patches/0026–0039` + `scripts/dtb/build-kms.sh` | 没有 clk/scpsys/IOMMU/CMDQ 驱动；用 435 MHz fixed-clock 桩、删除 `iommus`/`power-domains`/`mboxes`，DMA 地址按物理地址走 | 时钟频率不是实际 DVFS；M4U 若仍在翻译会花屏/黑屏；没有 CMDQ 只能 CPU 写寄存器 | `clk-mt6855`、scpsys、MT6855 IOMMU、GCE 驱动就绪后逐项替换 |
| 🟡 DSI cold-init + PLL 原子上下文延迟 | `kernel/patches/0031`（stop/reset/cmd mode + 有界 IRQ）、`0022`（`mt6855_mipi_tx_delay()`） | fbcon takeover 在 preempt-disabled 上下文里触发第一次 modeset，`usleep_range` 会报 `scheduling while atomic` | 只有 MT6855 PLL 路径用 busy-wait；正常 process 上下文仍 sleep | 等 fbcon/DRM 初始化顺序或 `prepare_prev_first` 路径稳定后去掉 |
| 🟢 DCS 回读 debugfs | `kernel/patches/0033` → `/sys/kernel/debug/o17-panel/dcs_read` | 软件抓屏只能证明 fb 内容，不能证明 DDIC 收到；回读 `0x0A/0x0B/0x0C/0x52/0x54` 可验证链路 | 回读会短暂停 stream 切 cmd mode，可能闪一下 | 保留为 debug 工具，量产后可移除 |
| 🟡 KMS 下 DCS 写走 VM command engine | `kernel/patches/0034` → `mtk_dsi_host_transfer()`：`dsi->enabled` 时写命令走 `mtk_dsi_vm_cmd_write()`，保存/恢复 `DSI_INTEN` | 普通 cmd 路径会 `stop`/`switch_to_cmd_mode`/重启视频流，亮度滑条每写一次都闪；VM 引擎在 VFP 注入命令 | VM 引擎只支持写；读仍走 cmd 路径（debugfs 会短暂停流）；`INTEN` 必须恢复，否则后续 IRQ 等待超时 | 等 mainline DSI 提供标准 video-mode 命令接口后替换 |
| 🟡 DSC encoder 由 panel 的 `drm_dsc_config` 驱动 | `kernel/patches/0037`（`mtk_dsi` 发布 `dsi->dsc`，推导 PS_WC/PS_SEL/SIZE_CON）、`0038`（panel 用 `drm_dsc_config` + `drm_dsc_pps_payload_pack()`）、`0039`（`mtk_crtc`/`mtk_ddp_comp` 把配置传给 encoder，`mtk_disp_dsc_mt6855.c` 只做寄存器打包） | 面板只接受 DSC 压缩流；mainline 的 DSC 组件只有 MT8195 旁路桩，不能直接复用 | encoder 里仍有 MT6855 固定值（`dsc_cfg=34`、DSC 版本→shadow group、init delay height），但没有面板参数表；90/120 暂缓（无 GPU） | 等 mainline 提供标准 DDP DSC 状态/接口后，换成通用 plumbing |
| 🔴 不要强制开 DISP/DSI gate | `kernel/patches/wip/0003-...-enable-disp-gates.patch`（仅参考，不应用） | 曾为背光尝试直接开 gate | 会把 LK 的 live DSI 画面打成绿色条纹，甚至硬挂；KMS/DSC 不需要手动开 gate | 保持 DTS/驱动正常上电；不要用于生产 |
| 🟡 [Pulsar 完整停流](BERYL_SCREEN_RESET.md) | 0046 记录 DSC bridge 已停止上游，直接写寄存器完成 plane disable | 扫描停止后没有下一次 OVL IRQ | 仅覆盖非 CMDQ 的停流路径，DISP 固定时钟和电源域仍保留 | 真实时钟、域驱动及统一的桥接器与 CRTC 关停顺序验证后移除板级依赖 |
| 🟡 息屏 Wi-Fi 节电 | `beryl-wifi-screen.service` 每秒检查 DRM DPMS 和 bl_power | 现有驱动无可靠状态变更通知，Gen4m 默认不省电 | 息屏网络延迟上升，AP 兼容性待长期验证 | 有稳定的系统电源事件和 NetworkManager 原生联动后替换轮询 |
| 🟡 MT6375 满充参考 | 0050，mt6375_beryl.c | 实机 TE 关闭，EOC 下按实际 CV 和两分钟电流确认当前上限 | 仅校准显示，不能证明硬件已终止或达到标称容量，温度和负载会影响结果 | 接入电芯 NTC、充电管理及终止事件，实测不同电源和温区后替代软件推断 |
| 🟡 MT6375 电量估算 | 0049，mt6375_beryl.c | 以本机电池 ID 0 的 25°C 曲线初始化，按 CAR 差值积分，避免插拔跳变 | 冷启动负载、温度、老化会影响绝对值，读失败时可能停留在旧值 | 接入电芯 NTC、按 ID 和温度选表、校验持久化锚点，并以完整充放电周期验证 |
| 🟡 MT6375 输入功率观测 | 0047，battery/device/input_power_uw | 利用同一批 CHGVIN 和 IBUS 读数比较 USB 供电时的息屏方案 | 充电负载和转换损耗计入，无法代表电池待机 | 接入标准 IIO/hwmon 和独立功率计校验后替换 |
| 🟢 软件关屏兜底 | `rootfs/debian13/usr/local/sbin/beryl-screen` | 背光可用后首选 `bl_power`；软件黑屏仍保留 | 不是面板断电 | 保持 |
| 🟡 横屏由 Orbital 自己旋转场景 | Orbital 仓库 `qml/Main.qml`（`contentItem`）+ `src/main.cpp`（`display/orientation`）+ `beryl-screen orbital landscape` | Qt 6.8 linuxfb 没有 rotation 参数；交换 `contentItem` 尺寸并旋转 90°，Overlay/Popup 随之旋转；横屏侧栏改为场景内自绘面板（标准 Drawer 是 Popup，坐标不能正确映射） | 依赖 Qt Quick 根 item 的尺寸/变换内部行为；窗口 resize 后必须重新应用；布局宽度要用 `sceneWidth`；Popup 位置要经过 `sceneToWindow()` 映射 | Qt linuxfb 原生 rotation、eglfs/KMS（带 plane rotation）或 Wayland 合成器 |
| 🟡 SCP sensorhub out-of-tree attach 栈 | `drivers/scp_sensor/`（`beryl_scp_transport.ko` + `beryl_sensorhub.ko`）+ `beryl-sensors.conf` | LK 预载并认证签名 RV55 `scp.img`，AP 通过 SMC `0xc2000528/op3` 释放 core0 并走 mbox3 direct IPI + `scp_share` ring 桥接到标准 IIO；跳过 DVFS/clock/regulator/EMI MPU；`qmc6308` 需下发小米私有 `CONFIG_CMD` `boardid1=3`；平台设备无 OF 节点，使用 identity `mount-matrix` 兜底 | 依赖 LK 预载的签名固件和 mbox3 共享通道；未实现 SCP recovery 重载；`mount-matrix` 与 `mag_board_id`（3 非 NFC / 4 NFC）需按板级 SKU 核对 | 主线化 `mtk_scp` RV55 支持与上游 sensorhub/IIO 驱动；在干净 DTS 中补充 `mount-matrix` 与 SKU 识别 |
| 🟡 USB role 启动报 `none` | `0017/0018` + `fragments/usb-otg` | MUSB glue 只设 PHY，没有真正设 role switch；Android 语义与 mainline 不同 | host 需手动切；role 状态不可信 | TCPC/OTG 完整驱动 + 标准 role switch |
| 🟡 PowerVR DDK 25.1 + GPUEB IPI 上电 | `drivers/pvrsrvkm/`（`mtk_mfgsys.c` + Linux 7.4 `dma_fence`/`pfn_t` 兼容补丁）+ `scripts/build_pvrsrvkm.sh` | 上游 `drm/imagination` 与 Mesa `pvr` 尚不支持 Volcanic `35.3.408.101`；借用上游 6.18 DDK 源码并通过 GPUEB mailbox IPI（动态读 GPR `0x13c5fd50` `ipi_magic`）完成安全上电 | 依赖 LK 预载的 GPUEB 固件与 OTA 提取的 `rgx.fw`/`rgx.sh`；禁用 `SUPPORT_TRUSTED_DEVICE`；无 GPU DVFS | 上游 `drm/imagination` + `linux-firmware` + Mesa `pvr` Volcanic 就绪后替换 |
| 🟡 Android 16 GPU blobs + `libhybris` 补丁 | `beryl-mount-android-blobs`（只读 dm-linear 挂载 UFS `super` `system_a`/`vendor_a`，按需挂至 root 专用的 `/run/beryl-gpu`，systemd 在客户端命名空间内绑定 system/vendor 库与 Bionic，保留宿主 Wi-Fi 固件路径）+ `drivers/libhybris/patches/`（`__ctype_get_mb_cur_max` 与 ARM64 TLSDESC 强制走 `__get_bionic_tcb()`）+ `/etc/powervr.ini`（关异步延迟重编译） | 在 glibc Debian 13 下复用原厂 Android 16 PowerVR 用户态驱动；glibc 与 Bionic 在 `tpidr_el0 + 0` 存在 DTV 冲突 | 依赖 UFS `super` 原厂分区不被破坏；`libhybris` ARM64 TLSDESC 走 slow path 有轻微开销 | 开源 Mesa `pvr` 替代后移除全部 Android blobs 与 `libhybris` |
| 🟡 Vulkan ICD DMA-BUF/CMA 与 GBM 句柄桥接 | `drivers/libhybris/beryl_pvr_icd.c`（`DMA_BUF`↔`OPAQUE_FD` 转换、线性 `VK_EXT_image_drm_format_modifier` 仿真、导出显存改由 `/dev/dri/card0` CMA dumb buffer 分配再导入 PowerVR）+ `drivers/libhybris/beryl_kms_gbm.c`（`LD_PRELOAD` 拦截 `gbm_bo_get_handle` 走 `PRIME_FD_TO_HANDLE`） | `vulkan.mtk.so` 不支持 `VK_EXT_image_drm_format_modifier` 且默认分配非连续页；`mediatek-drm` 无 IOMMU 仅支持物理连续 CMA；Debian Mesa 25.0 `kmsro` 不识别 `pvrsrvkm` | 仅支持线性扫描输出；缺少 Linux Wayland Vulkan WSI（原生 Vulkan 窗口应用需走 `lvp`）；`mediatek-drm` DSC 暂不支持 DRM DPMS 关→开 | 开源 `drm/imagination` + Mesa `pvr` + `kmsro` 或主线 IOMMU 就绪后移除 |
| 🔴 运行时 DTB 由重建 dtbo/vendor_boot 提供 | `scripts/dtb/build-backlight.sh` / `build-flashables.sh` | stock dtbo 是 MTK 签名表；重建后 unsigned，依赖 LK-patched unlock；背光还需要 dsi0 时钟桩 | dtbo/时钟桩错会 bootloop 或无背光；必须保留 stock 备份 | 干净 DTS + 标准 boot flow |
| 🟢 `=m` 模块已裁剪 | `kernel/configs/mt6855_beryl_defconfig` | curated savedefconfig 约 620 行；`DRM_MEDIATEK=y`，display 选项内置；只剩 `DRM_POWERVR=m` 和其选中的 DRM helper 模块（不构建） | 这些模块默认流水线不构建，需要时手动 `make modules` | 保持；WIP 驱动稳定后再决定 |

## 8. 退出条件（什么时候可以删掉这些 hack）

| 前置里程碑 | 可以移除 |
| --- | --- |
| `clk-mt6855` 核心时钟树 | `clk_ignore_unused`、i2c 26 MHz 兜底、I2C0 CLR gate 直写、MSDC1 fixed-clock 桩 |
| `mt6855-scpsys` 完整域 | `pd_ignore_unused`、部分直写电源域 |
| SPMI controller + MT6685/6369 MFD | `beryl_pmif`、RTC 的 PMIF 直写与 `softdep`、`mt6369_vtp`、`mt6369_sdcard`、WMT 的部分 SPMI 直写 |
| MT6363 MFD + key IRQ | `mt6363_keys` 轮询与 `softdep` |
| 干净 DTS + vendor_boot 构建 | 原厂 DTB、framebuffer `nomap` 硬编码（改 DRM）、shared GPIO proxy |
| `mediatek-drm` + panel + DSC（route 2，60 Hz） | `simpledrm`/`fbcon` 回退、`nomap` 保留区（回退仍需要）、fixed-clock 桩（等 clk 驱动） |
| `mediatek-drm` + DSC + DPMS（90/120 暂缓：无 GPU，收益很小） | 背光 LK handover/dsi0 时钟桩、DCS 回读 debugfs、软件关屏 |
| TCPC/OTG 驱动 | T-PHY 魔数序列、MUSB role 兜底（改为标准 OTG） |
| syscon-reboot-mode 驱动 | `/dev/mem` 写 TOPRGU |
| 上游化 WiFi/BT 驱动 | `mtk_wifi_shim`、vendor Kbuild 参数、改名部署 |

### Denial 0.7.7 的 PowerVR 用户态兼容路径

- `drivers/denial/stagecraft-pvr.patch` 显式指定渲染节点以绕过 Zink 缺失的 EGL 节点信息。原合成着色器最高使用 location 19，超出设备 72 分量限制。将首个裁剪区域的读取移入片元阶段。多次计算调度会触发 vkEndCommandBuffer 返回 VK_ERROR_OUT_OF_HOST_MEMORY，启动器改用已有的横纵两遍图形模糊，停用可选的文字背景取样。风险包括文字对比度变化、片元开销和长帧。上游支持设备限制且 DDK 能稳定提交这些计算任务后逐项撤销。
- `drivers/denial/wayland-pvr.patch` 和 `drivers/libhybris/beryl_pvr_icd.c` 让设置导出线性 DMA-BUF，保留 alpha 与真实行距，给 KMS 留出 CMA。导入时仅对特定 32 位单平面采样格式补齐宽度，可能影响边缘采样。待驱动原生支持 Wayland WSI 和显式行距后，以奇数宽窗口、半透明合成和连续滚动回归替换。
- `drivers/libhybris/patches/0003-arm64-bind-bionic-tls-resolver-locally.patch` 为 Android 模块使用独立的每线程动态 TLS 和本地解析器，避免误入 glibc TLS。依赖 q 链接器内部结构，升级需复测多线程创建和退出。待 libhybris 原生隔离 Android 与宿主 TLS 后移除。部署范围和复测见 [Denial GPU](DENIAL_GPU.md)。

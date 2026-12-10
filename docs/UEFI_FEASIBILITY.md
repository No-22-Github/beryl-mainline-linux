# Redmi Note 14 5G（beryl / MT6855）运行 UEFI（EDK2）可行性评估

> 评估对象：Xiaomi Redmi Note 14 5G（`beryl`，24094RAD4C，MT6855 / Dimensity 7025-Ultra，2×A78+6×A55，8GB LPDDR4X，128GB UFS 2.2，1080×2400 AMOLED，IMG BXM-8-256，MT6631 CONNAC 1.x Wi-Fi）
>
> 当前状态（已确认）：Preloader → LK → `boot_a`/`vendor_boot_a`/`init_boot_a`；非官方解锁（替换 LK 内小米解锁公钥 + Preloader `cert2` ASN.1 解析差异）；可自刷 `lk_a`；mainline Linux 7.4.0-rc6 + Debian 13 裸机已跑通（USB CDC-ECM、SimpleFB、UFS、WDT、Wi-Fi）；**无 UART**，无 MT6855 公开手册，联发科未开源 MT6855 的 TF-A/EDK2。
>
> 评估日期：2026-12-10。所有外部事实均附链接；对"别人已跑通"的说法单独做了核查（见 §2.4 与附录 A），并标注置信度。

---

## 0. 结论摘要

### 0.1 总评级

| 目标 | 评级 | 一句话理由 |
|---|---|---|
| **完整替换 LK，让 EDK2 常驻为 BL33（"MTK 版 ABL"）** | ❌ **不现实** | 没有 MT6855 的公开 BL31 交接文档，也没有 UEFI 侧 UFS/PMIC/DSI 驱动；一旦换掉 LK，"显示、存储、充电、按键"全部要自己从零写，且无 UART 兜底。 |
| **保留 LK，让 LK 把 EDK2 当 payload 加载（chainload）** | ⚠️ **有条件可行** | 同代 MT6835 平板已实证「LK 直接跳进 UEFI FD」；beryl 本身也已有「LK → 自建裸机 payload → ramoops 回读」的实证。但 MT6833 上同类尝试**实证失败**，beryl 需要自己试。 |
| **UEFI 引导 Linux（内核+initramfs 内嵌在 boot 分区）** | ⚠️ **有条件可行，但收益低** | 现有 LK→mainline 已经能跑；UEFI 只是把"引导方式"标准化，不增加能力。约 1.5–3 人月可做出可演示版本。 |
| **UEFI + GRUB/systemd-boot 从 UFS 内部存储引导 Linux** | ⚠️ **可行但代价高（2–6 人月）** | 需要自己写 MT6855 的 UEFI UFS DXE 驱动；社区唯一先例（MT6897）是逆向出来的只读、LUN 硬编码驱动。 |
| **Windows on ARM** | ❌ **不现实（硬阻塞，不建议投入）** | GPU（PowerVR BXM-8-256）无 Windows 驱动、UFS 无 UEFI 驱动、USB 是 **MUSB 不是 xHCI**（Windows 无 inbox 驱动）、Wi-Fi 是 CONNAC 协处理器（非 PCIe/SDIO）、PMIC/充电/音频/触摸全无 ACPI+驱动。 |
| **UEFI 作为 Linux 侧"热跳"载荷（实验/研究用途）** | ✅ **可行（成本最低的验证路径）** | MT6833 上已验证的路线：Linux → 关核/关 MMU → 跳 EDK2。你已有可自刷 `boot_a` 的 mainline，做这条只要 2–4 周。 |

### 0.2 一句话结论

> **`beryl` 想跑 UEFI 并不"不可能"，但它的现实形态只能是"LK 之下的第二级引导器（UEFI 作为 payload）"，而不是骁龙 845 那种"UEFI 取代原厂 bootloader、进而跑 Windows on ARM"的形态。** 前者是 1.5–3 人月的实验性工程；后者在 MTK 上缺的不是"一个 EDK2 移植"，而是 ACPI 描述、GPU/USB/UFS/Wi-Fi/PMIC 的 Windows 驱动栈——这不是个人项目能补齐的量级。

### 0.3 与骁龙 845（OnePlus 6 / Poco F1）方案的三个结构性差异

| 维度 | 骁龙 845（Renegade / edk2-msm） | beryl（MT6855） |
|---|---|---|
| 原厂 BL33 是什么 | **ABL 本身就是 UEFI 实现**（高通把 UEFI 做成 bootloader），社区只是"换一套 UEFI 应用层 + 驱动" | **LK 是 Little Kernel，不是 UEFI**；没有任何 UEFI 基础设施可继承 |
| DRAM / PSCI 谁做 | ABL 做 DRAM；TF-A/BL31 由高通固件提供，社区不用碰 | Preloader 做 DRAM；MTK 自家 ATF 做 BL31（同样不用碰，**但交接协议不同**，见 §1.2） |
| Windows 生态 | 高通为 WoA 提供 UFS/GPU/USB 驱动与 ACPI 范式，Renegade 主要是"搬" | MTK 没有任何 WoA 驱动/ACPI 范式，全部要自己写，且 GPU/Wi-Fi 无解 |

---

## 1. 引导链现状拆解（MT6855 / beryl）

### 1.1 实际链路与各段职责

```
BROM(芯片内固件, 验 preloader 签名)
  └─ Preloader（SRAM 中运行；EMI/DRAM 初始化、早期 UART、TEE 早期配置、验签下一步镜像）
       └─ ATF BL31（EL3 常驻；PSCI、TEE 入口、boot_to_kernel 交接）   ← 独立签名镜像
            └─ LK（BL33 / "2nd bootloader"；fastboot、AVB 校验、充电动画、
                    加载 md1img/scp/sspm/gz 等固件、设 framebuffer、把内核交给 ATF）
                 └─ boot_a（kernel + boot v4 头） + vendor_boot_a（DTB/ramdisk）+ init_boot_a
                      └─ Linux / Android
```

关键点（对 UEFI 移植是**利好**）：

1. **DRAM 初始化在 Preloader，不在 LK**。因此无论"替换 LK"还是"LK 后 chainload"，EDK2 都**不需要写 DRAM/EMI 初始化**——这是 Chromebook/开发板上最麻烦的一块，MTK 手机反而省掉了。
2. **BL31（ATF）是独立签名镜像，由 Preloader 加载并在 EL3 常驻**，PSCI 走 SMC。所以 EDK2 **不需要自带 TF-A**（这正是 MTK 与"自己写 TF-A"的最大区别）。
   证据：MTK 的 preloader 依次验签 `bl2_ext` / `lk` / `atf` 再跳转（[pwnage24mtk README](https://github.com/kasnria001/pwnage24mtk)，与你的非官方解锁手法同源）。
3. **但 BL33 的交接协议是 MTK 私有**：TF-A 的 MediaTek 平台代码定义了 `struct mtk_bl_param_t { bootarg_loc, bootarg_size, bl33_start_addr, atf_arg_addr }`、`struct atf_arg_t`、`is_el1_2nd_bootloader()`，以及由 BL33 通过 SMC 传入 `struct kernel_info { pc, r0, r1, r2, k32_64 }` 的 `boot_to_kernel` 流程。
   证据：[TF-A `plat/mediatek/include/cold_boot.h`（Arm reference solutions 镜像）](https://gitlab.arm.com/arm-reference-solutions/trusted-firmware-a/-/blob/394b92084d53e2bf8960731be7a79c999871f127/plat/mediatek/include/cold_boot.h)、当前上游的 BL33 SMC 处理 [mtk_smc_handlers.c](https://github.com/ARM-software/arm-trusted-firmware/blob/master/plat/mediatek/common/mtk_smc_handlers.c)。
   → 意味着：**EDK2 若要"自己把内核交出去"，要么实现这份 SMC 交接，要么验证"直接 ERET 到内核"在 MTK ATF 上是否可行**（社区端口是绕过去的，见 §2）。

### 1.2 beryl 的关键常量（写 EDK2 平台包时需要）

来源：本仓库 [`docs/PORTING_NOTES.md`](PORTING_NOTES.md)、[`hakios-beryl docs/beryl-facts.md`](https://github.com/aditya-dumps/hakios-beryl/blob/master/docs/beryl-facts.md)（从真机 `fdt`/`/proc/iomem` 提取）。

| 项目 | 值 | 对 UEFI 的意义 |
|---|---|---|
| DRAM | `0x4000_0000` 起，8 GB | FD/栈/堆布局 |
| LK 内核加载地址 | `0x4008_0000` | payload 入口候选 |
| LK framebuffer（`atag,videolfb`） | `0xfe0c_0000`，pitch 4320，1088×2400×32bpp | **可直接当 UEFI GOP 用**（见 §2.2 的通行做法） |
| DTB / tags | `0x47c8_0000` | 要保留，不能覆盖 |
| ramdisk（LK 放） | `0x5110_0000`（MT6833） | 保留 |
| ramoops / pstore | `0x4809_0000`，`0xe0000`（console `0x480b_0000` +0x40000） | **无 UART 时的唯一可持久调试通道** |
| UFS HCI | `0x112b_0000`（`mediatek,mt8183-ufshci`），SPI 393 | 要自己写 UEFI 驱动；LUN 映射需自行确认 |
| GIC | GICD `0x0c00_0000`，GICR `0x0c04_0000` | EDK2 通用代码可处理 |
| UART0 | `0x1100_1000`（`mediatek,mt6577-uart`） | 焊点未引出 → 基本不可用 |
| TOPRGU（WDT/复位原因） | `0x1c00_7000` | 复位原因诊断 |
| boot_a 分区 | 某 256GB 机型实测 128 MB（LBA 181504..214271）；128GB 机型请自行核对 | 足够塞 4–8 MB FD + 内核 + initramfs |

### 1.3 换掉 LK 会同时失去什么（路线 A 的成本清单）

LK 在 MTK 手机上不只做"引导"，它还负责：AVB/vbmeta 校验链、fastboot 协议、充电动画与关机充电、按键/长按逻辑、framebuffer 初始化（`atag,videolfb`）、加载 `md1img`/`scp`/`sspm`/`gz`/`spmfw` 等一堆固件、`devinfo`/`seccfg` 处理、以及**封装 `kernel_info` 并触发 ATF `boot_to_kernel`**。

其中对"跑 UEFI 后仍要能用"最致命的两项是：

- **显示**：beryl 的 framebuffer 是 LK 初始化的（`0xfe0c0000`）。没有 LK，EDK2 要自己写 MT6855 DISPSYS/OVL0/DSI0 + 这块 AMOLED 的 panel init —— 这是数千行、且没有手册的逆向工作。
- **存储**：LK 之后才有"能读 UFS 的引导器"。EDK2 需要自己的 UFS DXE 才能读到内核/ESP。

> 结论：**route A 的"人月"主要不是花在 EDK2 上，而是花在把 LK 已经做好的显示器/UFS/PMIC 初始化重写一遍。**

---

## 2. 社区现状与可复用积木

### 2.1 官方（上游）支持现状：对 MT6855 是 **0**

- **`edk2-platforms` 完全没有 MediaTek 目录**：`Platform/` 下只有 96Boards、ADLINK、AMD、ARM、ASRockRack、Ampere、Bosc、Intel、Loongson、Marvell、NXP、Phytium、Qemu、Qualcomm、RISC-V、RaspberryPi、SiFive、SolidRun、Sophgo、StandaloneMm；`Silicon/` 同样无 MediaTek。
  链接：[tianocore/edk2-platforms `Platform/`](https://github.com/tianocore/edk2-platforms/tree/master/Platform)、[`Silicon/`](https://github.com/tianocore/edk2-platforms/tree/master/Silicon)。
- **TF-A 的 `plat/mediatek` 支持列表**（[docs/plat/index.rst](https://github.com/ARM-software/arm-trusted-firmware/blob/master/docs/plat/index.rst)）：
  `mt8173`（仅有代码无文档）、`mt8183`、`mt8186`、`mt8188`、`mt8189`、`mt8192`、`mt8195`、`mt8196`。
  **全部是 Chromebook / 平板 / 嵌入式 SoC，没有任何手机 SoC**（没有 MT6765/MT6785/MT6833/MT6855/MT6983…）。
- 顺带纠正一个常见误解：**MTK Chromebook 并不跑 EDK2**。TF-A 文档写得很清楚（[mt8183](https://github.com/ARM-software/arm-trusted-firmware/blob/master/docs/plat/mt8183.rst)、[mt8195](https://github.com/ARM-software/arm-trusted-firmware/blob/master/docs/plat/mt8195.rst)）：
  `Boot Rom --> Coreboot --> TF-A BL31 --> Depthcharge --> Linux Kernel`。
  也就是"coreboot 当 BL2、TF-A 只做 BL31、depthcharge 当 BL33"，与 EDK2 无关；更关键的是**它的 BL2 是 coreboot（可以自己烧），而手机 BL2 是签名 Preloader（改不了）**。
- 结论：**官方 EDK2 / TF-A 对 MT6855 以及同代的天玑 7000/8000/9000 系列（MT6835/MT6877/MT6896/MT6983/MT6897）全部零支持。** 所有 MTK 手机 UEFI 都是社区产物，且必须自己维护 SoC 包。

### 2.2 社区项目矩阵（2026-12 现状）

| 项目 | SoC / 设备 | 路线 | 实际状态（核查后） | 存储 | ACPI | 链接 |
|---|---|---|---|---|---|---|
| **`linux-mediatek/edk2-mtk`**（原 adomerle/edk2-mtk） | MT6765 / MT6789（Redmi Note 13 Pro 4G `emerald`、Nokia 3.1 Plus、FPlus T1100 等） | LK 把 `BootShim+FD` 当 Android kernel 加载 | **可引导 mainline Linux**（作者称"无需 LK 的 DT hack"）。**仓库已 archived，最后推送 2025-08-28**；MT6789 上**中断仍不可用**（[issue #8](https://github.com/linux-mediatek/edk2-mtk/issues/8)），多个机型待移植（[issue #1](https://github.com/linux-mediatek/edk2-mtk/issues/1)、[#12](https://github.com/linux-mediatek/edk2-mtk/issues/12)） | 只有 **MSDC/eMMC**，**无 UFS DXE** | 无 | [repo](https://github.com/linux-mediatek/edk2-mtk) |
| **`stanveyjiang/uefi-camellia`** | MT6833（Redmi Note 10 5G）— 与本机同架构（2×A76+6×A55） | ① LK 直接执行 BootShim+FD → **失败**；② Linux → initramfs → `uefi_jump.ko` **热跳** → **成功** | **只有热跳可用**；文档明确写 "LK 直接执行自建 BootShim/UEFI：FAIL（固定约 30 秒复位，已放弃）"；"cold-boot BootShim chain 未稳定" | **无 UFS DXE**（"There is no native UFS DXE driver yet"） | 占位 ACPI（继承自 Lancelot/MT6789） | [repo](https://github.com/stanveyjiang/uefi-camellia)、[BOOT-IMAGE.zh-CN.md](https://github.com/stanveyjiang/uefi-camellia/blob/main/BOOT-IMAGE.zh-CN.md)、[CAMELLIA.md](https://github.com/stanveyjiang/uefi-camellia/blob/main/CAMELLIA.md) |
| **`LittleStar-OuO/uefi-tb365fc`** | **MT6835**（Lenovo TB365FC 平板，Dimensity 6300 家族，**与 MT6855 最接近的公开先例**） | **Plan A：LK 直接把 UEFI FD 当 boot v4 的 gzip kernel 解压到 `0x40000000` 并跳入 SEC**（无 BootShim） | **真机跑通**：清掉 LK scanout → 显示 logo → UniXNU 菜单（1600×2560），按键可用；XNU/DT 交接尚未做 | **"UEFI 还不驱动 UFS"**（`PcdStorageIsEMMC = FALSE`） | 无 | [repo](https://github.com/LittleStar-OuO/uefi-tb365fc) |
| **`djpallax/tb375fc-boot-manager`** | MT6897（Lenovo TB375FC） | LK → UEFI trampoline → Mu SEC/DXE → 内嵌 GRUB | **真机验证：LineageOS / OrangeFox / Arch Linux 从同一 GRUB 菜单启动**，按键操作 | **自己写了 MT6897 UFS DXE**：初始化 UFS link，发布**只读** Block I/O，**硬编码 LUN 2** 与 256GB 几何；`ExitBootServices` 前要 quiesce 控制器 | 无（Linux 走 DTB） | [repo](https://github.com/djpallax/tb375fc-boot-manager)、[architecture.md](https://github.com/djpallax/tb375fc-boot-manager/blob/main/docs/architecture.md) |
| **`MengWanYu/iqoo-z8-lk-uefi`** | MT6896（iQOO Z8） | LK fastboot boot + UEFI bring-up | 文档/钩子级别的移植笔记 | — | — | [repo](https://github.com/MengWanYu/iqoo-z8-lk-uefi) |
| **`soundrust5/Port-woa-uefi-Xiaomi-14T`** | MT6897（Xiaomi 14T） | UEFI + WoA | **"Public installation is not available yet"** —— 即 WoA 在更新的 MTK 上仍未到可安装阶段 | 未公开 | 未公开 | [repo](https://github.com/soundrust5/Port-woa-uefi-Xiaomi-14T) |
| **`aditya-dumps/hakios-beryl`** | **MT6855 / beryl 本机！** | LK → 自建裸机 payload `mtkloader`（在 `boot_a` 的 kernel 位置）→ XNU；默认 2 秒后 chain 回 Android | `mtkloader/` 里有 beryl 常量化的 `start.S`/`link.ld`/`fbdiag.c`/`fbdiag_start.S`（framebuffer 诊断、写 ramoops）、`chainboot.py`、原生 UFS DMA 布局（UTRD/UCD 在 `0x6000_0000`，74 个分区）、`ufs_shared_pa` 发布；文档 Phase 1 的验收标准就是"证明从 LK 起的任意裸机代码能在 beryl 上运行并跨 warm reset 写进 ramoops" | 裸机侧**已能读 UFS**（loader 内），但**不是 EDK2 驱动** | 无（XNU 用 ADT/设备树） | [repo](https://github.com/aditya-dumps/hakios-beryl)、[beryl-facts.md](https://github.com/aditya-dumps/hakios-beryl/blob/master/docs/beryl-facts.md)、[beryl-plan.md](https://github.com/aditya-dumps/hakios-beryl/blob/master/docs/beryl-plan.md) |
| **`yashipashi/miOS`** | MT6855（moto g power 5G 2023 `devonn`） | LK → `mios/loader` shim → XNU | 声称 iOS 16 已能进 SpringBoard（含 PowerVR/Metal、UFS root、CCCI 通话）。**AI 辅助、单作者、无第三方复现，置信度中低**；但"LK → 自定义 payload → XNU"这条链在 MT6855 上确实被走通了 | XNU 侧自有 UFS 驱动 | 无 | [repo](https://github.com/yashipashi/miOS) |
| **`halal-beef/Mu-Mediatek`** | MTK（基于 edk2-mtk） | Project Mu | WIP，Status 页仍是 Exynos 设备的内容，MTK 部分未成熟 | ❌ | ❌ | [repo](https://github.com/halal-beef/Mu-Mediatek) |
| **`WP4Android/edk2-mediatek`** | MTK 手机 | UEFI | 早期骨架 | — | — | [repo](https://github.com/WP4Android/edk2-mediatek) |

### 2.3 配套的 MTK LK / 解锁工具链（对 route A/B 都有用）

- **`R0rt1z2/liblk`**：读写/解析 MTK LK 镜像的库（52★，2026-06 仍更新）— [repo](https://github.com/R0rt1z2/liblk)；同作者还有 `sprig`（WIP `bl2_ext`）、`kamakiri`（BROM 漏洞）。
- **`kasnria001/pwnage24mtk`**：把"Preloader 验签 `bl2_ext`/`lk`/`atf` 的 ASN.1 解析逻辑缺陷（类比 CVE-2023-20696 / CVE-2025-20730）"整理成工具 —— 与你的解锁路径同源，也解释了"为什么你能往 `lk_a` 刷自己的镜像"：[repo](https://github.com/kasnria001/pwnage24mtk)。
- 这些工具的存在说明：**社区对 MTK LK 的改造非常成熟**（改公钥、改校验、加 hook），但**没有人用它们把 LK 整个换成 UEFI**——因为成本收益比太差（见 §3、§4）。

### 2.4 事实核查：哪些"MTK 跑通 UEFI"是真的？

| 说法 | 核查结果 |
|---|---|
| "MTK 手机已经有 UEFI"（泛指） | **部分真**：MT6765/MT6789 有可用端口（能引导 mainline Linux），但都靠 **LK 当第一级**、且无 UFS/ACPI。 |
| "MTK 上 LK 能直接跳 UEFI" | **分 SoC**：MT6835 平板**真机跑通**（[uefi-tb365fc](https://github.com/LittleStar-OuO/uefi-tb365fc)）；MT6833 手机**实测失败**（[camellia 记录](https://github.com/stanveyjiang/uefi-camellia/blob/main/BOOT-IMAGE.zh-CN.md)）。所以"能/不能"取决于**该机型 LK 版本与镜像打包方式**，不能外推。 |
| "UEFI 已经在 MTK 上引导 Linux 并从 UFS 启动" | **只有一例**：MT6897 平板（[tb375fc-boot-manager](https://github.com/djpallax/tb375fc-boot-manager)），且其 UFS 驱动是**只读、硬编码 LUN 2**、ExitBootServices 前要摘控制器。**不是通用能力。** |
| "MTK 上 WoA 可用了" | **未见任何公开可安装案例**；最新的 MT6897 项目（Xiaomi 14T）自己写的是 "Public installation is not available yet"。 |
| "Chromebook 的 MT8183/MT8192 有 EDK2" | **假**：Chromebook 走 coreboot + TF-A BL31 + depthcharge（[TF-A 文档](https://github.com/ARM-software/arm-trusted-firmware/blob/master/docs/plat/mt8195.rst)），不是 EDK2；上游 `edk2-platforms` 无 MediaTek 目录。 |

### 2.5 Renegade / Mu-Silicium 方案的分层：哪些通用、哪些 SoC 相关

对照 `edk2-msm` 的实际目录结构（`Silicon/Qualcomm/` 按 SoC 分包：`msm8998`、`sdm660`、`sdm670`、`sdm845`、`sm6225`、`sm6375`、`sm7125`、`sm7150`、`sm7325`、`sm8150`、`sm8250`、`sm8350`、`sm8475`、`sm8550`；`Platform/<厂商>/<机型>Pkg` 按机型分包），可以清楚地切成五层：

| 层 | 具体内容 | 是否 SoC 相关 | MTK/beryl 复用情况 |
|---|---|---|---|
| ① UEFI 内核层 | EDK2/Mu 的 SEC/PEI/DXE/BDS、UEFI 协议栈、变量服务、Secure Boot | **通用** | 直接复用（`linux-mediatek/edk2-mtk`、Silicium 树都是 Mu/EDK2 子树） |
| ② 引导框架层 | BootShim / 镜像打包（boot v4 头、gzip/lz4 包装）、内存映射框架（`MemoryMapLib`）、`SimpleFbDxe`（接管已有 framebuffer）、`FrameBufferSerialPortLib`（无 UART 日志）、`RamDiskDxe`、按键抽象、EFI stub/DTB 交接 | **通用（只改常量）** | 全部可复用；这是"省掉 80% 工作"的部分 |
| ③ SoC 包（`Silicon/MediaTek/MTxxxxPkg`） | `ClockImplLib`（topckgen/infra/peri 表）、`GpioImplLib`（pinctrl 寄存器布局）、`PmicWrapperImplLib`（SPMI/PWRAP）、`PlatformSecLib`（早期时钟/串口/异常向量）、`PlatformPeiLib`（内存 HOB）、`MsdcImplLib`/UFS DXE、`AcpiTables` | **强 SoC 相关** | **必须为 MT6855 新写/改表**（可照 MT6833/MT6789/MT6765 三份抄结构） |
| ④ 设备包（`Platform/<vendor>/<device>Pkg`） | FD base/size、内存映射 PCD、framebuffer PCD（base/pitch/分辨率）、按键 GPIO、面板/触摸/充电的 ACPI 覆盖、要发布的 DTB | **设备相关** | 新写 `berylPkg`；FB 常量直接取 `0xfe0c0000`/4320/1088×2400 |
| ⑤ 平台固件 / OS 侧 | BL2/Preloader（DRAM）、BL31（PSCI/TEE）、Windows 驱动 + ACPI 驱动栈 | **平台/OS 相关** | Preloader/BL31 **MTK 已提供，不用写**；Windows 驱动栈 **MTK 不存在，写不出来** |

**MTK 要补的积木清单（按依赖顺序）**：

1. `MT6855Pkg` 的时钟/GPIO/PMIC 表（→ 决定 UEFI 能不能用 UART/keypad/FB，决定 UFS 供电）；
2. `berylPkg` 的内存映射 + FB PCD（→ 决定能不能"看见"）；
3. LK 交接方式（BootShim 不搬运版 / 原地 FD）（→ 决定能不能"进去"）；
4. `MtkBootToKernel`（SMC `kernel_info`）或验证直接 ERET（→ 决定能不能"交出去"给 Linux）；
5. UFS DXE（→ 决定能不能从内部存储引导，以及能不能谈 Windows）；
6. ACPI 表 + 每设备 Windows 驱动（→ 决定 WoA，实际是死路）。

> 结论：**②层几乎白送，③④层是"抄三份改一份"的体力活（1.5–3 PM），⑤层的前半段 MTK 已经给了（这是 MTK 比 Chromebook 省事的地方），但⑤层的后半段（Windows 驱动）是 MTK 平台的根本性缺口。**

---

## 3. 关键阻塞点（按严重度排序）

### 阻塞点 1（最硬，功能级）：UEFI 侧没有 MT6855 的 UFS 驱动

- 现实情况：`edk2-mtk` 只有 **MSDC/eMMC**；`uefi-camellia` 明说 **no native UFS DXE**；`uefi-tb365fc` 明说 **UEFI 不驱动 UFS**；唯一实现了 UFS DXE 的是 MT6897 项目，且是**逆向 + 只读 + LUN 硬编码**（[architecture.md](https://github.com/djpallax/tb375fc-boot-manager/blob/main/docs/architecture.md)）。
- 后果（决定路线上限）：
  - EDK2 里**看不到 128GB UFS 上的任何分区** → 不能读 ESP、不能读内核文件、不能启动 systemd-boot/GRUB 的标准流程；
  - 只能走"把内核 + initramfs 内嵌在 `boot_a` 里"或者"从 USB/网络加载"（而 beryl 的 USB 是 **MUSB device 控制器**，Host 模式还需 TCPC/双角色支持，见阻塞点 2）；
  - Windows 安装/启动必须访问内部存储 → **直接封死**。
- 工作量参考：若参考 `hakios-beryl` 已有裸机 UFS 访问（UTRD/UCD DMA、74 分区、CT=`1<<28`），把它改写成 EDK2 BlockIo/DiskIo 驱动是 **2–4 人月**（只读可行；写上需要更多 UFS 调优经验，MTK UFS 的 PHY/UniPro/vemc 供电都是私有寄存器）。

### 阻塞点 2（对 WoA 是致命的，对 Linux 无碍）：Windows on ARM 全栈缺失

| 子系统 | beryl 的硬件 | Windows 侧现实 |
|---|---|---|
| GPU | **Imagination PowerVR IMG BXM-8-256**（BVNC 35.3.408.101） | **无任何公开 Windows 驱动**。Windows/ARM 的 GPU 依赖厂商 D3D 驱动；Imagination 的 DirectX 产品线是独立的 **IMG DXD** IP，不覆盖 BXM。连 Linux 侧都还没到位：mainline `drm/imagination` 只声明支持 `AXE-1-16M / BXM-4-64 MC1 / BXS-4-64 MC1`（[kernel 文档](https://docs.kernel.org/gpu/imagination/index.html)），Mesa PowerVR 把 BXM-8-256 的 Vulkan 标为 **N/A（开发中）**（[Mesa 文档](https://docs.mesa3d.org/drivers/powervr.html)）。 |
| USB | **MUSB（device 控制器）+ T-PHY v2**，不是 xHCI | Windows 的 USB host 栈只有 **xHCI / EHCI / OHCI / UHCI**（[Microsoft 文档](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/usb-3-0-driver-stack-architecture)）。MUSB 不在其中 → 无键盘/鼠标/U 盘，**连安装 WinPE 的入口都没有**。 |
| 存储 | UFS 2.2 | Windows 有 inbox `storufs.sys`（[StorUFS 文档](https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/storufs-feature-support)），但需要 **ACPI 描述 + UEFI 侧完成 UFS/PHY/PMIC 初始化**——两项在 MTK 上都不存在。 |
| Wi-Fi / BT | **MT6631，CONNAC 1.x，走 CONNSYS/WMT 协处理器 + BTIF**，不是 PCIe/SDIO | 没有 Windows 驱动，也没有可套用的 inbox 驱动（不是 PCIe/SDIO 设备，无法用通用网卡驱动）；MTK 不向个人开放 WoA 驱动。 |
| 电源/充电/电池 | MT6363/MT6369 PMIC + MT6375 充电器 + MT6685 RTC（SPMI） | Windows 需要 ACPI `_BIX`/control-method-battery + 对应驱动；MTK PMIC 无 Windows 驱动 → 电池/充电/温度/风扇策略全缺。 |
| 触摸/音频/摄像头/Modem | 各自 MTK 私有 IP | 触摸**可能**是 I2C-HID（Windows 有 inbox 驱动，前提是 ACPI 描述正确）；其余全缺。 |
| ACPI | 无 | **WoA 硬性依赖 UEFI 提供的 ACPI 表**（Arm BBR：UEFI + ACPI 是标准 PC 类启动的前置，[Arm Base Boot Requirements](https://documentation-service.arm.com/static/661e74f45d66282bc2cf9cbc)）。MTK 社区端口的 ACPI 目前是**占位表**（camellia 承认继承 "Lancelot placeholder"），写一份能启动 Windows 的 MT6855 ACPI 是数人月级别的逆向工作，且写完仍无 GPU/Wi-Fi。 |

> 一句话：**Windows on ARM 的瓶颈不是"能不能跑起 UEFI"，而是"UEFI 之后有没有驱动"。MTK 没有 WoA 驱动生态，个人项目补不齐。**

### 阻塞点 3（拖慢一切）：无 UART + 无公开手册

- UART0 在 `0x1100_1000` 有控制器，但零售机**焊点未引出**，等于没有早期 console。
- 可用替代（社区已验证）：
  1. **LK framebuffer + 自绘诊断**：`hakios-beryl` 的 `mtkloader/fbdiag.c` 就是干这个（[repo](https://github.com/aditya-dumps/hakios-beryl/tree/master/mtkloader)）；
  2. **ramoops 跨 warm reset 回读**：`0x4809_0000`/console `0x480b_0000`，写进去 → 重启回 Android → `adb shell cat /sys/fs/pstore/console-ramoops-0`。这是 beryl 上**已被验证**的日志通道（同上 `beryl-plan.md` Phase 1 验收标准）；
  3. EDK2 侧也有现成积木：Silicium 树里的 **`FrameBufferSerialPortLib`**（把 framebuffer 当串口输出 DebugLib 日志），以及 `uefi-tb365fc` 的 **Advanced Logger**（RAM ring + UART0 镜像 + 屏幕 QR 码导出）。
- 影响：可以把 bring-up 做下去，但**每轮迭代 2–5 分钟且信息量低**，实际进度约为有 UART 平台的 1/3–1/5；崩溃时经常只能看到"没起来"。

### 阻塞点 4（结构性风险）：LK/ATF 交接的不确定性，且因机型而异

- 同一个"LK 把镜像当 kernel 加载"的假设：**MT6835 平板成功**（[uefi-tb365fc](https://github.com/LittleStar-OuO/uefi-tb365fc)：gzip FD、无 load address、原地 `0x40000000` 运行），而 **MT6833 手机失败**（[camellia](https://github.com/stanveyjiang/uefi-camellia/blob/main/BOOT-IMAGE.zh-CN.md)：历史 BootShim 把 FD 搬到 `0x5000_0000`，固定 ~30 秒复位）。
- 从两条记录可以提炼的差异（**这是本报告最重要的工程结论之一**）：
  1. **不要做"二次搬运"**。BootShim 的 `_CopyLoop` 会把 FD 从加载地址复制到 `UEFI_BASE`，这发生在 LK 刚交棒、cache/MMU 状态不干净的时刻，最容易炸；tb365fc 的做法是 **FD 原地运行**（`FD_BASE == kernel_addr`），只用一个极小的入口 stub 分支过去。
  2. **压缩方式/头部要跟原厂一致**：beryl 原厂用 boot v4 + `Image.lz4`，LK 会解压到 `kernel_addr`；把 FD 用 **lz4**（或 LK 支持的 gzip）包成"无 load address 的 ARM64 Image"最稳。
  3. **beryl 的镜像还要过 AVB**：你的 LK 是自签的，需确认它**不再校验 `boot_a` 的 vbmeta/AVB**（否则 payload 直接被拒）——这点你的仓库里没有明确记录，属于**必须先验证的先决条件**。
- 结论：这条路线**可行但不可外推**，必须自己花 1–2 周做"能不能进 SEC"的判定实验。

### 阻塞点 5（长期成本）：上游零支持 + 主要社区项目已停更

- `edk2-mtk` 于 2025-08 归档；`uefi-camellia` 是个人仓库；`uefi-tb365fc` 0★、单作者。**没有"上游化"路径**：MTK 手机 SoC 连 TF-A 都没有，EDK2 更不可能进 `edk2-platforms`。
- 意味着 MT6855 的 UEFI 平台包（`MT6855Pkg`）**永远是你自己维护的分支**，每次 EDK2/Mu 升级都要重测。

### 不构成阻塞的因素（澄清）

- **Preloader 不需要替换**：它做 DRAM 初始化与验签，是 BROM 之后的信任根，替换它既无必要（DRAM 已由它做完）也不可行（BROM 验签；除非每次都用 BROM 漏洞如 kamakiri，不具备产品性）。
- **不需要自己写 BL31/TF-A**：MTK ATF 已在 EL3 常驻并提供 PSCI。你只需处理 BL33 交接（§1.1 第 3 点）。
- **AVB/secure boot 不影响 EDK2 自身**：你已解锁、LK 自签，EDK2 的 Secure Boot 可以完全关闭。但它影响"可复现发布"（别人要用你的固件，必须先能非官方解锁）。

---

## 4. 三条路线：难度 / 工作量 / 先决条件 / 最小里程碑

> 工作量口径：**人月（PM）**，假设执行者是"熟悉嵌入式 bring-up、会写 AArch64 裸机代码、但 EDK2 经验一般"的个人开发者；括号内是"已有 EDK2/MTK 经验"的乐观值。工作量含调试与返工，不含上游化。

### 路线 A：完整替换 LK（EDK2 作为 BL33 常驻，`lk_a` 里就是 UEFI）

| 项 | 评估 |
|---|---|
| 难度 | ★★★★★（最高） |
| 工作量 | **12–24 PM**（有经验 8–12 PM），且失败概率高 |
| 关键难点 | ① 无 LK 就没 framebuffer → 要自己写 MT6855 DISPSYS+DSI+panel init（2–4 PM，无手册）；② UFS DXE（2–4 PM）；③ PMIC/regulator（vemc/vcn）(1–3 PM)；④ 解析 Preloader→ATF 传来的 `mtk_bl_param_t`/`atf_arg_t`、实现 `kernel_info` + `boot_to_kernel` SMC（1–2 PM）；⑤ 按键/充电/复位原因；⑥ 一旦跑飞，只能靠 BROM/Preloader 恢复 |
| 先决条件 | 你已能刷 `lk_a`（满足）；需要 MT6855 的 DISPSYS/UFS/PMIC 寄存器（可从 downstream 内核 + `hakios-beryl` 裸机代码里挖，但**没有手册**）；需要接受"变砖可恢复但麻烦" |
| 最小里程碑 | M0：EDK2 FD 能在 `lk_a` 位置执行到 SEC 并输出一行 framebuffer 文本（**这一步就可能 3–6 周**） |
| 建议 | **不做**。投入产出比最差：花 12+ PM 得到一个"比现在更差"的引导器（没有 fastboot、没有充电、没有 Android 回退）。 |

### 路线 B：保留 LK，让 LK 把 EDK2 当 payload 加载（推荐）

```
Preloader → ATF BL31 → LK（保留，负责 DRAM 已就绪后的显示/UFS/PMIC 初始化、AVB、fastboot）
                            └─ boot_a：ARM64 Image 头 + 小 stub + UEFI FD（原地运行，不搬运）
                                 └─ UEFI SEC/PEI/DXE → BDS → （可选）GRUB/systemd-boot
                                      └─ Linux：内嵌 Image+DTB+initramfs，走 EFI stub
```

| 项 | 评估 |
|---|---|
| 难度 | ★★★☆☆ |
| 工作量 | **1.5–3 PM**（有经验 0.8–1.5 PM）到"UEFI 菜单 + 引导 Linux"；**+2–4 PM** 加 UFS DXE；**ACPI 另计 3–6 PM** |
| 可复用积木 | EDK2/Mu 内核与 BDS、`SimpleFbDxe`（直接接管 LK 的 `0xfe0c0000`）、`FrameBufferSerialPortLib`（无 UART 日志）、`RamDiskDxe`（内嵌 initramfs）、键盘抽象、`MT6833Pkg`/`MT6789Pkg` 的 `ClockImplLib`/`GpioImplLib`/`PmicWrapperImplLib`/`PlatformSecLib`/`PlatformPeiLib` 作为模板、`BootShim.S`（改造成"不搬运只跳转"） |
| 必须新写（MT6855 专属） | `Silicon/MediaTek/MT6855Pkg`（时钟/GPIO/PMIC wrapper 表按 downstream `clk-mt6855*.c`/`pinctrl-mt6855.c`/`mtk-scpsys-mt6855.c` 填）、`Platform/Xiaomi/berylPkg`（内存映射、FB PCD `0xfe0c0000`/1088×2400/pitch 4320、按键、DTB 发布）、以及（若要引导 Linux）一个 `MtkBootToKernel` DXE/Lib 或验证"直接 ERET 可行" |
| 关键风险 | ① LK 是否接受该镜像（MT6833 失败、MT6835 成功 → 必须实测）；② AVB 是否已被你的 LK 关闭；③ 中断（MT6789 上仍坏的坑，[issue #8](https://github.com/linux-mediatek/edk2-mtk/issues/8)）——UEFI 的 timer 不能工作会卡在 BDS |
| 最小里程碑 | **M1（最有价值的"可行性判定"点）**：刷 `boot_a` 后能看到 UEFI 在 beryl 屏幕上输出/进 Shell。成功后一切才谈得上。 |
| 建议 | **做，但先只做到 M1**。M1 失败（连续 30s 复位/黑屏且 ramoops 无输出）就停，别陷进去。 |

### 路线 C：只做"UEFI 引导 Linux"（路线 B 的子集，不含 UFS/ACPI）

| 项 | 评估 |
|---|---|
| 难度 | ★★☆☆☆ |
| 工作量 | **1–2 PM**（在 B 的 M1 之后） |
| 做法 | FD 里内嵌 `Image` + `beryl.dtb` + busybox initramfs（`rootfs/initramfs/build_init_only.sh` 已有产物）；BDS 里加一个 Linux loader（或直接用 UEFI Shell 的 `load`/EFI stub），把 LK 的 DTB 通过 **EFI configuration table** 交给内核（mainline EFI stub 支持），内核起来后用自己的 `ufs-mediatek` 挂 rootfs |
| 收益 | 中低。你现在 LK 直接引导 mainline 已经可用；UEFI 带来的增量是：标准 boot manager、EFI 变量、可跑 EFI 应用（memtest、GRUB、systemd-boot）、以及"为将来 ACPI/多系统预留结构"。**没有性能/能力提升。** |
| 注意 | Linux 侧**不要**走 ACPI：MTK mainline 驱动是 DT-only，ACPI 化会让现有驱动全部失效。DTB 必须继续走 DT。 |
| 建议 | 如果目标只是"体验 UEFI"，做到 C 就够；不要为了 C 去写 UFS DXE。 |

### 路线 D（低成本验证，强烈建议先做）：UEFI 作为"热跳"载荷

| 项 | 评估 |
|---|---|
| 难度 | ★★☆☆☆ |
| 工作量 | **2–4 周** |
| 做法 | 完全照抄 `uefi-camellia` 的已验证链路：mainline Linux → 最小 initramfs → 建立线性 framebuffer（DRM dumb buffer）→ 内核模块停从核、关 MMU、跳 EDK2 FD（FD 链接在 `0xA000_0000`，栈 `0xA020_0000`）→ UEFI 菜单。参考 [CAMELLIA.md](https://github.com/stanveyjiang/uefi-camellia/blob/main/CAMELLIA.md)、[BOOT-IMAGE.zh-CN.md](https://github.com/stanveyjiang/uefi-camellia/blob/main/BOOT-IMAGE.zh-CN.md)、`module/uefi_jump/README.md` |
| 价值 | 用最低成本验证"MT6855Pkg 能不能把 DXE 跑到 BDS"（时钟、GIC/timer、内存映射这些最容易错的部分），**不用碰 LK 交接这个不确定性最大的环节**。做完再决定要不要投入路线 B 的 M1。 |
| 风险 | 热跳路线历史上"红屏/间歇失败"（camellia 自己承认）；mainline 7.4 需要 `KALLSYMS_ALL` + 自建模块 |

### 工作量与依赖总览

```
[2–4 周] 路线 D：热跳验证（验证 MT6855Pkg 可跑 DXE/BDS）
      │  (成功才继续)
      ▼
[1.5–3 PM] 路线 B-M1：LK → EDK2 FD 进 SEC/Shell（风险最高、价值最高的判定点）
      │
      ├──[+1–2 PM]→ 路线 C：UEFI 引导 mainline Linux（内嵌 kernel+initramfs）
      │
      ├──[+2–4 PM]→ UFS DXE（只读 BlockIo/DiskIo）→ 才能上 GRUB/systemd-boot
      │                    │
      │                    └──[+3–6 PM + 无解风险]→ 真正的 ACPI → Windows on ARM（仍缺 GPU/Wi-Fi，等于死路）
      │
      └──[放弃] 路线 A：EDK2 取代 LK（12–24 PM，无 UART 下手动重写显示/UFS/PMIC）
```

---

## 5. 建议

### 5.1 决策建议

1. **明确目标再投入**：
   - 如果目标是"**这台手机跑上 UEFI 看看**" → 走**路线 D → 路线 B-M1 →（可选）路线 C**，预算 2–3 个月业余时间，预期得到"UEFI Shell + 能引导你现有的 mainline"。
   - 如果目标是"**跑 Windows on ARM**" → **现在就不要开始**。缺 GPU 驱动 + MUSB 无 Windows 驱动 + 无 WoA ACPI/驱动栈，这三条中的任意一条都足以否决，而它们都不是"努力就能解决"。
   - 如果目标是"**多系统/标准化引导**" → 更该投入的是 mainline Linux 侧（多分区、kexec、bootloader 脚本），而不是 UEFI。
2. **不要做路线 A**。在没有 UART、没有 MT6855 手册的情况下重写显示+UFS+PMIC，是 12+ 人月的高风险项目，产出还比现有 LK 差。
3. **把"能不能过 LK 交接"当成 go/no-go 关卡**：先花 1–2 周做 M1 判定实验，失败就止损。

### 5.2 若决定做，最小验证路径（第一周的 check-list）

1. **确认先决条件**
   - [ ] 确认你的 LK 已关闭/绕过 `boot_a` 的 AVB 校验（否则 payload 必被拒）；
   - [ ] 备份 `boot_a`/`vendor_boot_a`/`lk_a`（你已有流程）；
   - [ ] 用 `fastboot flash boot_a` 迭代（这些 MTK 机型 **`fastboot boot` 不可用**，camellia 记录里明确 `usb_read failed`）。
2. **搭骨架**（1 周内可完成，风险低）
   - [ ] clone `LittleStar-OuO/uefi-tb365fc`（MT6835，最接近）与 `stanveyjiang/uefi-camellia`（同架构、含热跳工具）；
   - [ ] 把 `Silicon/MediaTek/MT6833Pkg` 复制为 `MT6855Pkg`，按本仓库 `PORTING_NOTES.md` 里的 `topckgen/infracfg_ao/apmixedsys/pericfg_ao/scpsys/pinctrl` 地址改 `ClockImplLib`/`GpioImplLib`/`PmicWrapperImplLib` 表；
   - [ ] 新建 `Platform/Xiaomi/berylPkg`：`FD_BASE=0x4000_0000`（原地运行）、`PcdMipiFrameBufferAddress=0xfe0c_0000`、`PcdMipiFrameBufferWidth/Height=1088/2400`、memory map 里**保留** `0x47c8_0000`(DTB)、`0x4809_0000`(ramoops)、`0x5110_0000`(ramdisk)、`0xfe0c_0000`(FB)；
   - [ ] 把 `BootShim.S` 改成 **不搬运版**：`b <FD 入口>`，或干脆不用 shim、让 FD 本身起始就是一个 ARM64 Image 头（`text_offset=0`）+ gzip/lz4。
3. **第一轮真机实验（M1）**
   - [ ] `mkbootimg` 打成 boot v4（`base=0x4000_0000`, `kernel_offset=0x80000`, `header_version=4`，与 [`docs/PORTING_NOTES.md`](PORTING_NOTES.md) 及 stock 头一致），刷 `boot_a`；
   - [ ] 观察：屏幕是否出现 UEFI 输出；若无，改 LK 复位时间窗口，回读 ramoops `console-ramoops-0`；
   - [ ] 在 UEFI 早期（SEC/PEI）就往 `0x480b_0000` 写进度标记（这是无 UART 时唯一能定位"死在哪一段"的手段）。
4. **若 M1 成功**
   - [ ] 接 `SimpleFbDxe` + `FrameBufferSerialPortLib`，然后加 `RamDiskDxe` 内嵌 mainline `Image`+`beryl.dtb`+initramfs，做路线 C；
   - [ ] 再评估是否需要 UFS DXE（只读）来跑 GRUB。

### 5.3 更值得投入的替代方向（如果目标是"让 beryl 更好用"）

按投入产出比排序：

1. **mainline SoC 支持上游化**（`mt6855.dtsi`、clk/pinctrl/scpsys/UFS/USB 驱动、Wi-Fi CONNAC 上游化）——直接改善日常可用性，且是社区真正缺的；
2. **GPU**：`drm/imagination` 对 BXM-8-256（BVNC 35.3.408.101）的支持（目前 mainline 只支持 AXE-1-16M/BXM-4-64/BXS-4-64）——这是 Linux 侧唯一能显著提升体验的硬件能力，也是将来"任何 OS 加速"的前提；
3. **UEFI 只作为"研究载荷"**：把它当"能跑 EFI 应用/实验裸机代码的沙盒"（配合 `hakios-beryl` 的 payload 框架），而不是当产品固件；
4. 若真的想做"MTK UEFI"，**建议与 `uefi-tb365fc`/`uefi-camellia`/`hakios-beryl` 的作者协作**，把 `MT6835Pkg`/`MT6833Pkg` 抽象成共享 `MTK-common`，比单干更划算。

---

## 6. 参考链接（按主题）

**上游 / 官方**
- `edk2-platforms` Platform 目录（无 MediaTek）：https://github.com/tianocore/edk2-platforms/tree/master/Platform
- `edk2-platforms` Silicon 目录（无 MediaTek）：https://github.com/tianocore/edk2-platforms/tree/master/Silicon
- TF-A 平台支持列表（`plat/mediatek` = mt8173/8183/8186/8188/8189/8192/8195/8196）：https://github.com/ARM-software/arm-trusted-firmware/blob/master/docs/plat/index.rst
- TF-A MT8183 启动链（Coreboot→BL31→Depthcharge）：https://github.com/ARM-software/arm-trusted-firmware/blob/master/docs/plat/mt8183.rst
- TF-A MT8195 启动链：https://github.com/ARM-software/arm-trusted-firmware/blob/master/docs/plat/mt8195.rst
- TF-A MediaTek `cold_boot.h`（`mtk_bl_param_t` / `atf_arg_t` / `kernel_info` / `is_el1_2nd_bootloader`）：https://gitlab.arm.com/arm-reference-solutions/trusted-firmware-a/-/blob/394b92084d53e2bf8960731be7a79c999871f127/plat/mediatek/include/cold_boot.h
- TF-A MediaTek BL33 SMC 处理：https://github.com/ARM-software/arm-trusted-firmware/blob/master/plat/mediatek/common/mtk_smc_handlers.c

**MTK 手机 UEFI 社区项目**
- `linux-mediatek/edk2-mtk`（MT6765/MT6789，已归档）：https://github.com/linux-mediatek/edk2-mtk
- edk2-mtk 已知问题（MT6789 中断不可用）：https://github.com/linux-mediatek/edk2-mtk/issues/8
- `stanveyjiang/uefi-camellia`（MT6833）：https://github.com/stanveyjiang/uefi-camellia
- camellia 启动路线核查记录（LK 直启 FAIL / 热跳 OK / fastboot boot 不可用）：https://github.com/stanveyjiang/uefi-camellia/blob/main/BOOT-IMAGE.zh-CN.md
- camellia 已知限制（无 UFS DXE、占位 ACPI、热跳红屏）：https://github.com/stanveyjiang/uefi-camellia/blob/main/CAMELLIA.md
- `LittleStar-OuO/uefi-tb365fc`（**MT6835**，LK 直启 UEFI 真机跑通）：https://github.com/LittleStar-OuO/uefi-tb365fc
- `djpallax/tb375fc-boot-manager`（MT6897，UEFI+GRUB，UFS 只读 DXE，Arch 从 UFS 启动验证）：https://github.com/djpallax/tb375fc-boot-manager
- 其架构说明（LK 交接、UFS 驱动细节、ExitBootServices 处理）：https://github.com/djpallax/tb375fc-boot-manager/blob/main/docs/architecture.md
- `MengWanYu/iqoo-z8-lk-uefi`（MT6896）：https://github.com/MengWanYu/iqoo-z8-lk-uefi
- `soundrust5/Port-woa-uefi-Xiaomi-14T`（MT6897，WoA，未公开可装）：https://github.com/soundrust5/Port-woa-uefi-Xiaomi-14T
- `aditya-dumps/hakios-beryl`（**beryl / MT6855**，LK→裸机 payload，ramoops，原生 UFS）：https://github.com/aditya-dumps/hakios-beryl
- beryl 硬件事实表（本报告 §1.2 的常量来源之一）：https://github.com/aditya-dumps/hakios-beryl/blob/master/docs/beryl-facts.md
- beryl bring-up 计划（fbdiag / ramoops 验收标准）：https://github.com/aditya-dumps/hakios-beryl/blob/master/docs/beryl-plan.md
- `yashipashi/miOS`（MT6855，XNU/iOS，声称已进 SpringBoard，置信度中低）：https://github.com/yashipashi/miOS
- `halal-beef/Mu-Mediatek`（WIP）：https://github.com/halal-beef/Mu-Mediatek
- `WP4Android/edk2-mediatek`：https://github.com/WP4Android/edk2-mediatek

**Renegade / 骁龙对照**
- `edk2-porting/edk2-msm`：https://github.com/edk2-porting/edk2-msm
- Renegade 设备支持矩阵（OnePlus 6/sdm845 的 UFS/GPU/Wi-Fi 状态）：https://github.com/edk2-porting/renegade-project.org/blob/master/devices.json

**MTK 解锁 / LK 工具**
- `R0rt1z2/liblk`：https://github.com/R0rt1z2/liblk
- `kasnria001/pwnage24mtk`（Preloader 对 `bl2_ext`/`lk`/`atf` 的 ASN.1 验签缺陷）：https://github.com/kasnria001/pwnage24mtk

**Windows on ARM / 驱动现实**
- Microsoft StorUFS（`storufs.sys`，Windows 10+）：https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/storufs-feature-support
- Microsoft USB host 栈（仅 xHCI/EHCI/OHCI/UHCI）：https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/usb-3-0-driver-stack-architecture
- Arm Base Boot Requirements（UEFI + ACPI 要求）：https://documentation-service.arm.com/static/661e74f45d66282bc2cf9cbc
- Linux `drm/imagination` 支持的核心（不含 BXM-8-256）：https://docs.kernel.org/gpu/imagination/index.html
- Mesa PowerVR 状态（BXM-8-256 Vulkan N/A）：https://docs.mesa3d.org/drivers/powervr.html

---

## 附录 A：被核查/被证伪的常见说法

| 说法 | 结论 |
|---|---|
| "联发科 Chromebook 用 EDK2，所以 MTK 有 UEFI 基础" | ❌ 证伪：Chromebook 用 coreboot + TF-A BL31 + depthcharge，且上游 `edk2-platforms` 无 MediaTek 目录（§2.1）。 |
| "TF-A 支持 MT8195，MT6855 差不多能用" | ❌ 不成立：TF-A 的 MTK 端口全是 Chromebook/平板 SoC，且 BL2 是 coreboot；手机 SoC（含 MT6855）零支持。 |
| "MT6833 上 LK 能直接跳 BootShim+UEFI" | ❌ 实测失败：固定 ~30 秒复位，作者已放弃（[记录](https://github.com/stanveyjiang/uefi-camellia/blob/main/BOOT-IMAGE.zh-CN.md)）。 |
| "MT6835 平板 UEFI 已能跑系统" | ⚠️ 部分真：UEFI 能进菜单、显示、按键，**但不驱动 UFS、无 ACPI、XNU 交接未做**（[repo](https://github.com/LittleStar-OuO/uefi-tb365fc)）。 |
| "MT6897 已经从 UFS 启动 Arch，所以 UFS 问题解决了" | ⚠️ 不可外推：那是单机型逆向的**只读、LUN 2 硬编码**驱动，且 `ExitBootServices` 前要摘控制器（[architecture.md](https://github.com/djpallax/tb375fc-boot-manager/blob/main/docs/architecture.md)）。 |
| "MTK 上 WoA 已经有人搞出来" | ❌ 未见公开可安装案例；最新 MT6897 项目自述 "Public installation is not available yet"。 |
| "beryl 上没人碰过 UEFI/裸机" | ❌ 有人碰过：`hakios-beryl` 已在 beryl 上跑通"LK→裸机 payload→ramoops/framebuffer"；`miOS` 走 LK→loader→XNU。这些都**不是** UEFI，但提供了本机可复用的常量、调试方法与 UFS 访问代码。 |

## 附录 B：本报告的置信度说明

| 结论 | 置信度 | 依据 |
|---|---|---|
| 上游 EDK2/TF-A 不支持 MT6855 及手机 SoC | **高** | 直接读上游目录/文档 |
| MTK 手机 UEFI 只能"LK 当第一级" | **高** | 三个独立项目（edk2-mtk / camellia / tb365fc）做法一致；唯一"无 LK"方案不存在 |
| beryl 的 LK→自建 payload 可行 | **中高** | hakios-beryl 的 fbdiag/mtkloader 已在该机型上跑；但依赖其自述，未独立复现 |
| beryl 能用"gzip/lz4 FD 当 boot v4 kernel"进 UEFI | **中** | MT6835 已验证同法；MT6833 用 BootShim 变体失败；beryl 未验证 → 必须实测 |
| UFS DXE 工作量 2–4 PM | **中** | 基于 MT6897 先例 + hakios 已有裸机 UFS 代码，个体差异大 |
| WoA 不可行 | **高** | GPU/USB/Wi-Fi 三项硬缺失，均可从官方文档与硬件事实推出 |
| miOS 的 iOS 16 状态 | **低–中** | 单作者、AI 辅助、无第三方复现，仅作为"生态存在"的证据引用 |

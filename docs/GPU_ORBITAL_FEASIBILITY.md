# beryl / MT6855 的 PowerVR BXM-8-256 3D 加速可行性 与 Orbital 适配评估

> 目标机型：Xiaomi Redmi Note 14 5G（`beryl`，MT6855 / Dimensity 7025-Ultra）
> 现状：mainline Linux `7.4.0-rc6` + Debian 13 arm64，零 Android 用户态，`simpledrm` + `fbcon`
> 本文所有"外部事实"均给出 URL；"推断/判断"均标注置信度（高 / 中 / 低）。
> 评估日期：2026-12-10；**更新日期：2026-12-11**（新增 §1.8：Mesa 已合入 BXM-8-256
> device info、vendor DDK 25.1 KM 源码公开；结论从"固件无解"改为"两条路，均未通"）

---

## 0. 结论摘要

**一句话结论：Orbital 跟 GPU 完全无关，它是 Qt 6/QML 仪表盘；今天就能在这台手机上用 `simpledrm + /dev/fb0 + Qt 软件渲染` 跑起来，2–5 人日。而"PowerVR 3D 加速"和"真 KMS"是两条独立的、以人月计的上游工程。GPU 路线所需的 OSDDK 固件仍然拿不到，但 2026-12 出现了两个转折：Mesa 已合入 BXM-8-256 的 device info（Imagination 官方在推进 Volcanic），且 vendor DDK 25.1 的完整 KM 源码是公开的、与我们手上的 `rgx.fw` 同版——多了一条不依赖 OSDDK 固件的路线。**

三条关键事实（这是整个评估的地基）：

1. **我们的 GPU BVNC 是 `35.3.408.101`**，与 README 里写的 "`35.3.408.101`" 是同一个数——那不是驱动版本，是 **BVNC**。Mesa 文档明确把它归为 **B-Series / Volcanic / 35.3.408.101**，Vulkan 状态 **N/A**（[Mesa PowerVR 文档](https://docs.mesa3d.org/drivers/powervr.html)）。
2. 上游内核驱动 `drivers/gpu/drm/imagination` 的**受支持列表只有 3 颗 GPU**：`33.15.11.3`、`36.52.104.182`、`36.53.104.796`（[内核文档](https://docs.kernel.org/gpu/imagination/index.html)）。**`35.3.408.101` 不在其中**，且 Imagination 的固件仓库里**没有任何 35.x / volcanic 固件**（[imagination/linux-firmware](https://gitlab.freedesktop.org/imagination/linux-firmware)）。**更新（2026-12-11）**：Mesa 侧已先行——MR [!46720](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/46720) 于 2026-12-01 合入，加入 Volcanic 架构与 **BXM-8-256 (35.3.408.101)** 的 device info；固件仍未发布。
3. MT6855 在 mainline 里**除了本项目自己的 DTS，一行驱动都没有**：`grep -rl mt6855 drivers/ include/dt-bindings` 零命中，`clk-mt6855*`/`pinctrl-mt6855`/`mtk-scpsys-mt6855` 全部不存在；`mediatek-drm` 的 mmsys 兼容表里也没有 mt6855。

### 分级评级表

| # | 路线 | 目标产物 | 评级 | 工作量（有经验者） | 主要风险 | 建议 |
|---|------|----------|------|------------------|----------|------|
| **d** | **Orbital（软件渲染）** | 屏幕上有可交互的 Orbital 界面 | **✅ 立即可做** | **2–5 人日**（含构建/交叉编译/调参） | 触摸、亮度、LED 缺驱动（只影响功能，不影响显示） | **现在就做，这是最短路径** |
| a | 真 KMS（mediatek-drm） | `/dev/dri/card0` 变成能 modeset 的 MTK 显示控制器，替代 simpledrm | 🔶 **C（3–6 人月）** | 3–6 人月，外加 clk/pinctrl/scpsys/PMIC 前置 1–2 人月 | MT6855 用的是 MTK "mediatek_v2" 新一代显示驱动（厂商 5.2 MB / 73 个 .c），mainline 无同代对应物；DSC/CMD/DSI-PHY/面板都要重写 | 除非要做 Wayland 桌面，否则**不要先碰** |
| b | GPU 离屏渲染（无 KMS，走 mainline `powervr`） | `/dev/dri/renderD128` + Vulkan compute | 🔶 **C−（有条件）** | 电源/时钟 2–4 人周；**OSDDK 固件仍未发布** | **没有 `rogue_35.3.408.101_v1.fw`**；MFG MTCMOS 上电序列需逆向；MT6855 不在上游 BVNC 白名单 | 只值得做**探测性实验**（3–5 天）；固件到手才立项 |
| b′ | **vendor DDK 25.1 KM 移植**（用现有 `rgx.fw`，不依赖 OSDDK 固件） | `/dev/dri/renderD128` + Mesa `pvrsrvkm` winsys | 🔶 **C（数周–数月）** | DDK 25.1 源码公开且与本机固件同版；移植 + MTK glue + API 适配 | 6.12/6.18 代码移植到 7.4；`gpufreq`/GED/GPUEB 依赖要替换；Mesa DDK 25.1 ABI 补丁只在未合并的 MR 里 | 只有明确要做 GPU 时才立项 |
| c | 完整 3D 加速（DRM + Mesa pvr + Vulkan/GL） | 3D 应用跑起来 | ❌ **D（≥6 人月，且依赖厂商）** | ≥6 人月 + Mesa Volcanic 落地 + 固件公开 | 三重外部依赖（内核 Volcanic、Mesa Volcanic、固件未发布）；Mesa 对 BXM-8-256 仍是 "N/A" | 现阶段**不立项**；Mesa 已在动，等内核/固件 |
| d′ | Orbital + GPU | 用 GPU 跑 Qt Quick | ❌ **不可行/无意义** | — | Mesa pvr **只有 Vulkan、没有 GL/GLES/EGL**；Qt eglfs 需要 EGL+GBM，pvr 提供不了 | 不要在"给 Orbital 加 GPU"上投入 |

**给决策者的翻译**：想"把 Orbital 跑起来"→ 今天就能做，且**不需要** GPU、不需要 KMS。想"把 GPU 驱动起来"→ 是一个跨季度、依赖 Imagination 和上游社区的独立课题，与本机 Orbital 目标无因果关系。

---

## 1. 上游 `drivers/gpu/drm/imagination`（powervr）现状

### 1.1 代码位置、Kconfig 与依赖

树内路径：`drivers/gpu/drm/imagination/`（约 90 个文件，含 `pvr_*` 核心、`pvr_rogue_*` 寄存器/FWIF 定义、`pvr_fw_{meta,mips,riscv}.c` 三种固件处理器）。

```
config DRM_POWERVR
	tristate "Imagination Technologies PowerVR (Series 6 and later) & IMG Graphics"
	depends on (ARM64 || RISCV && 64BIT)
	depends on DRM / MMU / PM
	select DRM_EXEC, DRM_GEM_SHMEM_HELPER, DRM_SCHED, DRM_GPUVM, FW_LOADER
```
（`drivers/gpu/drm/imagination/Kconfig`）

要点：
- 模块名 `powervr`，ARM64 可用。
- **本项目 defconfig 已经打开了 `CONFIG_DRM_POWERVR=m`**（`kernel/configs/mt6855_beryl_defconfig`），但 `prebuilt/modules/` 里没有 `powervr.ko`，需要重新构建并安装模块。
- 驱动是 **render-only DRM 设备**：它**不需要任何显示控制器/KMS**，自己注册 card/render 节点。这一点非常重要——它把"GPU"和"显示"解耦，是路线 (b) 能独立存在的技术原因。

### 1.2 支持哪些 GPU（精确白名单）

| 内核文档/代码里的受支持核心 | BVNC | 状态 |
|---|---|---|
| AXE-1-16M | `33.15.11.3` | supported |
| BXM-4-64 MC1 | `36.52.104.182` | supported（2026-07 从 experimental 提升） |
| BXS-4-64 MC1 | `36.53.104.796` | supported |
| **BXM-8-256（本机）** | **`35.3.408.101`** | **不在白名单** |

证据链（三重）：
1. 文档：[docs.kernel.org/gpu/imagination](https://docs.kernel.org/gpu/imagination/index.html)（`7.4.0-rc6`）只列了上面三颗。
2. 代码：`pvr_device.c` 的 `pvr_gpu_support_level()` 用 `switch (pvr_packed_bvnc(gpu_id))` 硬编码这三个 BVNC；`default` 返回 `PVR_GPU_UNKNOWN`，随后 `pvr_check_gpu_supported()` 在未设 `exp_hw_support=1` 时直接 `-ENODEV`（`drm_err("Unknown GPU! Set 'exp_hw_support' to bypass this check.")`）。
3. 驱动 doc 注释（`pvr_drv.c`）同样只列三颗。

**结论**：本机 GPU 探针会在 `pvr_check_gpu_supported()` 阶段被拒。若用 `powervr.exp_hw_support=1` 强行越过，驱动会继续走"未知硬件"路径——但**下一步取固件就会失败**（见 1.3）。这里还有一个可调参数 `powervr.gpuid=35.3.408.101`，它只改变 BVNC 解析、不改变固件是否存在。

### 1.3 固件要求（本机最硬的阻塞点）

固件文件名是**运行时按硬件 BVNC 拼出来的**：

```c
/* pvr_device.c */
return kasprintf(GFP_KERNEL, "%s_%d.%d.%d.%d_v%d.fw", base, gpu_id->b,
                 gpu_id->v, gpu_id->n, gpu_id->c, major);
...
filename = pvr_build_firmware_filename(pvr_dev, "powervr/rogue", PVR_FW_VERSION_MAJOR /* 1 */);
```

即本机需要的文件是 **`/lib/firmware/powervr/rogue_35.3.408.101_v1.fw`**。

- 上游内核声明/分发 3 个固件：`MODULE_FIRMWARE("powervr/rogue_33.15.11.3_v1.fw")`、`rogue_36.52.104.182_v1.fw`、`rogue_36.53.104.796_v1.fw`；Imagination 的固件分支另有 `rogue_36.56.104.183_v1.fw`（BXM-4-64 的另一个 BVNC）等共 16 个文件。
- Imagination 的固件仓库里**没有任何 `35.*`、也没有任何 `volcanic_*` 文件**（全部是 `rogue_4.*/5.9/15.5/22.*/33.15/36.*`）：[gitlab.freedesktop.org/imagination/linux-firmware](https://gitlab.freedesktop.org/imagination/linux-firmware)。
- 前缀永远是 `powervr/rogue`（**驱动里根本没有 `volcanic` 前缀的分支**，全树 `grep -i volcanic` 只命中 2 处注释）。

**2026-12-11 复查**：kernel.org 与 Imagination 仓库仍无 `rogue_35.3.408.101_v1.fw`；GitHub 文件名搜索 0 命中，BVNC 只出现在各 BSP 的 DDK **KM 头文件**里（`rgxcore_km_35.3.408.101.h` / `rgxconfig_km_35.V.408.101.h`），没有任何固件二进制。获取渠道只剩两个：① 向 Imagination 提 issue（该仓库按 BVNC 受理；先例：BXM-4-64 `36.56.104.183` 于 2025-09-08 [请求（issue #12）](https://gitlab.freedesktop.org/imagination/linux-firmware/-/issues/12)，IMG 的 Alessio Belle 于 2025-09-17 提交 [`0fb5cfd8`](https://gitlab.freedesktop.org/imagination/linux-firmware/-/commit/0fb5cfd826ae848f4ab25ac43a123c611f3a9e5c) 新增 `powervr/rogue_36.56.104.183_v1.fw`，commit message 明写 `Requested by the community [1]` 并引用该 issue——**8 天 21 小时**（issue 本身至今未关）；当前 17 个 issue 中**没有** BXM-8-256 的请求）；② 不走 OSDDK，直接移植公开的 vendor DDK 25.1 KM（见 §1.8）。

**推断（高置信度）**：拿不到 `rogue_35.3.408.101_v1.fw`，内核驱动就起不来。厂商 Android DDK 里虽然可能有该 GPU 的固件（`rgx.ko`/vendor 分区里的 DDK 固件），但那是 MediaTek 私有 DDK 的固件格式/ABI，**与上游 pvr 的 `_v1` FWIF ABI 不是一回事**；能否直接互换属于**未验证、低置信度**（见 §4 路线 b 的实验建议）。

### 1.4 DT 需要哪些节点/资源

Binding：`Documentation/devicetree/bindings/gpu/img,powervr-rogue.yaml`。必填/可选字段：

| 属性 | 要求 | 说明 |
|---|---|---|
| `compatible` | 必须 | 三段式：`<vendor>,<soc>-gpu` + `img,img-<core>` + `img,img-rogue`；本机需**新增** BXM-8-256 的标识（上游 enum 里没有 `img-bxm-8-256`） |
| `reg` | 必须，1 项 | GPU 控制寄存器。**MT6855：`0x13000000`，长度 `0x100000`**（厂商 DTS `rgx@13000000`） |
| `interrupts` | 必须，1 项 | **MT6855：GIC SPI 269，`IRQ_TYPE_LEVEL_HIGH`** |
| `clocks` + `clock-names` | 必须 `core`；`mem`/`sys` 可选 | MT8173 模板用 `core`/`mem`/`sys` 三路（来自 mfgtop） |
| `power-domains` / `power-domain-names` | 可选，≤2，名字 `a`/`b` | 与 MT6855 的 **MFG1/MFG2 两个域完美对应**（`pvr_power.c` 里 `ROGUE_PD_NAMES[] = {"a","b","c","d","e"}`，并会为多余的域建立 device link） |
| `resets` | 可选，1 项 | 可选 `devm_reset_control_get_optional_exclusive()` |
| `dma-coherent` | 可选 | 厂商 GPU 通常不需要 |

**树内现成的 MediaTek 模板**（`arch/arm64/boot/dts/mediatek/mt8173.dtsi`）：

```dts
gpu: gpu@13000000 {
        compatible = "mediatek,mt8173-gpu", "img,img-gx6250", "img,img-rogue";
        reg = <0 0x13000000 0 0x10000>;
        interrupts = <GIC_SPI 217 IRQ_TYPE_LEVEL_LOW>;
        clocks = <&mfgtop CLK_MFG_G3D>, <&mfgtop CLK_MFG_MEM>, <&mfgtop CLK_MFG_AXI>;
        clock-names = "core", "mem", "sys";
        power-domains = <&mfgtop>, <&mfgtop>;
        power-domain-names = "a", "b";
};
```

注意：**MT8173 的 GPU 基址也是 `0x13000000`**——MediaTek 把这颗 GPU 放在几乎所有 SoC 的同一位置（MT8195 的 Mali 也是 `gpu@13000000`），这对写 DT 是好消息。

配套的电源/时钟"顶层"驱动同样是现成模板：`drivers/clk/mediatek/clk-mt8173-mfgtop.c`。它是一个**clock provider + genpd 的二合一驱动**，里面就是 GPU 上电那套"魔法数"：

```c
/* clk_mt8173_mfgtop_power_on() */
regmap_write(map, MFG_ACTIVE_POWER_CON0, ...);   /* rst/clk 延迟 */
regmap_write(map, MFG_ACTIVE_POWER_CON1, ...);   /* iso/isooff/rst 延迟 */
regmap_write(map, 0xe0, 0x7a710184);             /* core switch 序列 */
regmap_write(map, 0xe4, 0x835f6856);
regmap_write(map, 0xe8, 0x002b0234);
regmap_write(map, 0xec, 0x80000000);
regmap_write(map, 0xa0, 0x08000000);
```

**这说明：MediaTek 的 PowerVR GPU 上电不是"打开 MTCMOS + 开时钟"这么简单，还有一组厂商私有的"core switch / RPC"序列。** MT6855 上对应的是 `MFG_RPC`（`0x13f90000`）和 `MFG_TOP_CONFIG`（`0x13fbf000`，即 G3D_CONFIG）——这些寄存器语义**没有公开文档**，只能从厂商 DDK/GPUEB 固件或逆向得到（**这是路线 b 的第二大风险，中高置信度**）。

### 1.5 驱动内部要点（影响移植难度）

- 运行时 PM + 自动挂起（50 ms），`pvr_power_domains_init()` 通过 `of_count_phandle_with_args("power-domains")` 取域数量，>1 时用 `dev_pm_domain_attach_list()` + `device_link_add()` 串成层级。
- 需要 **GPU 自己的 MMU/GPUVM**（`DRM_GPUVM`），不依赖系统 IOMMU；也就是说**没有 MTK SMMU/M4U 驱动，理论上也能跑**（MT8173 的 GPU 节点就没有 `iommus`）。这对我们把工作量控制在"电源+时钟"很关键。
- 固件里的 device info（feature/quirk bitmask）是**运行时从固件读**的，所以"换一颗 BVNC 的白名单"本身不够——固件必须精确匹配。
- 支持三种固件处理器：META（Rogue 为主）、MIPS、RISC-V（`has_riscv_fw_processor`）。**Volcanic 走 RISC-V 固件**，代码框架有（`pvr_fw_riscv.c`），但**没有任何一颗 Volcanic GPU 被加入白名单/固件清单** → 结论：**内核侧对 Volcanic 只是"预留了地基"，不可用**（高置信度）。

### 1.6 Mesa 侧（Vulkan `pvr`）

来源：[docs.mesa3d.org/drivers/powervr.html](https://docs.mesa3d.org/drivers/powervr.html)

| Product | Series | Architecture | BVNC | Vulkan |
|---|---|---|---|---|
| AXE-1-16M | A | Rogue | 33.15.11.3 | 1.2 |
| AXM-8-256 | A | **Volcanic** | 30.3.408.101 | **N/A** |
| BXM-4-64 | B | Rogue | 36.52.104.182 / 36.56.104.183 | 1.2 |
| **BXM-8-256** | **B** | **Volcanic** | **35.3.408.101** | **N/A** |
| BXS-4-64 | B | Rogue | 36.53.104.796 | 1.2 |

关键点：

- **Mesa 认识我们这颗 GPU**：`src/imagination/common/device_info/bxm-8-256.h` 存在（Copyright 2026），内容为 `.device_id = 0x35010101, .public_name = "BXM-8-256", .arch = PVR_DEVICE_ARCH_VOLCANIC`，BVNC `b=35, v=3, n=408, c=101`，quirk `brn70165`/`brn74056`。→ [raw 链接](https://gitlab.freedesktop.org/mesa/mesa/-/raw/main/src/imagination/common/device_info/bxm-8-256.h)
- 这不是社区补丁：**Imagination 的 Frank Binns 在 2026-12-01 把 Volcanic 架构和 BXM-8-256/AXM-8-256 device info 合入 Mesa main**（[MR !46720](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/46720)，commit `pvr: add device info for BXM-8-256 (35.3.408.101)`），MR 描述写明是"两颗我们正在支持（working to support）的 Volcanic 核"。Mesa 文档现在把 BXM-8-256 列在 *currently in active development*，不是 unsupported。
- 但 **Vulkan 列是 N/A**，即"没有任何 Vulkan 版本通过 conformance"，必须 `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1` 才允许启动，官方措辞是"可能不稳定/花屏"。
- **Mesa pvr 只有 Vulkan，没有 GL/GLES/EGL gallium 驱动**（Mesa 的 PowerVR 是 Vulkan-only）。→ **不能给 Qt/eglfs 提供 EGL/GLES**，这是路线 d′ 直接被判死的根本原因。
- Mesa 树内有两套 winsys：`winsys/powervr`（mainline `DRM_IOCTL_PVR_*`）和 `winsys/pvrsrvkm`（DDK `DRM_IOCTL_SRVKM_*`，`src/imagination/vulkan/winsys/pvrsrvkm/`）。后者说明 Mesa 本身就能驱动 **vendor DDK 内核模块**——这是 §1.8 路线 b′ 的技术基础。
- 发行版现实：**Debian 13 (trixie) arm64 的 `mesa-vulkan-drivers` 里没有 `libvulkan_pvr.so`**（文件列表只有 broadcom/freedreno/gfxstream/**lvp**/nouveau/panfrost/radeon/virtio；`packages.debian.org` 内容检索 `libvulkan_pvr.so` 在 trixie/arm64 无结果）。→ 想用 pvr 必须**自己编 Mesa**（≥ 含该 device_info 的版本），并接受"broken driver"开关。

### 1.7 上游进度参考（Mesa 已覆盖本机，内核还没有）

- 驱动在 **Linux 6.8** 合入（Rogue，ARM64），后续扩展到 RISC-V（TH1520/BXM-4-64，14 个补丁）——[Phoronix/Design&Reuse 摘要](https://www.design-reuse.com/news/16645-imagination-powervr-driver-being-extended-to-work-on-risc-v)。
- 2026-07 有人把 **BXM-4-64 MC1 从 experimental 提升为 supported**（Vulkan CTS 1.4.5.3 只剩少量失败，固件已上游）——[lkml 补丁](https://lkml.iu.edu/hypermail/linux/kernel/2607.2/07469.html)。
- 这些都**不覆盖 Volcanic / BXM-8-256**。Mesa 侧已在 2026-12 合入 `bxm-8-256.h` 的 device info，但**内核侧还没有任何 BXM-8-256/Volcanic 补丁**。

### 1.8 2026-12 的新进展（2026-12-11 复查）

这一节改变了 §0/§4 的取舍，按重要性排序：

1. **Mesa 已官方支持本机 GPU 的 device info**：MR [!46720](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/46720)（Imagination，2026-12-01 合入 main）加入 Volcanic 架构 + BXM-8-256 (`35.3.408.101`) / AXM-8-256 (`30.3.408.101`)；文档分类是 *active development*，Vulkan 仍 `N/A`。**内核侧未跟进**：`pvr_gpu_support_level()` 仍是 3 个 Rogue BVNC。2026-10/11 有一组 IMG 的 "META firmware header arch-independent" 补丁，是否直接为 Volcanic 固件铺路尚未确认。
2. **固件仍不存在**（§1.3 已复查）：`rogue_35.3.408.101_v1.fw` 在 linux-firmware、Imagination 仓库、GitHub、搜索引擎均 0 命中；`35.3.408.101` 只出现在 DDK 的 KM 头文件里。
3. **vendor DDK 25.1 KM 源码是公开的，且与本机固件完全同版**：`m25.1RTM6715691`，`include/config_kernel_user_mt6855.h` 直接选择 `cores/rgxcore_km_35.3.408.101.h`，并带 `services/system/volcanic/rgx_mtk/mt6855/mtk_mfgsys.c` 平台 glue。可用的镜像：
   - [YaAlex3/kernel_xiaomi_tanzanite-mediatek_modules](https://github.com/YaAlex3/kernel_xiaomi_tanzanite-mediatek_modules/tree/lineage-24.0/gpu/gpu_rgx/m25.1RTM6715691)（`lineage-24.0`）
   - [mt6789-transsion/android_vendor_mediatek_kernel_modules-6.12](https://github.com/mt6789-transsion/android_vendor_mediatek_kernel_modules-6.12/tree/lineage-23.2/gpu/gpu_rgx/m25.1RTM6715691)
   - `ramabondanp/alps-vendor_mediatek_kernel_modules` 分支 **`x6871-android17-6.18`**（2026-12-10 更新）——说明这版 DDK 已被维护到 6.18，向 7.4 移植的 API 跨度可控。

   → **这是不依赖 OSDDK 固件的替代路线（b′）**：把 DDK 25.1 KM 编到 7.4，用现有 `rgx.fw`（本机 sha256 `184e4c15…`）启动。代价是 `gpufreq`/GED/GPUEB 平台依赖、PDVFS 和 API 适配，工作量按周–月计。
4. **Mesa 已有 `winsys/pvrsrvkm` 后端**（`DRM_IOCTL_SRVKM_*`，与 mainline `DRM_IOCTL_PVR_*` 并列）。社区 MR [!45578](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/45578)/!45579（分支 `bxm-ddk25-offline`）为它补 DDK 25.1 的 PMR ABI，并从 `pvrsrvkm.ko` 校对 BXM-8-256 的 feature table（`num_clusters=1`、`slc_cache_line_size=1024`、tile 32×32）。MR 未合并，但证明"DDK 25.1 KM + Mesa + BXM-8-256"这个组合有人跑过。
5. **结论**：(a) 仍卡在 IMG 的 OSDDK 固件；(b′) 是真实的替代，但属于"移植一个厂商 DDK"级别的工作，不是探测性实验。固件请求依然是最便宜的一步。

---

## 2. MT6855 侧缺什么（附证据与工作量）

### 2.1 厂商 DTS 给出的"硬件真相"（关键证据）

来自厂商 GPL 源码 `beryl-u-oss/arch/arm64/boot/dts/mediatek/mt6855.dts`：

```dts
rgx: rgx@13000000 {                     /* GPU 本体 */
    compatible = "mediatek,rgx";
    clock-frequency = <480000000>;      /* 480 MHz 默认点 */
    interrupt-names = "RGX";
    interrupts = <GIC_SPI 269 IRQ_TYPE_LEVEL_HIGH 0>;
    reg = <0 0x13000000 0 0x100000>;    /* 1 MB 寄存器窗口 */
    ged-supply = <&ged>;
};

gpufreq: gpufreq {                      /* GPU DVFS 用到的全部侧向资源 */
    reg = <0 0x13fbf000 0 0x1000>,      /* MFG_TOP_CONFIG (G3D_CONFIG) ← GPU 时钟门控 */
          <0 0x13fa0000 0 0x10000>,     /* MFG_PLL  (MFGPLL + MFGSCPLL) */
          <0 0x13f90000 0 0x10000>,     /* MFG_RPC  (GPU 私有电源/复位控制) */
          <0 0x1c001000 0 0x1000>,      /* SLEEP / scpsys */
          <0 0x1021c000 0 0x1000>, <0 0x10270000 0 0x1000>, <0 0x10351000 0 0x1000>, /* EMI cfg */
          <0 0x10001000 0 0x1000>,      /* INFRACFG_AO（总线保护） */
          <0 0x11c10000 0 0x1000>,      /* EFUSE（速度 bin / 电压校准） */
          <0 0x13fcf000 0 0x1000>;      /* MFG_CPE_SENSOR */
    _vgpu-supply  = <&mt6363_vbuck5>;
    _vsram-supply = <&mt6369_vsram_core>;
};
```

电源域（`beryl-u-oss/include/dt-bindings/power/mt6855-power.h`）：`MT6855_POWER_DOMAIN_MFG1 = 16`、`MFG2 = 17`。
厂商 scpsys 数据（`drivers/soc/mediatek/mtk-scpsys-mt6855.c`）：

```c
[MT6855_POWER_DOMAIN_MFG1] = { .name="mfg1", .sta_mask=GENMASK(31,30), .ctl_offs=0xEBC,
    .sram_pdn_bits=GENMASK(8,8), .sram_pdn_ack_bits=GENMASK(12,12),
    .bp_table = { BUS_PROT_IGN(IFR, 0x0CA4,0x0CA8,0x0CA0,0x0CAC, TOP_AXI_PROT_EN_MD0_MFG1),
                  BUS_PROT_IGN(IFR, 0x0C64,0x0C68,0x0C60,0x0C6C, TOP_AXI_PROT_EN_EMISYS0_MFG1), ... } },
[MT6855_POWER_DOMAIN_MFG2] = { .name="mfg2", .sta_mask=GENMASK(31,30), .ctl_offs=0xEC0, ... },
```

→ **MFG1 的总线保护包含 EMI（EMISYS0）位**，这在上游是有先例的（`drivers/pmdomain/mediatek/mt6858-pm-domains.h` 里就是同一组 `0x0c64/0x0c68/0x0c6c` 偏移 + `BUS_PROT_WR(EMI, ...)`）。**好消息**。

### 2.2 缺失项清单

| 缺失项 | mainline 现状 | 模板/参考 | 难度 | 工作量 | 是否 GPU 必需 |
|---|---|---|---|---|---|
| **MFG 时钟门控（mfgcfg）** | 无 | `clk-mt8195-mfg.c`：**同为 `0x13fbf000`、同一套 `set 0x4 / clr 0x8 / sta 0x0` 门控寄存器、只有 `CLK_MFG_BG3D` bit0** | 低 | **2–4 人日** | ✅ 必需 |
| **MFGPLL / MFGSCPLL（`0x13fa0000`）** | 无（厂商 `clk-mt6855.c` 里只有 `mfg_ao_plls[]`） | mainline `clk-mtk` PLL 通用框架 + `mt6855_pll_registration()` | 中 | 3–7 人日（含 parent mux `mfg_main/sub/ref_sel`） | ✅ 必需 |
| **scpsys MFG1/MFG2 + 总线保护** | 无 | `mt6893-pm-domains.h`（MFG0/MFG1）、`mt6858-pm-domains.h`（含 EMI 保护） | 中 | **5–10 人日** | ✅ 必需 |
| **GPU 上电/corerswitch 序列（MFG_RPC `0x13f90000`）** | 无 | `clk-mt8173-mfgtop.c` 的"魔法数"是唯一先例 | **高** | **1–3 人周（含逆向/试错）** | ✅ 必需（除非 Bootloader 已放开） |
| **VGPU/VSRAM 稳压器** | 无 MT6363/MT6369 支持 | 需要 mainline MT6363 PMIC regulator + SPMI | 中高 | 2–4 人周（顺带把 RTC/充电也解决） | ⚠️ 若固定频点+默认电压，**可以先不做** |
| **EFUSE（`0x11c10000`）速度 bin / OPP** | 无 nvmem | 厂商 `gpufreq_mt6855.c`（3421 行，含 `__gpufreq_asensor_read_efuse`） | 中 | 1–2 人周（仅 DVFS 需要） | ❌ 基础功能不需要 |
| **GPU DVFS/GPUEB** | 无 | 厂商 `gpufreq/v2` 共 ~5.5k 行 + GPUEB 协处理器固件 | **高** | **1–2 人月** | ❌ 先固定 480 MHz |
| **IOMMU / M4U** | 无 mt6855 iommu | 上游 `mtk_iommu` | 中 | 1–2 人周 | ❌（powervr 用自己的 GPUVM，MT8173 无 iommus） |
| **GPU 固件 `rogue_35.3.408.101_v1.fw`** | **仍不存在（2026-12-11 复查）** | 需 Imagination 发布；或路线 b′ 用现成 `rgx.fw` + DDK 25.1 KM | **路线 a 阻塞** | 不可控 | 路线 a 必需；**b′ 不需要** |
| **DT 节点 + compatible** | 无 | mt8173 节点 | 低 | 1–2 人日 | ✅ |
| **mediatek-drm（显示/KMS）** | 无 mt6855 mmsys | 无同代 mainline 对应物（厂商 `mediatek_v2` 5.2 MB） | **很高** | **2–5 人月** | ❌（属路线 a，与 GPU 解耦） |

### 2.3 核心判断：**"靠 Bootloader 留下的状态"这招对 GPU 不成立**

这是本报告最重要的技术判断，请重点看：

- **显示能"白嫖"**是因为 LK 为了开机 logo/充电界面**真的把 DSI、OVL、面板时序全开了**，帧缓冲在 `0xfe0c0000` 活着，`simpledrm` 只是"接管一块已经亮的 framebuffer"。
- **GPU 没有这个待遇**。GPU 只在内核拉起 Android 显示/游戏时才需要，LK 没有任何理由给 MFG 上电。MT6855 的 MFG1/MFG2 是标准 MTCMOS（scpsys `0xEBC/0xEC0`，`sta_mask = GENMASK(31,30)`，带 bus protect），默认状态是**关断 + 总线保护拉高**。
- 后果：**未上电时去读 `0x13000000`（CORE_ID）不是"读到 0"，而是 AXI 从设备无响应 → 外部 abort / SError / 总线挂死**（MediaTek 平台常见表现是 SError panic 或整机卡死）。所以不能像 simpledrm 那样"直接 ioremap 试试"。
  **置信度：中高**（基于 MTK 平台的通用行为 + 厂商 scpsys 数据；未在 beryl 上实测）。
- 因此"GPU 只靠 bootloader 状态跑起来"的方案**不成立**；最小可行集是 **MFG1/MFG2 电源域 + mfgcfg 门控 + MFGPLL + 上电序列**四件套（大约 3–5 人周），稳压器/DVFS 可以先固定。

**如何 30 分钟内验证这个判断（安全的做法）**：见 §5 第 3 步——不 ioremap GPU，而是先读 **scpsys 状态寄存器**（`0x1c001000 + 0x16C/0x170` 的 `PWR_STA`/`PWR_STA2ND`，或 `0xEBC` 对应位）看 MFG1/MFG2 是否真的 off；再读 `0x13fbf000`（mfgcfg）门控状态位。这两个块即使域关断也可读（scpsys 常开）。

### 2.4 一个容易忽略的差异：MT6855 的显示是 "V2"

厂商树里 `drivers/gpu/drm/mediatek/mediatek_v2/` 是 MTK **新一代显示驱动**（5.2 MB、73 个顶层 .c，含 `mtk_disp_ovl/rdma/dsc/c3d/dli/dlo/inlinerotate/...`、`mi_disp`、`ca` 等）。mainline `mediatek-drm` 是**老一代 DDP** 的路线（mmsys 表里最新到 mt8195/mt8365），**没有 mediatek_v2 这一代的上游对应物**。这意味着路线 (a) 不是"加一个 compatible"，而是"把一代新的显示驱动上游化"——工作量按人月算，别按人周算（置信度：中高）。

---

## 3. Orbital 项目剖析

### 3.1 它到底是什么

[github.com/AthBe1337/Orbital](https://github.com/AthBe1337/Orbital) —— **"A lightweight, Qt-based dashboard for Linux mobile/embedded devices"**，即一个 **Qt 6 + QML 写的 Linux 手机/嵌入式仪表盘（桌面环境外壳）**。

- MIT 协议，默认分支 `master`，2026-01 创建、2026-10 最后提交，7 stars / 5 forks，语言 QML。
- 规模：`qml/` 13 个 QML、`plugins/` 若干（sound/bluetooth/modem/example-*）、`src/backend/` 若干 C++ 后端；总源码 ~870 KB。
- **它不是**：渲染引擎、不是 WebGPU/WebGL 项目、不是 GPU 驱动、不是 PowerVR 用户态、不是基准测试/demo。

功能清单（README）：CPU/内存/存储/电池环形卡、网络速率与历史曲线、亮度设置、WiFi 管理（`nmcli`）、LED/闪光灯控制、系统详情（内核版本、各核频率、top 进程、温度）、**持久化 PTY 终端**、Modem 管理（`mmcli`/NetworkManager GSM）、音量键截图。

### 3.2 它依赖什么图形 API / 后端

- 构建依赖：`Qt6 {Quick, Core, Network}` + `pkg-config libdrm`（CMakeLists 第 14/16 行）。C++17，AUTOMOC。
- **图形后端 = Qt Quick 的 scene graph（RHI）**，在 Linux 上默认走 **OpenGL(ES)**；`run.sh` 默认 `QT_QPA_PLATFORM=eglfs`，即 **EGL + GBM + DRM/KMS**。
- 唯一的"非纯 GPU"用法：`qml/LineChart.qml` 用 `Canvas`（`renderTarget: Canvas.Image`、`renderStrategy: Canvas.Threaded`）——Canvas 有软件路径，问题不大。
- 触摸/按键输入：`QT_QPA_GENERIC_PLUGINS=evdevtouch:/dev/input/event5`，电源键 `/dev/input/event0`、音量键 `/dev/input/event3`（全部可 `--xxx-path` 覆盖）。
- 显式 DRM 用法：`src/backend/DisplayBackend.cpp` 用 libdrm 枚举 connector、找 `DPMS` 属性并 `drmModeConnectorSetProperty(DPMS ON/OFF)` 做息屏；可用 `ORBITAL_DRM_DEVICE` 指定设备。

### 3.3 目标平台

README「移植说明」原话：**"目前仅在一加 6T（Snapdragon 845）上测试通过"**；移植需调 4 个参数（触摸 evdev 路径、触摸抑制 sysfs、电源/音量键、缩放因子）。GitHub 唯一 open issue 是 `#3 feat: add OnePlus 6 device support`。

→ 定性：**设备无关的 Qt 应用**，不含任何 SoC/GPU 绑定代码。这意味着"移植"= 提供 ①可用的 QPA（显示） ②evdev 输入 ③可选 sysfs（亮度/LED）。**不需要 GPU 驱动**，只要 Qt 能出画面。

### 3.4 在 beryl + mainline 上的差距表

| Orbital 需要 | beryl 现状 | 差距 |
|---|---|---|
| 一个能出画面的 QPA | `simpledrm` + `/dev/fb0`（1080×2400，stride 4352，a8r8g8b8） | ✅ **`linuxfb` 平台插件可用**（Debian `libqt6gui6` 自带 `libqlinuxfb.so`） |
| EGL/GBM + 真 KMS（eglfs 路径） | 无（simpledrm 无 render node，无 GPU） | ❌ eglfs 走不通；**换 linuxfb** |
| Qt Quick GPU 渲染 | 无 GPU | ✅ 用 **`QT_QUICK_BACKEND=software`**（CPU 光栅） |
| 触摸 evdev | `focaltech-ft3519`，`/dev/input/event2`（MT-B 10 槽） | ✅ |
| 电源/音量键 | `mtk-kpd` + `mt6363_keys` | ✅ |
| `/sys/class/backlight/*` | `/sys/class/backlight/o17-38-0c-0a`（DCS `0x51/0x53` via LK handover） | ✅ 亮度/关屏；DPMS 不可用 |
| `/sys/class/leds/*` | 部分/无 | ⚠️ 视内核 |
| NetworkManager | 有（Wi-Fi/CDC-ECM，Debian 13） | ✅ |
| ModemManager / mmcli | 无 modem 驱动（CCCI/`ccci_md_all` 未移植） | ❌ 缺（Modem 页不可用） |

**结论：显示路径完全可行（软件渲染 + linuxfb），交互与系统集成为残**。

---

## 4. 四条路线对比

### (a) 只点亮 DRM/KMS，拿到"真正的" card0（替代 simpledrm）

**先澄清一个前提**：`simpledrm` **本身就是 DRM 驱动**，所以 `/dev/dri/card0` 其实**已经存在**。真正的目标是"card0 变成 MTK 显示控制器"，从而具备：真实 atomic plane、多图层、DMA-BUF 导入、页翻转、DSI 面板控制、DPMS、亮度。**simpledrm 没有 render node，也不能被 Wayland compositor 正常使用。**

- 先决条件：clk-mt6855（topckgen/infracfg_ao/pericfg/dispsys）、scpsys DISP/MM_INFRA、`mtk_iommu` + SMI LARB（`mt6855-disp-iommu` = `iommu@1e802000`，需 larb0/1/2/4/7/9…）、`mtk-cmdq` + GCE、MUTEX、OVL/RDMA/COLOR/CCORR/AAL/GAMMA/DITHER、DSI0（`0x14017000`）、MIPI TX PHY（`0x11e50000`）、面板驱动（`dsi_panel_o17_38_0c_0a_fhdp_vdo`）；背光已通过 LK handover 工作，KMS/DPMS 仍需这些。
- 工作量：**3–6 人月**（熟手；其中前置 clk/pinctrl/scpsys 约 1–2 人月）。
- 风险：**高**。① 厂商是 "mediatek_v2" 新一代 DDP，mainline 无同代可抄；② AMOLED 面板需要 vendor 初始化序列（可从 `beryl-u-oss` 面板驱动抽取）；③ CMDQ 依赖；④ 一旦 KMS 接管失败，现有 `simpledrm` 显示也会一起没（不可回退风险 → 必须保留 `boot_a` 回滚）。
- 第一个验证手段：**不写驱动，先读寄存器**。用 `devmem`/小模块读 `0x14000000`(mmsys)、`0x14002000`(ovl0)、`0x14017000`(dsi0)、`0x11e50000`(mipi tx) 的 ID/状态寄存器，确认这些块此刻是否被 LK 供电点亮（display 域大概率是 on，这解释了 simpledrm 能用）。若可读，再验证 `disp_iommu` 是否已在翻译模式。

### (b) 不做 KMS，先把 GPU 计算/离屏渲染跑起来

**技术上这条路是成立的**：powervr 是 render-only DRM 设备，不依赖显示控制器；它自带 GPUVM，不依赖 MTK IOMMU。产物是 `/dev/dri/renderD128` + Vulkan compute/离屏渲染，结果可以用 `/dev/fb0` 手动 blit 上屏。

- 先决条件：MFG1/MFG2 + mfgcfg + MFGPLL + 上电序列（约 3–5 人周）；DT 节点 + compatible；**`rogue_35.3.408.101_v1.fw`**（截至 2026-12-11 仍不存在）；`powervr.exp_hw_support=1`；Mesa 自编译 pvr + `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1`。
- 工作量：电源/时钟 **2–4 人周**；固件 **不可控**；Mesa Volcanic 调通 **未知（N/A 状态）**。
- 风险：**极高**。三重外部依赖：**固件不公开**（阻塞）、内核不支持该 BVNC（可绕过）、Mesa Vulkan 状态 N/A（不可绕过，只能"跑起来看看"）。
- 第一个验证手段（**低成本、有价值**）：
  1. 读 scpsys 状态确认 MFG 是否 off（§2.3）。
  2. 加最小 DT 节点（`reg 0x13000000/0x100000`、`interrupts = <GIC_SPI 269 IRQ_TYPE_LEVEL_HIGH>`），`modprobe powervr exp_hw_support=1`，看是 `-ENODEV`（BVNC 检查）还是 `request_firmware` 失败。
  3. 从 stock 备份里搜固件：`find / -name "*.fw" | grep -i "rgx\|rogue\|pvr"`，看厂商 DDK 是否留了可读的 GPU 固件（**仅作 ABI 对照实验，低置信度**）。
- **判断：值得花 3–5 天做"可行性探测"，但不值得立项；2026-12 起可先做电源/时钟（不依赖固件）。**

### (b′) 移植 vendor DDK 25.1 KM（用现有 `rgx.fw`，不等 Imagination）

**这是 2026-12-11 复查后新增的路线。** 公开仓库里有与本机固件同版的 DDK 25.1 KM 源码（`m25.1RTM6715691`，`config_kernel_user_mt6855.h` → `rgxcore_km_35.3.408.101.h`），配套固件就是我们 OTA 里那份 `rgx.fw`；Mesa 上游也带 `winsys/pvrsrvkm`（DDK `DRM_IOCTL_SRVKM_*`）后端。

- 先决条件：DDK 25.1 KM 源码（§1.8 列出的三个镜像）+ `rgx.fw`/`rgx.sh`（已在 `prebuilt/firmware/powervr/`）+ MTK 平台 glue（`rgx_mtk/mt6855/mtk_mfgsys.c`）+ Mesa 的 DDK 25.1 ABI 补丁（MR !45578，未合并，需自己维护）。
- 工作量：**数周–数月**。主要成本是把 DDK 从 6.12/6.18 移到 7.4、替换 `gpufreq`/GED/GPUEB 依赖（vendor DDK 把电源/DVFS 全部委托给 MTK 私有栈），以及 PDVFS/secure-GPU 的裁剪。
- 风险：**高**。DDK 是"能编译的一大坨"而不是上游风格代码；Mesa 的 v25 winsys 补丁未合并；GPUEB 仍占着 GPU 电源状态机（§2.3）。
- 收益：**不依赖任何新的固件发布**，且走通后 Vulkan 栈（Mesa pvrsrvkm winsys）是现成的。
- **判断：只有明确要把 GPU 作为目标时才立项；与 (a) 共享 MFG 电源/时钟前置，可以先把那部分做掉。**

### (c) 完整 3D 加速（DRM + Mesa pvr + Vulkan/GL）

- 先决条件：(b) 全通 + Mesa pvr 对 Volcanic 真的能跑 + （若要 GL/GLES/EGL）**上游根本没有** → 只能 Vulkan。2026-12 起 Mesa 侧依赖已减半：device info + Volcanic 架构已进 main（§1.6），剩下的外部依赖是**内核 Volcanic 支持 + 固件**。
- 工作量：**≥6 人月**，且关键路径在**外部**（Imagination 上游固件 + 内核 Volcanic 补丁 + Mesa Volcanic 成熟度）。
- 风险：**极高**，不可控。
- **判定：现阶段不立项（D）**，但已从"无解"变成"等两个上游件"。且即使成功，也**不能**让 Orbital 用上（无 EGL/GLES）。若真要做 3D 桌面，正确顺序是 (a) 之后再谈 (c)，因为 Wayland/合成器离不开 KMS。

### (d) 跑起 Orbital

- 先决条件：Qt6（base/declarative）+ `libdrm-dev`；`simpledrm` 的 fb0；`QT_QPA_PLATFORM=linuxfb`；`QT_QUICK_BACKEND=software`；合适的 scale（默认 2.2 是按 6T 1080p 调的，本机 1080×2400 需要按 DPI 调，建议先试 `--scale 1.6~2.2`）。
- 工作量：**2–5 人日**（构建 + 上机 + 调参 + 截图验证）。若还想要触摸/亮度/LED/Modem，每项再 +1–5 人日（且触摸/亮度受驱动阻塞）。
- 风险：**低**。唯一未知是 Qt 软件渲染在 1080×2400 上的帧率。
- 第一个验证手段：**先在 x86 上用 `QT_QPA_PLATFORM=offscreen` 或 X11 跑一遍**（3 分钟），确认 Orbital 能编译、能启动、界面正常；再上手机用 linuxfb。

---

## 5. 推荐路径与第一步验证

### 5.1 推荐路径（按性价比排序）

**阶段 0（今天，1–3 天）：证明"显示 + Qt 软件栈"这条链是通的**
1. Debian 13 上 `apt install qt6-base-dev qt6-declarative-dev libgl-dev libegl-dev libdrm-dev cmake g++ git network-manager`（README 的依赖清单，`libdrm` 是 CMakeLists 硬依赖）。
2. `cmake -B build && cmake --build build -j8`，先在本机/容器用 `QT_QPA_PLATFORM=offscreen` 冒烟测试。
3. 拷到手机：`QT_QPA_PLATFORM=linuxfb QT_QUICK_BACKEND=software QT_SCALE_FACTOR=2.0 ./Orbital --scale 2.0 --screenshot-dir /root/shots`。
4. 若 linuxfb 报错，回退顺序：`-platform linuxfb:fb=/dev/fb0` → 检查 `/sys/class/graphics/fb0/{virtual_size,stride,bits_per_pixel}` → 检查 stride 4352 与 1080 的差值是否被 Qt 正确处理（必要时临时把 DT 的 `width` 改成 1088 做对照实验，仅调试用）。

**阶段 1（1–2 周）：把 Orbital 变成"能用的展示"**
- 输入：`i2c-mt65xx` 已 patch，可尝试给触摸 IC 写最小 evdev 驱动（厂商 `cust_mt6855_touch_*` 里有型号：`gt9886`/`nt36xxx` 等）；或先用 USB 键盘/串口。
- 亮度：等 KMS；短期可 skipped（Orbital 会降级）。
- 截图用音量键：需要按键驱动，短期用 `--screenshot-dir` + 定时脚本。

**阶段 2（并行、1–2 月）：把 GPU 的"基础设施"补齐（不管固件）**
1. `clk-mt6855-mfg`：直接照抄 `clk-mt8195-mfg.c`（**同基址 `0x13fbf000`、同门控布局**），先只暴露 `mfg_bg3d` 一个 gate。
2. MFGPLL/MFGSCPLL：`clk-mt6855.c` 已有厂商 PLL 表，按 mainline `clk-mtk` PLL 注册。
3. `mt6855-pm-domains.h`：抄 `mt6858-pm-domains.h`/`mt6893-pm-domains.h`，MFG1 带 EMI 总线保护（偏移已确认一致）。
4. 目标：让 GPU 域能安全上电、`devmem 0x13000000` 能读到稳定 CORE_ID（**这是里程碑，不依赖固件**）。
5. **同时**去 Imagination 要固件：`imagination/linux-firmware` 仓库对社区有先例（BXM-4-64 `36.56.104.183` 于 2025-09-08 请求，IMG 在 2025-09-17 的 commit `0fb5cfd8` 里新增，message 明写 "Requested by the community" 并引用 issue #12——**8 天 21 小时**），但截至 2026-12-11 **17 个 issue 里没有任何 BXM-8-256 请求**——先去占位，提 issue 请求 `rogue_35.3.408.101_v1.fw`；也可以在 Mesa MR [!46720](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/46720) 下问 IMG（Frank Binns / Nick Hamilton）内核与固件计划，或去 `#powervr`（OFTC）问。**这是解掉 (a)/(c) 最便宜的一步，务必先做。** 若不发固件，备选是 (b′) 移植公开的 DDK 25.1 KM。

**阶段 3（仅当"要 Wayland 桌面"才做）：mediatek-drm**
- 不建议在阶段 0–2 之前动。若要做，先做纯寄存器级验证（§4 a 的验证手段），再决定是否投入人月。

### 5.2 立即可执行的三条验证（按顺序，30 分钟级）

**① 确认 "Orbital 不需要 GPU"（5 分钟）**
在 x86 上 `QT_QPA_PLATFORM=offscreen` 起 Orbital，`QT_LOGGING_RULES="qt.quick.*=true"` 观察是否走 software backend；在手机上同理。若界面出来 → Orbital 目标已达成大半。

**② 确认 simpledrm 的真实能力边界（10 分钟）**
```bash
ls -l /dev/dri/            # 预期只有 card0（无 renderD128）
cat /sys/class/drm/card0-*/status
modetest -M simpledrm 2>/dev/null | head -40   # 需要 libdrm-tests
cat /sys/class/graphics/fb0/{virtual_size,stride,bits_per_pixel}
```
预期：`card0` 存在但无 render node → **eglfs 不可用**，`linuxfb` 可用。这直接决定 Orbital 必须换 QPA。

**③ 验证"MFG 域在 boot 后是关的"（15 分钟，只读，安全）**
```bash
# scpsys(SLEEP) 0x1c001000: MFG1 ctl_offs 0xEBC / MFG2 0xEC0 的 PWR_STA 位(31:30)
devmem 0x1c001000+0x16c 32   # PWR_STA
devmem 0x1c001000+0x170 32   # PWR_STA2ND
devmem 0x1c001000+0xebc 32   # MFG1 控制/状态
devmem 0x1c001000+0xec0 32   # MFG2
devmem 0x13fbf000 32         # mfgcfg 门控状态（若可读）
```
若 `sta_mask(31:30)` 显示 off → **"白嫖 bootloader 状态"方案判定不可行**，必须做 §2.2 的四件套。**（注意：千万不要在域关断时 ioremap/读 `0x13000000`，可能 SError 挂机。若一定要试，加 `panic_on_serror`/准备好重启。）**

---

## 6. 附带评估：轻量桌面（sway/weston + Wayland）的现实性

**结论：在这台机器上，Wayland 桌面的门槛比 GPU 3D 更高，因为它先要 KMS。**

| 条件 | 现状 | 说明 |
|---|---|---|
| KMS + atomic + plane | ❌ 只有 simpledrm（单 plane、无 render node） | wlroots/sway 的 DRM 后端需要能 modeset 的 KMS + GBM/或 dumb buffer 路径；simpledrm 下**理论上**可用 `WLR_RENDERER=pixman` 跑，但**未验证、且没有硬件光标/多平面**（置信度：低） |
| 输入 | ❌ 无触摸/按键驱动 | 没有输入就没有桌面 |
| GPU 渲染（GLES） | ❌ 无任何 GLES 驱动（pvr 无 GL） | 只能 pixman/llvmpipe 软件合成 |
| 内存带宽 | ✅ 富余 | LPDDR4X 十几 GB/s；1080×2400×4B=10.4 MB/帧，30 fps ≈ 620 MB/s，纯合成压力很小 |
| CPU 光栅能力 | ⚠️ 2×A78@2.2G + 6×A55 | 1080×2400 全屏软件合成大约 10–30 fps 量级（估算，未实测）；**仪表盘够用，桌面拖窗口会卡** |
| 亮度/息屏 | ❌ | 需 KMS + 面板驱动 |
| 供电/续航 | ⚠️ | 无 GPU 省电、无 CPU DVFS（mainline 无 cpufreq/cpuidle 驱动），亮屏功耗会偏高 |

**若只想要"轻量桌面观感"而不追 Wayland**：`simpledrm + Qt/`fbcon`/`linuxfb` + Orbital` 就是最现实的形态——它本质上就是一个全屏 dashboard，比 sway 更贴合这台机器当前的能力。真要 sway，必须先把 (a) 做完（3–6 人月），再补输入和亮度，合计 **4–8 人月**，且收益（一个软件合成、无 GPU 的 sway）远低于投入。

---

## 7. 置信度与未验证项（诚实清单）

| 结论 | 置信度 | 依据 |
|---|---|---|
| BXM-8-256 = B-Series/Volcanic，BVNC `35.3.408.101` | **高** | Mesa 官方文档 + Mesa `bxm-8-256.h` 源码 |
| 上游内核不支持该 BVNC（会 `-ENODEV` 除非 `exp_hw_support=1`） | **高** | 树内 `pvr_device.c` 白名单 + 官方文档 |
| 缺 `rogue_35.3.408.101_v1.fw`，且 Imagination 仓库无 35.x 固件 | **高** | 固件仓库文件列表（2026-12-11 复查仍成立）；命名规则来自 `pvr_device.c` |
| Mesa 已合入 BXM-8-256 device info，IMG 在推进 Volcanic | **高** | MR !46720（2026-12-01 合入，IMG 作者）；Mesa 文档 *active development* |
| Mesa pvr 只有 Vulkan、BXM-8-256 状态 N/A、Debian 未打包 | **高** | Mesa 文档 + Debian 文件列表检索 |
| vendor DDK 25.1 KM 源码公开且配置匹配本机（35.3.408.101 / MT6855） | **高** | `m25.1RTM6715691` 三个公开镜像 + `config_kernel_user_mt6855.h` |
| DDK 25.1 KM 可移植到 7.4 并与 Mesa `pvrsrvkm` winsys 跑通 | **中低** | 6.18 分支 + Mesa winsys + 未合并的 MR !45578；未验证 |
| MT6855 GPU 资源（`0x13000000`、SPI 269、MFG1/2、`0x13fbf000`/`0x13fa0000`/`0x13f90000`） | **高** | 厂商 `mt6855.dts`、`mtk-scpsys-mt6855.c`（本地 GPL 源码） |
| MT6855 在 mainline 无任何驱动 | **高** | 树内 grep |
| MFG 域"默认关断"，不做电源域直接读 GPU 寄存器会挂 | **中高** | MTK 平台行为 + scpsys 数据；**未在本机实测** |
| GPU 上电需要 MFG_RPC/私有 corerswitch 序列 | **中** | mt8173 mfgtop 先例；MT6855 具体寄存器未验证 |
| 厂商 DDK 固件能否喂给上游 pvr | **低** | 未验证（b′ 不依赖此假设，它改用 vendor DDK KM） |
| Orbital 在 linuxfb + software 上 1080×2400 可用 | **中高** | Qt 支持该组合；帧率未实测 |
| 路线 (a) 3–6 人月 | **中** | 基于 mediatek_v2 规模与 mainline 无同代对应物的判断 |
| 显示相关寄存器/LK 点亮状态可读 | **中** | 推断自 simpledrm 能工作；未逐个验证 |

---

## 8. 证据索引

**本地（只读参考）**
- `kernel/configs/mt6855_beryl_defconfig`：`CONFIG_DRM_POWERVR=m`、`CONFIG_DRM_SIMPLEDRM=y`、`CONFIG_DRM_MEDIATEK=y`
- `kernel/dts/mt6855-xiaomi-beryl.dts`：`framebuffer@fe0c0000`（1080×2400、stride 4352、a8r8g8b8）
- `kernel/dts/mt6855.dtsi` / `mt6855-xiaomi-beryl.dts`：**均无 GPU/MFG 节点**（待补）
- 厂商树 `/Users/no22/.gemini/antigravity/scratch/mt6855-mainline/beryl-u-oss`：
  - `arch/arm64/boot/dts/mediatek/mt6855.dts`：`rgx@13000000`(L4240)、`gpufreq`(L4248)、`mfg_pll_ctrl`(L203)
  - `include/dt-bindings/power/mt6855-power.h`：MFG1=16 / MFG2=17
  - `drivers/soc/mediatek/mtk-scpsys-mt6855.c`：MFG1(0xEBC)/MFG2(0xEC0) + EMI 总线保护
  - `drivers/gpu/mediatek/gpufreq/v2/gpufreq_mt6855.c`（3421 行）+ `gpufreq_v2.c`（2106 行）+ `ged/`
  - `drivers/gpu/drm/mediatek/mediatek_v2/`：5.2 MB / 73 个顶层 .c
- 内核源码卷（`docker run --rm -v mt6855-linux-src:/src:ro ...`，树根 `/src/linux`）：
  - `drivers/gpu/drm/imagination/{Kconfig,pvr_device.c,pvr_drv.c,pvr_power.c,pvr_fw_riscv.c}`
  - `Documentation/devicetree/bindings/gpu/img,powervr-rogue.yaml`
  - `arch/arm64/boot/dts/mediatek/mt8173.dtsi`（GPU 节点 L1008、mfgtop L1018）
  - `drivers/clk/mediatek/clk-mt8173-mfgtop.c`、`clk-mt8195-mfg.c`、`clk-mt8196-mfg.c`
  - `drivers/pmdomain/mediatek/{mt6893,mt6858,mt8195}-pm-domains.h`、`mtk-pm-domains.h`

**外部 URL**
- 上游 powervr 驱动文档（受支持 GPU 列表）：<https://docs.kernel.org/gpu/imagination/index.html>
- 上游 binding：<https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/Documentation/devicetree/bindings/gpu/img,powervr-rogue.yaml>
- Mesa PowerVR 状态表（BXM-8-256 = Volcanic 35.3.408.101，Vulkan N/A）：<https://docs.mesa3d.org/drivers/powervr.html>
- Mesa `bxm-8-256.h`：<https://gitlab.freedesktop.org/mesa/mesa/-/raw/main/src/imagination/common/device_info/bxm-8-256.h>
- Mesa MR !46720（Volcanic 架构 + BXM-8-256/AXM-8-256 device info，2026-12-01 合入）：<https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/46720>
- Mesa `winsys/pvrsrvkm`（DDK `DRM_IOCTL_SRVKM_*` 后端）：<https://gitlab.freedesktop.org/mesa/mesa/-/tree/main/src/imagination/vulkan/winsys/pvrsrvkm>
- Mesa MR !45578（DDK 25.1 PMR ABI + BXM-8-256 feature table，未合并）：<https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/45578>
- vendor DDK 25.1 KM 源码（`m25.1RTM6715691`）镜像：
  - <https://github.com/YaAlex3/kernel_xiaomi_tanzanite-mediatek_modules/tree/lineage-24.0/gpu/gpu_rgx/m25.1RTM6715691>
  - <https://github.com/mt6789-transsion/android_vendor_mediatek_kernel_modules-6.12/tree/lineage-23.2/gpu/gpu_rgx/m25.1RTM6715691>
  - <https://github.com/ramabondanp/alps-vendor_mediatek_kernel_modules/tree/x6871-android17-6.18/gpu/gpu_rgx/m25.1RTM6715691>
- Imagination 固件请求先例（BXM-4-64 `36.56.104.183`）：<https://gitlab.freedesktop.org/imagination/linux-firmware/-/issues/12>
- linux-firmware `powervr` 提交历史（2026-07-15 更新 BXM-4-64 固件）：<https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/log/powervr>
- Imagination 固件仓库（无 35.x）：<https://gitlab.freedesktop.org/imagination/linux-firmware>
- BXM-4-64 提升为 supported 的补丁（2026-07）：<https://lkml.iu.edu/hypermail/linux/kernel/2607.2/07469.html>
- PowerVR 驱动 6.8 合入 + RISC-V 扩展：<https://www.design-reuse.com/news/16645-imagination-powervr-driver-being-extended-to-work-on-risc-v>
- MT6855 在 lore 上的全部命中（仅 4 条，且只有 mt6895 评审里的顺带提及）：<https://lore.kernel.org/all/?q=mt6855>
- MT6895 clk 评审线程（提到"MT6855 的 vendor 驱动"作为参照）：<https://lists.openwall.net/linux-kernel/2026/12/09/1426>
- Debian trixie arm64 `mesa-vulkan-drivers` 文件列表（无 `libvulkan_pvr.so`）：<https://packages.debian.org/trixie/arm64/mesa-vulkan-drivers/filelist>
- Debian 检索 `libqeglfs.so`（在 `libqt6opengl6` 包，`libqlinuxfb.so` 在 `libqt6gui6`）：<https://packages.debian.org/search?searchon=contents&keywords=libqeglfs.so&mode=path&suite=trixie&arch=arm64>
- Orbital 仓库：<https://github.com/AthBe1337/Orbital>
- Qt linuxfb / eglfs 平台插件说明：<https://doc.qt.io/qt-6/linuxfb.html>、<https://doc.qt.io/qt-6/eglfs.html>

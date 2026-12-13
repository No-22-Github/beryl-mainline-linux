# DTB / DTBO 构建工具

这些脚本把 `kernel/dts/fragments/` 里的功能片段合入 stock DTB，生成可刷写的
`vendor_boot_a` 和 `dtbo_a`。它们**不编译内核、不启动 Docker、不刷机**，只做
DTS 合并、DTB/DTBO 打包和校验。

当前设备的运行时 DTB **不在 `boot_a` 的 kernel Image 里**：LK 使用
`vendor_boot_a` 的 DTB，再叠加 `dtbo_a`。所以改触摸/按键/cpufreq 等 DT 配置时，
重刷 `boot_a` 不会生效，必须更新 `vendor_boot_a` 或 `dtbo_a`。

## 依赖

```sh
dtc --version
fdtdump --version
python3 --version
```

macOS 上 `dtc`/`fdtdump` 可用 Homebrew 的 `dtc` 包；Linux 上用发行版的
`device-tree-compiler`。

## 输入

| 文件 | 是否入库 | 用途 |
| --- | --- | --- |
| `kernel/dts/stock_mt6855_beryl_simplefb.dts` | ✅ | path B 的 base DTS（反编译的原厂 simplefb DTB） |
| `kernel/dts/fragments/` | ✅ | 已验证工作片段（path A/B 通用） |
| `kernel/dts/fragments-base/` | ✅ | 先 source-merge 进 vendor_boot base 的片段（背光 dsi0 时钟桩） |
| `kernel/dts/fragments-kms/` | ✅ | KMS route 2 DSC 生产片段（只由 `build-kms.sh` 使用，不进默认构建） |
| `kernel/dts/live_mt6855_beryl.dts` | ✅ | 设备 live DT 的参考副本（只读参考，不参与构建） |
| `prebuilt/stock-dtbo_a.img` | ❌ gitignored | 原厂 `dtbo_a` 分区（MTK DT table，8 MiB），**必需** |
| `prebuilt/vendor_boot-mainline.img` | ❌ gitignored | 原厂 `vendor_boot`，仅作恢复镜像 |
| `work/recon/live-fdt.dtb` | ❌ gitignored | 从设备 dump 的 live DTB；没有时用 tracked 的 live DTS 编译 |

`prebuilt/stock-dtbo_a.img` 可以从设备 `dtbo_a` 分区提取，也可以从 OTA 包里的
`dtbo.img` 取得；它必须是带 MTK DT table 头（magic `0xd7b7ab1e`）的完整分区
镜像，不是单个 `.dtb`。

## 构建

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-flashables.sh
```

KMS route 2（DSC）DTB（当前显示路径）：

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-kms.sh
```

`build-kms.sh` 先把 `kernel/dts/fragments-kms/dts.fragment` source-merge 进
stock base（删除 `iommus`/`power-domains`/`mboxes`/GCE，补 mmsys/OVL0/DSC0/
DSI0 的 fixed-clock 桩和 OF graph），再用普通工作片段（除 `backlight-panel`）
加 `kernel/dts/fragments-kms/panel-full-init.dts.fragment` 构建：

- **path B**（vendor_boot）：KMS base + base-safe 工作片段（touch 仍走 dtbo）；
- **path A**（dtbo_a）：stock entry + `panel-full-init`（compatible、`led-en`、
  不带 `xiaomi,lk-handover`）。

输出在 `scripts/dtb/out/kms/`，不会覆盖 `scripts/dtb/out/` 下的回退镜像。
`backlight-panel` 片段会禁用 `dispsys_config` 并设置 handover，不能和 KMS
一起用。

背光回退 DTB（vendor_boot 需要 dsi0 的 fixed-clock 桩）：

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-backlight.sh
```

`build-backlight.sh` 先用 `kernel/dts/fragments-base/backlight/dts.fragment`
给 stock base 补 `mm_disp_dsi0`/`mm_dsi` fixed-clock，再调用
`build-flashables.sh`：

- **path B**（vendor_boot）：带时钟桩 + base-safe 工作片段；
- **path A**（dtbo_a）：stock entry + `touch` + `backlight-panel`（DCS 背光/关屏、
  `xiaomi,lk-handover`、禁用 `dispsys_config`）。

`fragments-base/` 不能当普通 `--fragment` 用：`build-flashables.sh` 的 path B
会先 `strip` 基座再分类，普通片段无法可靠地给已有的 dsi0 节点补时钟。
`--base` 现在会真正传给 path B 的 `merge-dts.sh`（不再只用于分类）。

只重建 base-safe 的 `vendor_boot`（不生成 dtbo）：

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-flashables.sh --skip-dtbo
```

只重建 `dtbo_a`：

```sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img \
  scripts/dtb/build-flashables.sh --skip-vendor-boot
```

常用参数：

```text
--fragment-dir DIR     追加一个片段目录（可重复；默认 kernel/dts/fragments）
--fragment FILE        追加单个片段（可重复）
--base DTS             替换 base DTS
--dtbo-image IMG       替换原厂 dtbo 镜像
--out-dir DIR          替换输出目录（默认 scripts/dtb/out）
--skip-dtbo            不生成 path A
--skip-vendor-boot     不生成 path B
```

## 输出

所有输出在 `scripts/dtb/out/`（gitignored），清单在
`scripts/dtb/out/MANIFEST.txt`：

| 文件 | 说明 |
| --- | --- |
| `dtbo_a-beryl.img` | **path A**：原厂 dtbo entry + 追加工作片段；触摸等 dtbo-owned 配置走这里 |
| `vendor_boot-mainline-merged.img` | **path B**：base DTB + base-safe 片段；LK 之后仍会重新应用原厂 dtbo |
| `dtbo_a-repacked-stock.img` | canary：原厂 entry 重新打包，不加片段（测试签名策略） |
| `dtbo_a-canary-test.img` | canary：加一个测试节点（需要 `tests/test-fragment.dts`，可选） |
| `vendor-boot/beryl-merged.dtb` | path B 实际嵌入的合并 DTB |

### 交付路径

- **path A**：`dtbo_a` 替换为“原厂 entry + 工作片段”。所有片段都会进 dtbo；
  `/delete-*` 不会生效（overlay 合并不表达删除）。
- **path B**：`vendor_boot_a` 的 base DTB 里合并“base-safe”片段（pinctrl、
  scpsys、thermal、cpufreq、keys、usb-otg 等）。依赖 dtbo 节点/属性的片段
  （如 touch）会被 `classify-fragments.py` 排除，仍走 path A。

当前真机验证组合：path B 的 `vendor_boot` + path A 的 `dtbo_a`。

## 刷写与恢复

```sh
# 建议先备份当前分区
fastboot getvar current-slot
fastboot flash vendor_boot_a scripts/dtb/out/vendor_boot-mainline-merged.img
fastboot flash dtbo_a        scripts/dtb/out/dtbo_a-beryl.img
fastboot reboot
```

恢复：

```sh
fastboot flash dtbo_a        prebuilt/stock-dtbo_a.img
fastboot flash vendor_boot_a prebuilt/vendor_boot-mainline.img
fastboot reboot
```

**不要刷** `lk_a`、`lk_b`、`preloader*`、`vbmeta`。重建后的 `dtbo_a` 不再带
MTK 签名；这台 LK-patched unlock 接受它，但如果刷入后无法启动，按上面的恢复
命令刷回原厂 `dtbo_a`，或长按音量键进 fastboot。

## 片段格式与分类

片段是普通 DTS overlay 文本：

```dts
&i2c0 {
	focaltech@38 {
		compatible = "focaltech,ft3519";
		reset-gpios = <&pio 3 1>;
	};
};
```

`classify-fragments.py` 会比较片段目标与 pristine base + stock dtbo：

- 目标 label/path 在 base DTB 中存在，且不与 stock dtbo 属性冲突 → `SAFE`，
  可进 path B；
- 依赖 dtbo 创建的节点，或覆盖 stock dtbo 的属性 → `UNSAFE`，只能进 path A；
- `/delete-property/` / `/delete-node/` 在源码合并（base DTS）里有效；
  如果 stock dtbo 会重新创建该属性/节点，则不能放 path B。

输出会明确打印每个片段是 `SAFE` 还是 `UNSAFE`，以及原因。新增片段后先看
`MANIFEST.txt` 里的分类，再决定刷哪条路径。

## 校验

脚本自身会检查：

- path A：原厂 entry 的节点/属性保持不变（只允许 `__fixups__` 等元数据增长）；
- path B：vendor_boot 头、DT table、嵌入的 DTB 与 `beryl-merged.dtb` 逐字节一致。

手工核对：

```sh
cat scripts/dtb/out/MANIFEST.txt
shasum -a 256 scripts/dtb/out/*.img
```

## WIP / 专用片段

`kernel/dts/fragments-kms/` 是 **KMS route 2 DSC 的生产片段**（`dts.fragment`
和 `panel-full-init.dts.fragment`），只由 `build-kms.sh` 专用（source-merge /
dtbo），**不要**和 `kernel/dts/fragments/` 一起传给普通 `--fragment-dir`。

`kernel/dts/fragments-wip/` 里的 `dsi-panel`、`touch-goodix` 是历史参考，见
`kernel/patches/wip/README.md`。

# WIP DTS 片段（不要使用）

这些片段只用于显示/背光实验，**不在** `scripts/dtb/build-flashables.sh` 的默认
片段目录里（默认只读 `kernel/dts/fragments/`）。它们与
`kernel/patches/wip/` 的实验补丁配套，不能和当前工作内核一起交付。

| 片段 | 用途 | 风险 |
| --- | --- | --- |
| `dsi-panel.dts.fragment` | 把 DSI0 接到 `o17_38_0c_0a` panel | 需要 panel/DSI 驱动；在 LK live DSC 流上会硬挂 |
| `panel-full-init.dts.fragment` | 完整 panel reset/init 序列 | 会破坏 LK 已初始化的 DSI 状态，整机无 USB/Wi-Fi |
| `touch-goodix.dts.fragment` | Goodix GT9896S（SPI3） | **型号错误**；实际是 FocalTech FT3519T（I2C0），已放弃 |
| `kms/dts.fragment` | mediatek-drm/mmsys/DSI 的 MT6855 节点 | 完整 KMS modeset 会重配 DSI/PHY，硬挂 |

原来的 `backlight.dts.fragment` 已晋升为工作片段：
`kernel/dts/fragments/backlight-panel/dts.fragment`（dtbo path A）+ 基座时钟桩
`kernel/dts/fragments-base/backlight/dts.fragment`（vendor_boot path B），
由 `scripts/dtb/build-backlight.sh` 构建，已真机验证亮度/关屏可用。

使用前先读 `docs/STATUS.md` §4 和 `kernel/patches/wip/README.md`；实验前备份
`boot_a`、`dtbo_a`、`vendor_boot_a`，并准备 fastboot 恢复路径。

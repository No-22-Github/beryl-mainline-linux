# WIP 显示 / 背光 / Goodix 补丁（不要默认应用）

这里的补丁来自 2026-12 的显示链路探索，**不会被**
`scripts/prepare_kernel_tree.sh` 应用：脚本只匹配 `kernel/patches/*.patch`，
不会递归进入 `wip/`。

它们和 `kernel/patches/0001–0018` 的工作系列**不能混用**：部分补丁修改同一批
DRM/MMSYS 文件，且依赖额外的 DTS 片段和实验性 config。正确用法是单独复制到
一个临时内核树里做实验，不要留在生产树里。

## 补丁清单

| 补丁 | 内容 | 实验结果 |
| --- | --- | --- |
| `001-phy-mipi-dsi-add-mt6855.patch` | 给 `phy-mtk-mipi-dsi` 加 MT6855 | 能编译；单独使用不足以点亮 |
| `002-drm-panel-add-o17-38-0c-0a.patch` | Samsung S6E8FC3X01 / `o17_38_0c_0a` panel 驱动 | panel 能 probe 并注册 `/sys/class/backlight`；但在 LK 已有的 DSI 流上，DCS `0x51`/`0x28` 写入返回 `-ENODEV`，亮度不可控 |
| `0001-soc-mediatek-mmsys-add-mt6855.patch` | MMSYS 平台数据 | KMS 系列的一部分 |
| `0002-soc-mediatek-mutex-add-mt6855.patch` | MUTEX 平台数据 | 同上 |
| `0003-drm-mediatek-add-mt6855-mmsys-ddp.patch` | mediatek-drm 的 MT6855 DDP 表 | 同上 |
| `0004-drm-mediatek-ovl-add-mt6855.patch` | OVL 支持 | 同上 |
| `0005-drm-mediatek-rdma-add-mt6855.patch` | RDMA 支持 | 同上 |
| `0006-drm-mediatek-dsi-add-mt6855.patch` | DSI encoder 支持 | 完整 modeset 会重配 DSI/PHY，在 LK 的 live DSC 流上整机硬挂（USB/Wi-Fi 全断） |
| `0001-drm-panel-o17-align-init-with-lk-dsc-off.patch` | 让 panel init 对齐 LK 的 DSC 关闭状态 | 实验性；未解决 DSC 根因 |
| `0001-drm-panel-o17-backlight-handover-screen-off.patch` | panel handover + 背光/关屏 | 注册了 backlight，但 DCS 写入失败；不能用于生产 |
| `0002-drm-mediatek-mtk-dsi-lk-handover-vm-cmd.patch` | 尝试复用 LK 的 DSI 流发 VM 命令 | `DSI_EN` 检查失败，写命令返回 `-ENODEV` |
| `0002-drm-mediatek-mtk-dsi-quiesce-before-phy-and-bound-irq.patch` | PHY 重配前 quiesce + 有界 DSI_BUSY IRQ | 降低挂死概率，但仍会挂 |
| `0003-soc-mediatek-mmsys-mt6855-enable-disp-gates.patch` | 强制打开 DISP/DSI gate | 把 LK 的画面打成绿色条纹；重启恢复 |
| `0004-drm-mediatek-mtk-dsi-mt6855-no-shadow-bypass.patch` | DSI shadow 绕过实验 | 未解决问题 |
| `001-touchscreen-add-goodix-gt9896s.patch` | Goodix GT9896S 驱动 | **型号判断错误**：实际触摸是 FocalTech FT3519T（I2C0 `0x38`），已放弃 |
| `002-spi-mt65xx-mt6983-clock-fallback.patch` | SPI7 / 红外的时钟兜底 | 与显示无关，暂未纳入工作系列 |

## 根因

面板是 Samsung `S6E8FC3X01`（LK 名 `s6e8fc3`），LK 初始化 DSI 时保持 **DSC**
开启，并且从不关闭。主线 `mtk_dsi` 没有 DSC 支持；在 LK 的 live stream 上
重新初始化 panel 或重配 DSI PHY 会破坏显示控制器状态，导致硬挂。仅注册
panel 驱动也不够：DSI 命令通道（VM 命令）没有处于可用状态。

## 安全要求

- 这些补丁可能让整机无 USB/Wi-Fi，只能长按电源重启或音量键进 fastboot。
- 实验前备份 `boot_a`、`dtbo_a`、`vendor_boot_a`；实验后用
  `fastboot flash` 恢复，不要把实验镜像留在设备上。
- 不要为了“让背光出现”去强制打开 MMSYS/DSI gate：已实测会破坏 LK 画面。
- 退出条件：实现 DSC（或让内核在冷启动时完整初始化 DSI/panel），
  并且有可回滚的 panel/PHY 初始化序列；在此之前保持 `simpledrm`。

# WIP 显示 / 背光 / Goodix 补丁（不要默认应用）

这里的补丁来自 2026-12 的显示链路探索。**背光/DSI handover 已经晋升**到
`kernel/patches/0022–0024`，由 `scripts/prepare_kernel_tree.sh` 正常应用；
本目录只保留仍未并入工作系列的 KMS/DSC 实验。

晋升的补丁：
- `0022-phy-mipi-dsi-add-mt6855.patch`（原 `001-phy-*`）
- `0023-drm-mediatek-mt6855-dsi-lk-handover.patch`（原 `work/kms/patches/0006`
  + `0002-...lk-handover-vm-cmd`，DSI_EN 检查放宽为 DSI_START）
- `0024-drm-panel-o17-backlight.patch`（原 `002-...panel` +
  `0001-...backlight-handover`，含最小亮度 floor）

这些补丁和 `kernel/patches/0001–0021` 一样由 `prepare_kernel_tree.sh` 应用。
下面的 KMS/DSC 实验仍**不能**混入生产树：它们修改同一批 DRM/MMSYS 文件，
且需要额外的 DTS 片段和实验 config。

## 补丁清单

| 补丁 | 内容 | 实验结果 |
| --- | --- | --- |
| `0001-soc-mediatek-mmsys-add-mt6855.patch` | MMSYS 平台数据 | KMS 系列的一部分（work/kms） |
| `0002-soc-mediatek-mutex-add-mt6855.patch` | MUTEX 平台数据 | 同上 |
| `0003-drm-mediatek-add-mt6855-mmsys-ddp.patch` | mediatek-drm 的 MT6855 DDP 表 | 同上 |
| `0004-drm-mediatek-ovl-add-mt6855.patch` | OVL 支持 | 同上 |
| `0005-drm-mediatek-rdma-add-mt6855.patch` | RDMA 支持 | 同上 |
| `0001-drm-panel-o17-align-init-with-lk-dsc-off.patch` | 让 panel init 对齐 LK 的 DSC 关闭状态 | 实验性；未解决 DSC 根因 |
| `0002-drm-mediatek-mtk-dsi-quiesce-before-phy-and-bound-irq.patch` | PHY 重配前 quiesce + 有界 DSI_BUSY IRQ | 降低挂死概率，但仍会挂 |
| `0003-soc-mediatek-mmsys-mt6855-enable-disp-gates.patch` | 强制打开 DISP/DSI gate | 把 LK 的画面打成绿色条纹；重启恢复 |
| `0004-drm-mediatek-mtk-dsi-mt6855-no-shadow-bypass.patch` | DSI shadow 绕过实验 | 未解决问题 |
| `001-touchscreen-add-goodix-gt9896s.patch` | Goodix GT9896S 驱动 | **型号判断错误**：实际触摸是 FocalTech FT3519T（I2C0 `0x38`），已放弃 |
| `002-spi-mt65xx-mt6983-clock-fallback.patch` | SPI7 / 红外的时钟兜底 | 与显示无关，暂未纳入工作系列 |

## 根因

背光已经通过 **LK video stream + DSI VM command engine** 工作（DCS
`0x51/0x53` 亮度、`0x28/0x10` 关屏、`0x11/0x29` 唤醒），panel/DSI/PHY
在 0022–0024 里。KMS/DRM 仍不可用：LK 保持 **DSC** 开启，主线 `mtk_dsi`
没有 DSC 支持；完整 modeset 会重配 DSI/PHY 并硬挂（USB/Wi-Fi 全断）。
90/120 Hz 和 DRM DPMS 也要等 KMS/DSC。

## 安全要求

- 这些补丁可能让整机无 USB/Wi-Fi，只能长按电源重启或音量键进 fastboot。
- 实验前备份 `boot_a`、`dtbo_a`、`vendor_boot_a`；实验后用
  `fastboot flash` 恢复，不要把实验镜像留在设备上。
- 不要为了“让背光出现”去强制打开 MMSYS/DSI gate：已实测会破坏 LK 画面。
- 退出条件：实现 DSC（或让内核在冷启动时完整初始化 DSI/panel），
  并且有可回滚的 panel/PHY 初始化序列；在此之前保持 `simpledrm`。

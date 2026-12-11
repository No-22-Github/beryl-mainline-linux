# WIP 补丁（不要默认应用）

KMS **route 2（DSC，60 Hz）**已经晋升到工作系列 `0026`–`0039`，由
`scripts/prepare_kernel_tree.sh` 正常应用，`scripts/dtb/build-kms.sh` 构建
对应的 `vendor_boot_a`/`dtbo_a`。本目录只保留未并入或已放弃的实验。

## 工作系列里的显示相关补丁（供查阅）

- `0022` PHY MIPI-DSI MT6855
- `0023` MT6855 DSI + LK handover
- `0024` panel + DCS 背光
- `0026` mmsys（含 OVL0→DSC0→DSI0 完整路由）、`0027` mutex、
  `0028`–`0030` DDP/OVL0/RDMA0
- `0031` DSI cold-init + 有界 IRQ
- `0032` panel 电源时序
- `0033` DCS debugfs
- `0034` KMS 下 DCS 写走 VM command engine
- `0035` LK 对齐的 panel init（B4 VINT 块、`0xb2=0x30`、140 ms）
- `0036` 首次 brightness 不重发 `0x53`
- `0037` `mtk_dsi` 发布 `dsi->dsc` 并推导 PS_WC/PS_SEL/SIZE_CON
- `0038` panel 用 `drm_dsc_config` + `drm_dsc_pps_payload_pack()` 发 PPS
- `0039` DSC encoder 由 CRTC 传入的 `drm_dsc_config` 驱动（`FIELD_PREP`）

## 剩余 WIP

| 补丁 | 内容 | 状态 |
| --- | --- | --- |
| `0003-soc-mediatek-mmsys-mt6855-enable-disp-gates.patch` | 强制打开 DISP/DSI gate | **危险**：曾把 LK 的 live 画面打成绿色条纹；仅历史参考，不要应用 |
| `001-touchscreen-add-goodix-gt9896s.patch` | Goodix GT9896S 驱动 | **型号错误**：实际是 FocalTech FT3519T（I2C0 `0x38`），已放弃 |
| `002-spi-mt65xx-mt6983-clock-fallback.patch` | SPI7 / 红外的时钟兜底 | 与显示无关，暂未纳入工作系列 |
| `0044-drm-panel-o17-refresh-modes.patch` | 90/120 Hz FFC/mode 表 | 仅参考；基于重构前的 panel 驱动，不能直接 apply。90 Hz FFC 会花屏，且 DDIC 保留高刷 trim；恢复必须**拔 USB、长按关机、再开机**（冷断电），暖重启/fastboot 清不掉。无 GPU，暂缓 |

## 安全要求

- 实验前备份 `boot_a`、`vendor_boot_a`、`dtbo_a`；准备 fastboot 恢复路径。
- 不要为了“让背光出现”去强制打开 MMSYS/DSI gate。
- KMS route 2 用 `scripts/dtb/build-kms.sh`，不要和 `backlight-panel`、
  `xiaomi,lk-handover` 混用。
- 90/120 实验后必须冷断电，否则下一次 60 Hz 启动可能花屏。

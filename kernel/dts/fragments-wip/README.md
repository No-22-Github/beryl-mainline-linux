# WIP DTS 片段

这里只保留**已放弃/历史参考**的实验片段，不参与任何生产构建。
KMS route 2（DSC）的生产片段已移到 `kernel/dts/fragments-kms/`，由
`scripts/dtb/build-kms.sh` 构建（不是 `build-flashables.sh` 的默认片段目录）。

| 片段 | 用途 | 状态 |
| --- | --- | --- |
| `dsi-panel.dts.fragment` | 旧的 DSI0 + panel 片段（仍带 `xiaomi,lk-handover`） | 参考；KMS 用 `fragments-kms/panel-full-init.dts.fragment` |
| `touch-goodix.dts.fragment` | Goodix GT9896S（SPI3） | **型号错误**；实际是 FocalTech FT3519T（I2C0），已放弃 |

背光回退片段已晋升：

- `kernel/dts/fragments/backlight-panel/dts.fragment`（dtbo path A）
- `kernel/dts/fragments-base/backlight/dts.fragment`（vendor_boot path B）

由 `scripts/dtb/build-backlight.sh` 构建，已真机验证亮度/关屏可用。

KMS 和 handover 两套片段**不能混用**：`backlight-panel` 会禁用
`dispsys_config` 并设置 `xiaomi,lk-handover`，而 KMS 需要 `dispsys_config`
和完整 panel reset/init。

实验前备份 `boot_a`、`dtbo_a`、`vendor_boot_a`；细节见
`docs/STATUS.md` §3.2/§4 和 `kernel/patches/wip/README.md`。

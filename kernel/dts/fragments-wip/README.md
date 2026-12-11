# WIP DTS 片段

KMS **route 2（DSC，60 Hz）**已经在真机上跑通，`kms/dts.fragment` 和
`panel-full-init.dts.fragment` 现在由 `scripts/dtb/build-kms.sh` 使用（不是
`build-flashables.sh` 的默认片段目录）。目录名 `fragments-wip` 是历史遗留。
其余片段仍是实验/历史参考。

| 片段 | 用途 | 状态 |
| --- | --- | --- |
| `kms/dts.fragment` | mmsys/clock/OVL0/DSC0/DSI0 节点，删除 `iommus`/`power-domains`/GCE | ✅ 被 `build-kms.sh` source-merge，route 2 DSC 已验证 |
| `panel-full-init.dts.fragment` | panel compatible、`led-en-gpios`、不带 `lk-handover`、DSC 由 panel 驱动发布 | ✅ 被 `build-kms.sh` 作为 dtbo 片段使用 |
| `dsi-panel.dts.fragment` | 旧的 DSI0 + panel 片段（仍带 `xiaomi,lk-handover`） | 参考；KMS 用上面的 full-init |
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

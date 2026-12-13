# 工作 DTS 片段

这些片段是当前**已验证工作集**，由 `scripts/dtb/build-flashables.sh` 合并到
仓库里的 stock base DTS（`kernel/dts/stock_mt6855_beryl_simplefb.dts`），
生成 `dtbo_a` 和/或 `vendor_boot_a` 的 DTB。

片段语法是普通的 DTS overlay 片段：

```dts
&label {
	property = <value>;
};

&{/path/to/node} {
	...
};
```

`/delete-property/`、`/delete-node/` 只在**源码合并**（base DTS）里有效；
写进 DTBO overlay 会被 LK 的 overlay 合并忽略，因此需要删除属性的片段必须
走 path B（vendor_boot base），不能只放 dtbo。

## 当前片段

| 片段 | 目标 | 交付路径 | 说明 |
| --- | --- | --- | --- |
| `pinctrl/dts.fragment` | `&pio` | path B（base-safe） | 补全 paris pinctrl 的 4 个 EINT bank 和 reg 列表；触摸 INT/按键依赖 |
| `scpsys/dts.fragment` | `&scpsys` | path B | 只注册 DISP / MM_INFRA / MFG1 / MFG2 四个域；**不要**加 CONN/UFS0，否则 Wi-Fi/UFS 会被 gate |
| `thermal/dts.fragment` | `&efuse`, `&lvts` | path B | MT6855 efuse/lvts 兼容串；LVTS 22 zones |
| `cpufreq/dts.fragment` | `&performance` | path B | 选择 MT6855 variant；频率表来自 LK 写入 CSRAM 的 LUT，OPP 只作板级上限文档 |
| `keys/dts.fragment` | `&keypad` | path B | AP KPD 兼容串；VOL-DOWN 走 KPD，POWER/VOL-UP 由 `mt6363_keys` 模块处理 |
| `usb-otg/dts.fragment` | `&usb` | path B | `dr_mode = "otg"`、`role-switch-default-mode = "peripheral"`；配合 MUSB/TCPC 补丁 |
| `touch/dts.fragment` | `&i2c0`, `&pio` | path A（dtbo） | FocalTech FT3519T：compatible、reset GPIO、MT6369 VTP regulator 节点；无软件坐标校准 |
| `backlight-panel/dts.fragment` | `&dsi0`, `panel1@0`, `&dispsys_config` | path A（dtbo） | DCS 背光/关屏；`xiaomi,lk-handover`；依赖 `fragments-base/backlight` 的 dsi0 时钟桩 |

`kernel/dts/fragments-base/backlight/dts.fragment` 不是普通片段：它由
`scripts/dtb/build-backlight.sh` 先 source-merge 进 vendor_boot base，再交给
`build-flashables.sh`。这样 dsi0 的 `engine`/`digital` 时钟在 base 里，而
`backlight-panel`（覆盖 stock panel/dispsys 属性）留在 dtbo_a。

KMS route 2 DSC 的**生产片段**放在 `kernel/dts/fragments-kms/`，由
`scripts/dtb/build-kms.sh` 单独构建，不进入 `build-flashables.sh` 的默认片段集：

| 片段 | 目标 | 交付路径 | 说明 |
| --- | --- | --- | --- |
| `dts.fragment` | `&mmsys`、DSI0 编码器时钟 | path B（先 source-merge 进 base） | 删除 `iommus`/`power-domains`/`mboxes`/GCE，补 OVL0/DSC0/DSI0 的 fixed-clock 桩和 OF graph |
| `panel-full-init.dts.fragment` | `panel1@0` | path A（dtbo） | 完整 panel reset/init + DSC；不带 `xiaomi,lk-handover`/`xiaomi,dsc` |

`kernel/dts/fragments-wip/` 只保留已放弃的实验片段（`dsi-panel`、
`touch-goodix`），见该目录的 README。

`build-flashables.sh` 会自动把片段分类：

- 目标 label/path 在 base DTB 中存在，且不与 stock dtbo 的属性冲突 → 可进 path B；
- 依赖 dtbo 创建的节点，或覆盖 stock dtbo 的属性 → 只能进 path A（dtbo_a）。

## 已验证组合

当前真机验证过的组合是：

- **vendor_boot**：`fragments-base/backlight`（时钟桩）+ `pinctrl` + `scpsys` + `thermal` + `cpufreq` + `keys` + `usb-otg`；
- **dtbo_a**：`touch`（FocalTech + VTP）+ `backlight-panel`（DCS 背光/关屏）。

上面是 `build-flashables.sh` 的默认组合。`fragments-kms/` 是 KMS route 2 DSC
的**生产片段**，只由 `build-kms.sh` 使用（它会跳过 `backlight-panel`，两者
互斥）；`fragments-wip/` 只有已放弃的实验片段，不要把它或 `fragments-kms/`
的内容直接加到默认构建。

## 注意

- 片段里的 `&label` 必须存在于 stock base DTB 或 stock dtbo 中；否则
  `classify-fragments.py` 会报 `label not present`。
- 改片段后必须重新生成 DTB 并重启验证；DTB 不随 kernel Image 一起更新。
- `work/recon/live-fdt.dts` 是本地从设备 dump 的参考，不入库（`work/` 被
  gitignore）；仓库内的参考副本是 `kernel/dts/live_mt6855_beryl.dts`。

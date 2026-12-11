# Base fragments（source-merge）

这些片段不是 overlay，而是先由 `merge-dts.sh` **源码合并**进 stock base
DTS，再交给 `build-flashables.sh` 打包 vendor_boot（path B）。它们不能用
`build-flashables.sh --fragment` 直接当普通片段使用：`--base` 的构建流程会先
`strip` 基座，普通片段无法可靠地给 dsi0 这类已有节点补时钟。

| 片段 | 用途 | 使用方式 |
| --- | --- | --- |
| `backlight/dts.fragment` | 给 dsi0 加 `mm_disp_dsi0`/`mm_dsi` fixed-clock，并把 `dsi0.clocks` 指到它们和 `mipi_tx_config0` | `scripts/dtb/build-backlight.sh` 先合并它，再调用 `build-flashables.sh` |

真实 gate 由 LK 打开（`clk_ignore_unused`），fixed-clock 的 435 MHz 只是名义
频率，不会写进硬件。以后有 `clk-mt6855` 后，这一层会被真实 clock provider
替代。

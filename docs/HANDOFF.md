# 交接：beryl KMS/DSC 现状（2026-12-12）

给下一个会话/agent 的交接文件。当前 **60 Hz DSC KMS 已经在真机上跑通**，
并且显示代码已完成三轮整理/主线化（DSC 数据表 → `dsi->dsc`/标准 PPS →
`drm_dsc_config` 贯通到 encoder、route 1 死代码清理、逐补丁检查脚本）。
这些改动已提交并推送（`47b850f`、`6bdcb5b`、`25b7a33`）；先读本文件，
再读 `AGENTS.md`、`docs/STATUS.md`、`docs/TECH_DEBT.md`。

## 1. 当前设备状态

- 设备运行 `7.4.0-rc6-beryl`，KMS **route 2 DSC**，1080×2400@60
- `card0-DSI-1` connected/enabled，`/proc/fb` = `0 mediatekdrmfb`
  （`fb1` 是 `simpledrm` 回退）
- `DSC_CON=0x00010081`（DSC_EN+UFOE_SEL），`PSCTRL=0x00050438`
  （PS_WC=1080、PS_SEL=5），`SIZE_CON=0x09600168`（2400×360）
- 已用摄像头确认：控制台日志、Orbital Dashboard 整屏正常；Wi-Fi/USB/
  电池/看门狗正常，`systemctl --failed` 为空
- 当前刷入的是最新代码（0001–0039）构建的 `boot_a` + build-kms 的
  `vendor_boot_a`/`dtbo_a`

## 2. 显示代码当前结构（数据流）

```
panel (drm_dsc_config o17_dsc_config)
  └─ dsi->dsc = &ctx->dsc;  + drm_dsc_pps_payload_pack()  → 0x9D/0x9E
       │
       ├─ mtk_dsi: host_attach 保存 device->dsc
       │    → PS_WC = slice_width*slice_count
       │    → PS_SEL=5 (PSCTRL[19:16])
       │    → SIZE_CON width = 压缩行字节/3
       │    → mtk_dsi_get_dsc(dev) 给 CRTC 查询
       │
       └─ mtk_crtc: 在 ddp_hw_init 里找到 DSI comp，取出 dsc，
            mtk_ddp_comp_set_dsc(DSC comp, dsc)
                 └─ mtk_disp_dsc_mt6855_config(): 只做寄存器打包（FIELD_PREP）
```

- panel 侧是唯一的面板 DSC 参数表；encoder 不再有 o17 数据表。
- encoder 里只剩 MT6855 固定值：`DSC_CFG_VALUE=34`、DSC 版本→shadow
  group 映射、video-mode init delay height=1。
- `mtk_dsi_get_dsc()` 是本地 shortcut（通过 DSI platform device 的
  drvdata）；上游化时可以改成把 `drm_dsc_config` 放进 connector/CRTC
  atomic state 的标准 plumbing。

## 3. 当前工作系列（已提交）

工作树在 `main`，显示系列已提交：`47b850f display: add MT6855 KMS route 2
DSC support`（`0026`–`0039` 与相关 DTS/脚本），另加 `6bdcb5b build:` 检查
脚本和 `25b7a33 docs:` 文档提交。

```
0001–0025   ... 0026 mmsys（含 OVL0→DSC0→DSI0 完整路由，无 route 1 RDMA 路由）
             0027 mutex、0028 DDP、0029 OVL0、0030 RDMA0（保留 driver data，
             当前路径不用）
             0031 DSI cold-init + 有界 IRQ
             0032 panel 电源时序
             0033 DCS debugfs
             0034 KMS 下 DCS 写走 VM command engine
             0035 LK 对齐 panel init（B4 VINT 块、0xb2=0x30、140 ms）
             0036 首次 brightness 不重发 0x53
             0037 mtk_dsi 发布 dsi->dsc + 推导 PS_WC/PS_SEL/SIZE_CON +
                  mtk_dsi_get_dsc()
             0038 panel drm_dsc_config + drm_dsc_pps_payload_pack()
             0039 DSC encoder 由 CRTC 传入的 drm_dsc_config 驱动
```

说明：
- 0036（旧的“panel 显式 DSC-off”）已实测移除（暖重启正常）并删除。
- 原 0038（mmsys DSC routes）已合并进 0026，不再单独存在。
- `wip/` 只剩：0003（强制开 gate，危险）、001（Goodix，错误型号）、
  002（SPI 时钟兜底）、0044（90/120 FFC，仅参考，需冷断电）。

DTS：

- `kernel/dts/fragments-wip/kms/dts.fragment`：mmsys 删属性 + fixed-clock +
  OVL0→DSC0→DSI0 图（RDMA 禁用、`disp_dsc_wrap0` 时钟 435 MHz、无
  `xiaomi,dsc`）
- `kernel/dts/fragments-wip/panel-full-init.dts.fragment`：panel
  `xiaomi,o17-38-0c-0a`、`led-en-gpios`，无 `xiaomi,lk-handover`/
  `xiaomi,dsc`/`xiaomi,mode-hz`（60 Hz）

关键值：`mtk_dsi.c` 里 DSC 的 `PS_SEL=5` 必须用 `GENMASK(19,16)`；panel 的
`o17_dsc_config` 是唯一参数源（540×40、8bpp、2 slice、chunk 540）。

## 4. 构建 / 刷机

```sh
scripts/prepare_kernel_tree.sh
scripts/build_kernel.sh
DTBO_IMAGE=$PWD/prebuilt/stock-dtbo_a.img scripts/dtb/build-kms.sh
```

输出：

- `prebuilt/boot-mainline.img`
- `scripts/dtb/out/kms/vendor_boot-mainline-merged.img`
- `scripts/dtb/out/kms/dtbo_a-beryl.img`

刷机（只刷这三个，不要碰 `lk_a`/`lk_b`/`preloader*`/`vbmeta`）：

```sh
fastboot flash boot_a        prebuilt/boot-mainline.img
fastboot flash vendor_boot_a scripts/dtb/out/kms/vendor_boot-mainline-merged.img
fastboot flash dtbo_a        scripts/dtb/out/kms/dtbo_a-beryl.img
fastboot reboot
```

回退到 KMS 之前的背光 handover 方案：

```sh
fastboot flash boot_a        prebuilt/backup/boot_a-working.img
fastboot flash vendor_boot_a prebuilt/backup/vendor_boot_a-working.img
fastboot flash dtbo_a        prebuilt/backup/dtbo_a-working.img
```

## 5. 验证

SSH `root@172.16.42.1`（USB CDC-ECM）：

```sh
cat /proc/fb
cat /sys/class/drm/card0-DSI-1/status /sys/class/drm/card0-DSI-1/enabled
busybox devmem 0x14015000 32   # DSC_CON=0x10081
busybox devmem 0x1401701c 32   # PSCTRL=0x00050438
busybox devmem 0x14017038 32   # SIZE=0x09600168
cat /sys/kernel/debug/o17-panel/dcs_read   # 0x0A=0x9F 是 vendor ESD normal
dmesg | grep -iE "dsc.*err|wait dsi|underflow|no panel DSC"
```

注意：`dcs_read` 里 `0x9d` 回读是 `0x00`（该命令的读行为未文档化），
不代表 DSC 没开；以 `DSC_CON`/实际显示为准。若 encoder 没拿到配置，会打印
`DSC encoder has no panel DSC configuration`。

摄像头辅助验证（Mac）：

```sh
open -W -a /tmp/camshot/CamShot.app --args /Users/no22/Desktop/photo.jpg
```

然后 `Read /Users/no22/Desktop/photo.jpg` 看屏幕。

## 6. 补丁系列检查

新增 `scripts/check_patch_series.sh`：重置 volume 到 base，逐个 apply
（默认每个补丁后 `make Image`），最后用 `prepare_kernel_tree.sh` 恢复。
`BUILD=0` 只做 apply 检查。本轮已通过 apply-only 检查；完整逐补丁 build
检查如果没跑完，下次会话先跑一遍（见脚本头注释）。

## 7. 已知问题 / 注意

- **90 Hz 试验后必须 cold power cycle**：拔 USB、长按电源关机、再开机；
  否则 DDIC 保留 90 FFC/trim，60 Hz init 清不掉，会花屏。
- `DRM DPMS` 仍不可用：Orbital 用 linuxfb，没有 DRM master；关屏走
  `bl_power`。
- Orbital 息屏后由 **触摸 evdev 唤醒**（Settings → Wake on touch，
  `display/wakeOnTouch`）；电源键短按也切换屏幕，长按由 logind 关机
  （`/etc/systemd/logind.conf.d/10-beryl-power.conf`）。
- 横屏是**手动**模式：`beryl-screen orbital landscape`（或
  `landscape-inverted`），或首页右滑侧栏里的 **Rotate** 项
  （Portrait → Landscape → Landscape -90 循环，写入 `display/orientation`
  后 Exit 42 重启）。Qt linuxfb 没有 rotation，Orbital 旋转 `contentItem`
  实现整场景旋转；竖屏继续用标准 Drawer，横屏改用场景内自绘侧栏（标准
  Drawer 是 Popup，旋转后坐标错位）。自动旋转需要加速度计，而传感器在 SCP
  sensor hub 后面，主线缺 MT6855 SCP/sensorhub，暂不可用（见
  `docs/TECH_DEBT.md` §7）。
- `simpledrm` 仍注册为 fb1 作为回退，mediatek-drm 绑定时会接管 fb0。
- `mtk_dsi` 在 DSC 下仍保留 LK handover/VM 写路径给 fallback 用，不要删。
- PPS 用标准 helper 发 128 字节（vendor 只发 89），已实测可用。
- panel 参数只有 `o17_dsc_config` 一份；改面板/模式时改它即可，encoder 会
  自动跟随。

## 8. 建议的下一步

1. **上游化**：
   - 把 `drm_dsc_config` 的传递从 `mtk_dsi_get_dsc()` shortcut 改成
     connector/CRTC atomic state 的标准做法；
   - 评估把 `mtk_disp_dsc_mt6855.c` 并入 mainline 风格的
     `mtk_disp_dsc.c`（SoC data + 标准 DSC 接口）；
   - 真实作者/邮箱、SPDX、commit message 拆分。
2. **验证**：任何 panel/encoder 改动后，刷 `boot_a`（DTB 未变时）并拍照；
   只刷 boot_a 即可。
3. 旧的实验镜像已移到 `prebuilt/archive/` 和
   `prebuilt/backup/archive/`（可随时删除）；`work/` 的 scratch 已清理。

## 9. 关键文件索引

- `kernel/patches/0026-soc-mediatek-mmsys-add-mt6855.patch`
  - `drivers/soc/mediatek/mt6855-mmsys.h`（唯一路由表）
- `kernel/patches/0037-drm-mediatek-mtk-dsi-mt6855-dsc.patch`
  - `drivers/gpu/drm/mediatek/mtk_dsi.c`
  - `drivers/gpu/drm/mediatek/mtk_drm_drv.h`（`mtk_dsi_get_dsc`）
- `kernel/patches/0038-drm-panel-o17-dsc-init.patch`
  - `drivers/gpu/drm/panel/panel-o17-38-0c-0a.c`
  - `drivers/gpu/drm/panel/Kconfig`
- `kernel/patches/0039-drm-mediatek-dsc-mt6855-encoder.patch`
  - `drivers/gpu/drm/mediatek/mtk_disp_dsc_mt6855.c/.h`
  - `drivers/gpu/drm/mediatek/mtk_crtc.c`（`mtk_crtc_get_dsc`）
  - `drivers/gpu/drm/mediatek/mtk_ddp_comp.c/.h`（`mtk_ddp_comp_set_dsc`）
- `scripts/dtb/build-kms.sh`
- `scripts/check_patch_series.sh`
- 备份：`prebuilt/backup/*-working.img`

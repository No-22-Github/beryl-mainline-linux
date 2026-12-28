# 交接：beryl KMS/DSC 现状（2026-12-12）

> 仓库更新：补丁已到 `0050`。下文的 `#102` 和 `0001–0040` 是当时的真机记录。
> 最新功能见 [STATUS](STATUS.md)，GPU 依赖见 [DENIAL_GPU](DENIAL_GPU.md)。
> rootfs 模块按 [清单](../rootfs/debian13/install_modules.sh) 安装。
> 手动显示恢复工具移至 `tools/diagnostics/`，构建时设置 `INCLUDE_DIAGNOSTICS=1` 可装回原路径。

## #112 满充校准（2026-12-28）

刷入 `boot_a` 并回读校验，镜像 SHA-256 为
`6ab7ed7648435ecfae62f1add580530c8210ee7e41c6f79aa7f9d331a0a556c2`。
开机估计 90%。PMU 0x25/0x28/0x34 读数为 0x2d/0x20/0x05，
即目标 4350 mV、TE 关闭、EOC。启动后 130.92 秒日志为
`EOC full at CV=4350 mV, VBAT=4361 mV, -215 uAh in 120 s`。
内核据此校准当前充电上限。没有改充电器寄存器配置。
22:59:32 定时器写入 `last-full`，当时显示 92%，23:02:13 内核
`capacity` 达到 100%，`status=Full`，4361 mV、7 mA。测试中每 5 秒
主动读一次，正常更新间隔可能更长。尚未验证完整放电周期或不同适配器。
详见 [电池驱动](MT6375_BATTERY.md)。

## #111 电量计（2026-12-28）

仅更新 `boot_a`，回读镜像长度范围的 SHA-256 与构建产物一致。启动日志
`GM30 profile=1 tracking=1 CAR=-12027663 SOC=70`，4133 mV、287 mA。
原厂 battery0 的 25°C 曲线替换了开机时的通用电压表。正常运行按 CAR 差值
更新，`charge_counter` 是带符号的累计 µAh，不能直接当成剩余电量。

停充约 20 秒后已恢复 `charge_enable=1`。USB 在线时增加约 17 秒 CPU 负载，
累计读数由 −1030366 降至 −1031169 µAh，卸载后再次回升。停充、恢复和负载
测试期间测得 4073–4125 mV，按旧表回放为 80–87%，新驱动保持 70%。
这组数据验证了短时抗跳变，尚缺完整充放电和跨重启精度验证。
详见 [MT6375](MT6375_BATTERY.md)。系统 running，无失败单元，USB、Wi-Fi、
RTC、15 s 看门狗、zram、Docker 和 KMS 连接状态正常。

## #110 实机更新（2026-12-27）

仅刷入 `boot_a`，保留原有 KMS DTB、initramfs 和 Btrfs userdata。
通过 USB SSH 更新用户态。三次启动均命中 LK framebuffer 和 UFS 兼容逻辑。
两次显式执行 systemctl reboot 后 LK 均标记 AP_WDT，前一轮 journal 已进入
systemd-shutdown，console-ramoops 最后一行是 `reboot: Restarting system`。
未见 panic 堆栈，不能单凭 LK 字段判断发生内核崩溃。

Pulsar 默认启动。已验证独立挂载命名空间内加载 libmpvr、Vulkan 创建设备、
临时切换 Denial 并恢复 Pulsar。Zink 仍警告缺少 fillModeNonSolid。
注入短按及触摸，验证 DPMS Off、Wi-Fi 省电、触摸仅唤醒。单独切换 bl_power
也会联动 Wi-Fi，停止服务可释放省电。充电未关闭。未做长时间待机测试。
完整 rootfs 的 GPU Btrfs 与无 GPU ext4 两种组合仅检查镜像，没有刷 userdata。

## 以下为早期记录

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
- 当前刷入：`boot_a` = 内核 `#102`（0001–0040 + BTRFS/F2FS + IIO buffer/trigger），`init_boot_a`
  = 双模 initramfs（先 btrfs 后 ext4），`userdata` = BTRFS（label
  `beryl-debian`，首次启动已从 2G 在线扩到 108.9G）；`vendor_boot_a`/`dtbo_a`
  仍是 build-kms 输出
- Docker 在 BTRFS 上仍用 `overlay2`，`docker info` 显示
  `Backing Filesystem: btrfs`，容器 import/run/copy-up 已实测可用

### 1.1 2026-12-13 PMIF / MT6375 重构验证（已完成）

- 新内核 `#100 Sat Dec 12 16:54:12 UTC 2026`，补丁系列 `0001–0040`。
- `beryl_pmif.ko` 统一 AP PMIF SWINF2，加载顺序为
  `beryl_pmif → keys/vtp/rtc/wmt`；`/etc/modprobe.d` 已改为
  `pre: beryl_pmif`，不再依赖 `wmt_drv`。
- 真机结果：`systemctl is-system-running=running`、无 failed unit；
  按键 `input1/event1`、触摸 `input2/event2`、RTC `rtc0`、Wi-Fi `wlan0`
  5 GHz connected、USB SSH 正常；电池 100%/Charging，
  `charge_enable` 写 0/1 后回读正确。
- PMIF 竞争测试：100 次 RTC 读取与 25 ms 按键轮询并发，
  `busy_count=0`、`error_count=0`，dmesg 无 SWINF2 失败。
- `0040` 增加 `CONFIG_MT6375_PMU=y` 共享 0x34 互斥层；OTG host 模式尚未
  实测（需要外部供电和手动 role switch）。
- 内核 `#101` 另启用 BTRFS/F2FS（`CONFIG_BTRFS_FS=y`、`CONFIG_F2FS_FS=y`）；
  两个 loop 镜像的 mount/write/umount、BTRFS zstd 压缩、subvolume snapshot、
  在线 resize、`btrfs check` 与 `fsck.f2fs` 均通过。当时 userdata 仍是
  ext4；随后已在 §1.2 完成 BTRFS 迁移。
- 模块与配置是 SSH 直接部署到现有 userdata 的，没有重刷/擦除 userdata。

### 1.2 2026-12-13 userdata BTRFS 迁移（已完成）

- 内核 `#101` 启用 BTRFS/F2FS；`init_boot_a` 改为先试 btrfs、再试 ext4。
- `FS=btrfs rootfs/debian13/build_debian.sh` 生成
  `prebuilt/userdata-btrfs.img`（2G，label `beryl-debian`，
  `mkfs.btrfs --rootdir`）；首次启动 `beryl-resize` 执行
  `btrfs filesystem resize max /`，已扩到 108.9G。
- 真机验证：systemd running/无 failed、USB SSH、模块顺序、按键/触摸/RTC/
  电池、Wi-Fi 5 GHz、Docker overlay2 on btrfs（import/run/copy-up）均正常。
- **fastboot 坑**：platform-tools 37 的 `fastboot flash userdata` 会报
  `Failed reading from userdata`（AVB footer 逻辑尝试读分区，LK 不支持）；
  使用 platform-tools 34.0.5（已放在 `prebuilt/tools/fastboot`）可正常
  sparse 写入。`init_boot_a`/`boot_a` 用 37 也能写。
- ext4 回退镜像 `prebuilt/userdata-debian.img` 仍在；需要回退时用同一个
  fastboot 34 刷回，initramfs 会自动落回 ext4。

### 1.3 2026-12-13 SCP sensorhub 与磁力计打通（已完成）

- 内核 `#102` 打开 `CONFIG_IIO_BUFFER`/`TRIGGER`/`TRIGGERED_BUFFER`/`KFIFO_BUF`；
  移植 `beryl_scp_transport.ko` + `beryl_sensorhub.ko`（`drivers/scp_sensor/`），
  构建到 `prebuilt/modules/`，通过 `beryl-sensors.conf` 开机自动加载
  （`softdep beryl_sensorhub pre: beryl_scp_transport`）。
- 解决的两个关键根因：
  1. **IPI 发送帧格式**：mbox3 为 direct 模式（不带 16 字节 `mtk_ipi_msg_hd`），
     先前 `mtk_tinysys_ipi.c` 误调 `mtk_mbox_write_hd()` 导致 SCP 报
     `sensor_comm ctrl/notify sequence error 29/31`；已改为按 `minfo->opt`
     调用 `mtk_mbox_write()` + `mb()` + `mtk_mbox_trigger_irq()`，并在
     `sensor_comm.c` 加序列号互斥锁。
  2. **磁力计 `qmc6308` 输出全零**：小米 SCP 固件在未收到
     `SENS_COMM_CTRL_CONFIG_CMD`（40 字节 payload 第 10 个 word `cfg[9] = boardid1`，
     `3` = 非 NFC beryl、`4` = NFC SKU）前，`SRAM[0x75c88] == 0`，会跳过软铁矩阵并送全零进
     `QST_ical`；`sensorhub_main.c` 枚举完成后自动下发 `boardid=3`（可由 `mag_board_id` 覆盖）。
  3. **启动竞态**：`sensorhub_iio_ensure_active()` 等待 `list_ready` completion（最多 2 s），
     修复 `iio-sensor-proxy` 在 sensor list 返回前就开 `buffer/enable` 报 `-ENODEV` 的问题。
- **冷启动真机验证**：`systemctl is-system-running=running`、无 failed unit；
  SCP 枚举出全部 27 个传感器（`lsm6dsvq_acc`/`lsm6dsvq_gyro`/`qmc6308`/`sip1328_als` 等）；
  `iio-sensor-proxy` 无报错识别 `HasAccelerometer`/`HasAmbientLight`/`HasCompass` = `true`；
  sysfs 与 triggered buffer 读数正常（`als=37063`、`acc=(-14,-425,9617)`、
  `gyro=(0,-10995,1221)`、`mag=(-31791,-98557,320895)`、`rot=15929`）。
- 诊断模块 `scp_probe.ko`/`scp_release.ko` 仍保留在 `prebuilt/scp-probe/`，不进 rootfs。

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

- `kernel/dts/fragments-kms/dts.fragment`：mmsys 删属性 + fixed-clock +
  OVL0→DSC0→DSI0 图（RDMA 禁用、`disp_dsc_wrap0` 时钟 435 MHz、无
  `xiaomi,dsc`）
- `kernel/dts/fragments-kms/panel-full-init.dts.fragment`：panel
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

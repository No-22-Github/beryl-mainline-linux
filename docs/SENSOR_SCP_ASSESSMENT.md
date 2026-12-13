# SCP 加速度计 / 磁力计适配评估（2026-12-13）

> **状态**：**已完成打通并冷启动验证**（2026-12-13，见 §11.4）。
> 内核 `#102`（`0001–0040` + BTRFS/F2FS + IIO buffer/trigger）、
> `beryl_scp_transport.ko` + `beryl_sensorhub.ko` 已开机自动加载，
> 枚举出全部 27 个传感器；加速度计、陀螺仪、磁力计/倾斜补偿罗盘、环境光及
> `iio-sensor-proxy` 均在真机实测工作。

## 0. 结论（go / no-go）

| 事项 | 结论 |
| --- | --- |
| 只读 `scp_probe.ko`（manual insmod） | **✅ 已完成**：真机安全，无挂死 |
| SMC RESET_RELEASE（secure_dump 路径） | **✅ 已完成**：`0xc2000528/op3` 返回 `a0=0`，core PC 开始变化 |
| 读 SCP sensor list（`cmd=5`） | **✅ 已完成**：修复 mbox3 direct 发送帧后枚举出 27 个传感器（`lsm6dsvq` / `qmc6308` / `sip1328_als`） |
| 标准 IIO 加速度 / 陀螺 / 光感 | **✅ 已完成**：sysfs 轮询、triggered buffer、`iio-sensor-proxy` 均冷启动通过 |
| 磁力计 / 罗盘（buffered `IIO_ROT`） | **✅ 已完成**：通过 `CONFIG_CMD` 下发小米 `boardid1=3` 后 `qmc6308` 与倾斜补偿罗盘实时出数；后续按需微调 `mount-matrix` |
| AP 自己加载 `scp.img`（remoteproc） | **NO-GO**：签名固件、LK 认证、RV55 非 ELF |
| AP 直接驱动 `i2c@14024000` | **NO-GO**：总线/引脚归 SCP，抢总线可挂死 |
| 移植厂商 6.12 `sensorhub`/`hf_manager` | **NO-GO**：GKI vermagic/KMI 不兼容，仅作协议参考 |
| 首次 probe 就 reset SCP / 写 feature/mbox | **NO-GO** |

**唯一可行路径 A**：LK 预载并认证 `scp.img`，AP 通过 SCP mbox3 的 IPI attach，
把 SCP 上报的传感器数据包装成标准 IIO。参考实现是公开的 MT6895 mainline
port（GPL-2.0），不是厂商 6.12 模块。

## 1. 证据来源

| 项 | 值 |
| --- | --- |
| OTA | `/Users/no22/Downloads/beryl-ota_full-OS3.0.306.0.WOQCNXM-user-16.0-429fcb7dd3.zip` |
| OTA sha256 | `bb7ace5ef99a7f0d975b71e30aab9f0bae3256abadf6f987bf1aaf57cc367342` |
| `payload.bin` sha256 | `2c99e67a02e2c49073dcf44412b2f9e90495ba04cbcbf2a9f47c09d5d78b1a5a` |
| `vendor_dlkm.img` | 16,134,144 B，sha256 `55b57cf117afd36fca7decff8fa8758284d2b7d277d25389186b980a46ff470e` |
| `scp.img` | 1,794,048 B，sha256 `3eb073e8518b2e42c05edf2d0ea137932881a9e7d81a2394da71801303d92a46` |

`vendor_dlkm.img` 是 EROFS；`work/firmware/vdlkm/` 里的模块已与从镜像中
`fsck.erofs --extract --path=/lib/modules` 提取的结果逐字节核对一致。

## 2. 厂商模块：只能当协议参考

所有 `vendor_dlkm` 模块的 vermagic 都是：

```
6.12.30-android16-5-g52963b05b2c9-4k SMP preempt mod_unload modversions aarch64
```

目标内核是 `7.4.0-rc6-beryl`，且这些模块依赖 GKI-6.12 专有符号
（`mem_alloc_profiling_key`、`alt_cb_patch_nops`、`kthread_create_worker`
等）。**不能 insmod**，只能静态逆向。

关键模块：

| 模块 | 作用 | 关键符号/字符串 |
| --- | --- | --- |
| `scp.ko` | SCP 平台/IPI/reset | `scp_ipi_send`、`scp_get_reserve_mem_*`、`reset_scp`、`send-table`/`recv-table`、`scp-mem-tbl`；**无 `request_firmware`** |
| `sensorhub.ko` | AP ↔ SCP 传感器传输 | `mtk_ipi_register(0x1e/0x20)`、`mtk_ipi_send(0x1d/0x1f)`、`sensor_list_r`、`trans_r`、`trans_super_r` |
| `hf_manager.ko` | Android `/dev/hf_manager` 多路复用 | 纯 AP 侧，**无 SCP/IPI 符号**；可绕过 |
| `mtk_tinysys_ipi.ko` | IPI 多路复用 | `mtk_ipi_register/send` |
| `mtk-mbox.ko` | mbox 槽读写/IRQ | `mtk_mbox_probe/read/write` |
| `mtk_rpmsg_mbox.ko` | rpmsg over mbox | `mtk-mbox` |
| `sensorhub_iio`（MT6895 port） | 标准 IIO 前端 | 见 §7 |

## 3. `scp.img`：LK 加载并认证的 RV55 固件

`scp.img` 是 MTK TinySys 容器，不是 ELF：

| 文件偏移 | 名称 | payload |
| --- | --- | --- |
| `0x000000` | `tinysys-scp-RV55_A` | `0x0f374e`（SRAM，`scp-sram-size=0x100000`） |
| `0x0f3950/0x0f4220` | `cert1` / `cert2` | X.509，MediaTek 证书链，SHA-256/RSA |
| `0x0f4800` | `tinysys-scp-RV55_A_dram` | `0x0bfec0`（DRAM，`scp-dram-size=0xc0000`） |
| `0x1b48c0/0x1b5190` | `cert1` / `cert2` | 同上 |

Header magic `0x58881688`；payload `0x200` 起是 RISC-V 指令
（`0x03c0006f`），对应 RV55 核。LK 里有：

```
verify_load_scp_image
app_load_scp
load scp
tinysys-scp-RV55_A
scp_sharedram_layout_init
[SCP] image %s header auth pass
```

结论：**固件由 LK 加载并验证签名，AP 不能替换/重签**。真机 probe 已确认
LK **只预载、不释放**：release 前 core0 `SW_RSTN_CLR=0xff00`（bit0=0）、
PC/status=0、`DRAM_RESV=0`。vendor `scp.ko` 在 `secure_dump=enable` 时走
安全 SMC `0xc2000528 / op 3`（RESET_RELEASE），而不是写 `core0+0x00`；
实测 SMC 返回 `a0=0` 后 core 开始执行。详见 §11。

## 4. 传感器确实在 SCP 后面

- `scp.img` 内含 `middleware/sensorhub/...`、`drivers/common/i2c/v2.1/src/i2c-mtk.c`。
- 物理驱动字符串：`lsm6dsvxx`/`bmi2xy`（加速度+陀螺），`qmc6308`/`mmc5603`（磁力）。
- 虚拟/辅助：`ak7323`、`pd9701a`（OIS）、`aw963xx_sar`、`sip1328_als`、fusion/step 等。
- AP DT 的 `i2c@14024000` 只有 `compatible="mediatek,i2c"` 和 `reg`，没有
  children/clock/pinctrl/interrupt；所有 AP I2C 设备都没有 motion-sensor 子节点。
- **具体哪颗芯片在 beryl 上贴片**，静态固件不能确定；必须读 SCP sensor list
  或 `/data/vendor/sensor`。

## 5. DT / mbox / 共享内存

`scp@1c700000`（`compatible="mediatek,scp"`，`status=okay`）关键资源：

| 资源 | 地址 |
| --- | --- |
| SCP SRAM | `0x1c400000`，1 MiB |
| CFG / CLK | `0x1c724000` / `0x1c721000` |
| core0 / core1 | `0x1c730000` / `0x1c740000` |
| mbox0..3 | `0x1c7fb000` / `0x1c7fc000` / `0x1c7fd000` / `0x1c7fe000`（set `+0x100`，clr `+0x10c`） |
| mbox4 / audio | `0x1c7ff000`（`scp_audio_mbox` 当前 `disabled`） |
| `scp_share` | `0x8f000000`，`0x7a0000` |
| SCP reserved | `0xbf100000`，`0x480000` |

传感器 IPI 在 **mbox3**（不是 MT6895 的 mbox4）：

| 方向 | IPI id | mbox | slot |
| --- | ---: | ---: | ---: |
| AP→SCP control | `0x1d` | 3 | `0x10` |
| SCP→AP control reply | `0x1e` | 3 | `0x02` |
| AP→SCP notify | `0x1f` | 3 | `0x07` |
| SCP→AP notify | `0x20` | 3 | `0x07` |

mbox3 还承载非传感器通道（`0x03`、`0x1a`、`0x23`、`0x1b`、`0x1c`、`0x07`），
**只能使用上表四个 slot**，不要碰其他通道。

注意两个 DT 差异：

1. 当前主线 DTB 里 `scp-dram-size = 0x100000`，vendor live DT 是
   `0xc0000`（正好容纳 `0xbfec0` 的 DRAM payload）。启用传感器流量前应核对
   LK 是否会用 `scp_fdt_update_dram_size` 修正。
2. `mblock-25`/`mblock-26` 的 `scp_share`/`SCP-reserved` 不在 tracked base
   DTS 里；LK 在启动时通过 `mblock_fdt_append` 注入（live dump 可见）。
   probe 应检查 `/proc/device-tree/reserved-memory/` 是否存在，并用
   `of_reserved_mem_lookup()`；当前 DTB 查找失败是预期，不代表 SCP 死。

## 6. 协议要点（从 sensorhub.ko 逆向 + 公开 MT6895 源码交叉验证）

### 6.1 control / notify

```c
struct scp_sensor_msg {
    u8 seq;        // +0
    u8 type;       // +1，传感器类型；0=全局
    u8 cmd;        // +2
    u8 len;        // +3
    u8 crc8;       // +4，对前 4 字节计算
    u8 pad[3];     // +5..7
    u8 payload[];  // +8
};
```

- control 总长 `len+8`，按 4 字节向上取整；control reply 固定 8 字节。
- notify 固定 **28 字节**，`cmd` 在 byte 2；数据 doorbell 是 cmd 0/1。
- CRC-8 查表多项式 `0x5e`，只覆盖前 4 字节。
- `mtk_ipi_send(scp_ipidev, id, 0, data, len, 0)`；等待 25 jiffies，
  `-EBUSY` 时 `usleep_range(1000,2000)` 重试。
- sensor list 请求：`type=0, cmd=5` 的 28 字节 notify；返回记录 40 字节：
  `{u8 type; pad[3]; u32 handle; char name[16]; char vendor[16]}`。
- transceiver 数据：normal 36 字节，super 76 字节；byte +8 = sensor type，
  +10 = action，+12/+24 起为数据/配置。

### 6.2 共享内存 ring

```c
struct scp_shm_hdr {
    u32 rd;          // +0
    u32 wr;          // +4
    u32 ring_size;   // +8
    u32 record_size; // +12
    u8  data[];      // +16
};
```

`scp-mem-tbl` 是 `[id, size, align]`，从 `scp_share` 顺序排布。传感器相关：
id 2/8/9/10/11/12，分别对应 `trans_r`、`trans_super_r`、`sensor_list_r`、
`debug_r`、`cust_cmd_w`、`cust_cmd_r`。**AP 在 handshake 前不初始化这些
ring，所以 probe 看到全零不代表 SCP 死**；决定性证据是 core 状态/PC 和
mbox ready 位。

## 7. 主线支持与可行架构

### 7.1 主线现状

| 能力 | 主线 7.4 | beryl 当前 |
| --- | --- | --- |
| `mediatek,mt6855-scp` | 无 | 无 |
| `mtk_scp` remoteproc | 只有 MT8183/8186/8188/8192/8195（ARM M4 + ELF） | `CONFIG_MTK_SCP` 未开 |
| MTK SCP mbox/IPI | 无（`MTK_MBOX`/`MTK_IPI` 仅厂商/MT6895 port） | 无 |
| Sensorhub | 无（2020 `hf_manager` staging 未合入） | 无 |
| IIO core | 有 | 有 |
| IIO buffer/trigger | 有 | **未开** |

### 7.2 架构排序

| 排名 | 方案 | 工作量 | 风险 | 结论 |
| --- | --- | --- | --- | --- |
| 1 | A：attach LK 预载 SCP + mbox3/IPI + IIO | probe 1–2 天；port 4–8 周 | 低（只读）；中（release/IPI） | **唯一可行** |
| 2 | B：主线 remoteproc 加载 `scp.img` | 3–6+ 月 | 高 | 不做 |
| 3 | C：AP 直接 `i2c@14024000` | 数天 | 高（挂死 SCP/总线） | 不做 |
| 4 | D：移植厂商 6.12 栈 | 不可加载 | — | 不做 |

**A 的推荐实现**：不要手写协议。公开的
`MT6895-Mainline/linux`（`7.3-mt6895-xiaomi-xaga` 分支，GPL-2.0）已有
`MTK_TINYSYS_SCP_SUPPORT`（`scp/rv`）、`MTK_MBOX`、`MTK_IPI`、
`RPMSG_MTK_MBOX`、`MTK_SENSORHUB` 和 `sensorhub_iio.c`。移植时：

- 把传感器 mbox 从 MT6895 的 mbox4 改成 beryl 的 **mbox3**；
- 兼容 beryl 的 dash DT 属性名（`scp-sram-size`、`send-table`、`recv-table`、
  `scp-mem-tbl` 等；MT6895 port 读的是下划线/驼峰名）；
- **绕过 DVFS/clock/regulator**：beryl 没有这些 mainline 驱动，必须保持
  LK 已开的时钟/VLP，不要调用 `clk_set_parent`/`regulator_set_voltage`；
- 先做 accelerometer-only poll IIO（不需要 `IIO_BUFFER`/`IIO_TRIGGER`），
  再做磁力计/罗盘的 buffered `IIO_ROT`（需要开这三个 config + mount-matrix）。

## 8. 只读 `scp_probe.ko`（第一步）

**构建/部署约束**：放在 `/root` 或 `/tmp`，**不要**放进
`prebuilt/modules`/`/lib/modules`；`build_debian.sh` 会把 `/modules/*.ko`
全部拷进 rootfs。不要加 `modules-load.d`/`modprobe.d`/systemd 单元，只用
USB SSH `insmod`。

只读范围（禁止写、禁止 request_irq、禁止 reset）：

| 顺序 | 地址 | 目的 |
| ---: | --- | --- |
| 1 | `scp_cfgreg_core0 + 0x00` (`0x1c730000`) | `SW_RSTN_CLR`：1=core 已释放，0=held in reset |
| 1 | `scp_cfgreg_core0 + 0x70` | core status：bit0 gated / bit1 halt |
| 1 | `scp_cfgreg_core0 + 0x80/0x84/0x88` | PC/LR/SP；采样两次看 PC 是否变化 |
| 2 | `scp_cfgreg + 0x18` (`0x1c724018`) | semaphore（只读） |
| 2 | `scp_cfgreg + 0x44/0x48` | DRAM reserved addr/size；0 或 `0x8f000000/0x7a0000` |
| 3 | `scp_sram_base + 0x0..0x220` | `0x58881688`、`tinysys-scp-RV55_A`、RISC-V 指令 |
| 4 | mbox0..3 `base/set/clr` | pending 位，尤其 mbox3 的 `0x1d/0x1e/0x1f/0x20` 与 mbox1 ready |
| 5 | `scp_share` `0x8f000000` | 扫描 ring header/`0xDEADBEEF`；缺失不作为死亡证据 |
| — | `0xbf100000` / `0x1c7a5000` / `mboxN_init` | **不要碰** |

**判读**：

- `SW_RSTN_CLR=1`、status 非 gated/halt、PC 在变 → core 已运行，直接进入
  sensor-list。
- `SW_RSTN_CLR=0`、SRAM magic 存在 → 固件已预载但 core 在 reset；需要
  单独的 release-only 模块（写 `0x8f000000/0x7a0000` 到 `0x1c724044/48`，
  再写 1 到 `0x1c730000`），这是第一次写，必须单独评审/带 `release=1`
  参数默认关闭。
- SRAM 无 magic/全 0xff → 不要写，先查 LK/SCP 分区流程。
- 总线挂死 → 15 s `mtk-wdt` 兜底；立即停止，不要重试写。

## 9. 与当前改造的关系

| 改造 | 关系 |
| --- | --- |
| `beryl_pmif`（`0x1c804000` SWINF2） | **硬件无关**：SCP 用 `0x1c724000`/`0x1c730000`/mbox/`0x8f000000`，无寄存器重叠 |
| `mt6375_pmu`（I2C `0x34`） | **硬件无关**：AP 充电/TCPCI，不是 SCP |
| PMIF/MT6375/BTRFS 基线 | 必须先验证通过，否则 probe 结果会被启动回归污染；当前 `#101` 已验证 |
| rootfs `/modules/*.ko` 自动打包 | probe/attach 模块必须放在该目录外，避免被 rootfs 自动加载 |

## 10. 下一步（严格顺序）

1. 保持当前 `#101` + BTRFS 基线稳定；不改 boot/DTS。
2. 写 `scp_probe.ko`（只读，manual insmod），确认 core 状态/SRAM/mbox。
3. 若 core 在 reset，单独做 release-only 实验；否则直接发 sensor-list
   （`cmd=5`），确认贴片型号。
4. 移植 MT6895 attach 栈（mbox3 + dash DT 兼容 + bypass DVFS），先做
   accelerometer-only poll IIO。
5. 再做磁力计/罗盘 buffered `IIO_ROT` + mount-matrix 校准；最后才把
   sensor 模块放进 rootfs/自动加载。
6. 任何阶段都不要自动加载、不要 reset SCP、不要抢 `i2c@14024000`。

## 11. 2026-12-13 真机只读 probe / release 实测

### 11.1 release 前的只读 probe

基线上手动 `insmod /root/scp_probe.ko read_share=0`，结果：

- `/soc/scp@1c700000` 存在，`scp-sram-size=0x100000`、
  `scp-dram-size=0xc0000`、`mbox-count=4`、`send-cells=51`、
  `recv-cells=68`。
- SRAM 已含固件启动表：`+0x00=0x03c0006f`、`+0x04=0xbf100000`、
  `+0x10=0x000f374e`、`+0x18=0x000bfec0`（与 `scp.img` 的 SRAM/DRAM
  payload 大小一致）。
- core0 `SW_RSTN_CLR(+0x00)=0xff00`（bit0=0）、`status(+0x70)=0`、
  `PC/LR/SP=0/0/0`；GPR0..5 全 0，`DRAM_RESV addr/size=0/0`。
- mbox0–3 base 读到的值与 SRAM 前 0x20 字节完全相同（未开时钟时的总线
  残留），`set/clr` 全 0。
- `scp_share` 全 `0xffffffff`/`0xfffffffe`，ring header 全 `0xffffffff`。
- `SCP_POWER_STATUS(clkreg+0x124)=0x1e`、`SLP_PWR_CTRL=0x3`。

**结论**：固件已预载，但 core 停在 reset；mbox 时钟未开；AP 不能直接读
`scp_share`（handshake/MPU 未做）。

### 11.2 SMC release

vendor `scp.ko` 反汇编的 secure 路径：

```asm
mov  w0, #0x528
movk w0, #0xc200, lsl #16   // 0xc2000528, MTK_SIP_TINYSYS_SCP_CONTROL
mov  w1, #3                 // MTK_TINYSYS_SCP_KERNEL_OP_RESET_RELEASE
bl   __arm_smccc_smc
```

用 `scp_release.ko release=1` 发同一 SMC，返回 `a0=0`。释放后：

- `SW_RSTN_CLR(+0x00)=0xff01`（bit0=1）
- core0 `PC` 两次采样 `0x00004bcc → 0x0000894c`，**在运行**
- `GPR1/GPR2 = 0x8f000000 / 0x007a0000`，
  `DRAM_RESV addr/size = 0x8f000000 / 0x007a0000`
- mbox1 `clr=0x00002400`，出现 ready IPI pending 位；mbox base 不再
  返回 SRAM 残留，说明 mbox 时钟已开
- 系统仍 `running`，无 failed unit、无挂死

`scp_share` 仍全 `0xffffffff`；这是 AP handshake / MPU 尚未完成，不能
据此判断 SCP 失败。下一步是移植 MT6895 attach 栈，发
`SENS_COMM_CTRL_SHARE_MEMORY_CMD` 并注册 IPI。

### 11.3 诊断模块的边界

- 源码：`drivers/scp_probe/`（只读）、`drivers/scp_release/`（只发 SMC）。
- 构建：`scripts/build_scp_probe.sh`、`scripts/build_scp_release.sh`；
  产物在 `prebuilt/scp-probe/`，**不进入** `prebuilt/modules`/rootfs。
- 部署：手动 `scp` 到 `/root`，`insmod`/`rmmod`；没有 `modules-load.d`、
  `modprobe.d` 或 systemd 单元。

### 11.4 2026-12-13 完整 sensorhub / 磁力计打通与冷启动验证

1. **修复 mbox3 direct 发送帧**：从 SCP SRAM 日志（`0x1c4e0000`）捕获到
   `ISR.sensor_comm ctrl/notify sequence error 29/31`，反汇编厂商
   `mtk_rpmsg_mbox.ko` 确认 `mtk_mbox_send()` 直接调用 `mtk_mbox_write()` +
   `dsb sy` + `mtk_mbox_trigger_irq()`（不带 16 字节 `mtk_ipi_msg_hd`）。
   修改 `drivers/scp_sensor/transport/mtk_tinysys_ipi.c` 并在 `sensor_comm.c`
   增加序列号互斥锁后，SCP 握手与 `sensor_list` 一次通过，枚举出 27 个传感器：
   `lsm6dsvq_acc` (ST)、`lsm6dsvq_gyro` (ST)、`qmc6308` (QST)、`sip1328_als` (SI)、
   `step_count`、`lsm6dsvq_temp` 及融合虚拟传感器。
2. **修复 `qmc6308` 磁力计输出全零**：反汇编 `scp.img` 内的 `qmc6308` 驱动确认
   `qmc6308_do_cali_and_send` 会检查 `SRAM[0x75c88]`（`boardid1`：`3` = 非 NFC 矩阵，
   `4` = NFC 矩阵），启动默认为 `0` 时直接跳过矩阵并送 `(0,0,0)` 给 `QST_ical`。
   在 `sensorhub_main.c` 枚举完成后发送 40 字节 `SENS_COMM_CTRL_CONFIG_CMD`
   （`cfg[9] = mag_board_id`，默认 `3`），`qmc6308` 与倾斜补偿罗盘立即输出真实数据。
3. **修复 `iio-sensor-proxy` 启动竞态**：`sensorhub_iio_ensure_active()`
   在首次打开时等待 `list_ready` completion（最多 2 s），避免 udev 拉起
   `iio-sensor-proxy` 比 `sensor_list` 早 ~200 ms 时报 `-ENODEV`。
4. **冷启动验证**：`beryl_scp_transport.ko` 与 `beryl_sensorhub.ko` 通过
   `beryl-sensors.conf` 开机自动加载；冷启动后 `systemctl is-system-running=running`、
   `systemctl --failed` 为空，`iio-sensor-proxy` 无报错识别 Accel/ALS/Compass，
   sysfs 与 triggered buffer 实时读数正常（`als=37063`、`acc=(-14,-425,9617)`、
   `gyro=(0,-10995,1221)`、`mag=(-31791,-98557,320895)`、`rot=15929`）。

## 12. 关键参考

- 本仓库：`kernel/dts/live_mt6855_beryl.dts`（SCP node/mblocks）、
  `work/recon/live-fdt.dts`（实际启动 DT）、`work/firmware/vdlkm/`、
  `work/firmware/ota/small/scp.img`。
- 公开参考：`https://github.com/MT6895-Mainline/linux` 分支
  `7.3-mt6895-xiaomi-xaga`，`drivers/misc/mediatek/scp/rv/`、
  `drivers/soc/mediatek/mtk-mbox.c`、`mtk_tinysys_ipi.c`、
  `drivers/misc/mediatek/sensor/2.0/sensorhub/`、`sensorhub_iio.c`。
- 用户态：Debian `iio-sensor-proxy` 3.7-3；accel poll 需要
  `in_accel_{x,y,z}_raw`；compass 需要 buffered
  `in_rot_from_north_magnetic_tilt_comp`，不是 `in_magn_*`。

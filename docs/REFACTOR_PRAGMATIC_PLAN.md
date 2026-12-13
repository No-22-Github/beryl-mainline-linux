# 零售机约束下的微创重构与技术债治理指南

> **实施进度（2026-12-13）**：第 1、2、3 项已完成并刷真机验证（内核 `#100`→`#101`，补丁系列 `0001`–`0040`）；第 4 项按计划冻结未动。`#101` 另启用 BTRFS/F2FS，并已把 userdata 迁移到 BTRFS（2G 镜像在线扩到 108.9G，Docker overlay2 on btrfs 实测可用）。传感器（SCP 加速度计/磁力计）已完成静态逆向 + 真机只读 probe：LK 只预载不释放 core；手动 SMC `0xc2000528/op3` release 成功（core PC 在跑、mbox1 ready），但 `scp_share` 仍全 1，AP handshake/IIO 未实现；详见 `docs/SENSOR_SCP_ASSESSMENT.md`。  
> **适用基线**：Mainline Linux `7.4.0-rc6` + Debian 13 (Trixie) ARM64（补丁系列 `0001`–`0040`）  
> **硬件前提**：Xiaomi Redmi Note 14 5G (`beryl`, MediaTek MT6855) —— **零售量产手机、无 UART 串口、无芯片手册 (TRM)、LK 分区不可改动、单台主力测试机、仅有原厂刷机包作为参考**。  
> **编写目的**：在进入下一阶段外设攻坚（SCP 协处理器下的加速度计与磁力计适配）前，明确**哪些脏代码必须用极小成本修掉**、**哪些看似不规范的底座绝不能乱动**，避免把项目拖入“无日志黑屏盲刷”的高成本泥潭。

---

## 0. 核心工程判断：为什么不能照搬“开发板式”主线重构？

在有原理图、有硬件 UART 串口的开发板上，内核早期启动（Early Boot）挂死只需看一眼串口输出即可定位；但在 `beryl` 这台零售手机上，我们真正的“调试串口”是由以下四道防线组成的：

1. **0.9 秒亮屏的 `simpledrm` (`0xfe0c0000`)**：复用 LK 初始化好的视频流直接输出早期内核控制台；
2. **`pstore / ramoops` (`0x48090000`)**：前提是内核已经完成基础内存映射并成功跑过 `pstore` 初始化，且总线没有彻底锁死；
3. **USB CDC-ECM (`172.16.42.1`) 与板载 Wi-Fi SSH**：进入用户态后的主力交互通道；
4. **`mtk-wdt` 硬件看门狗（15 秒超时）**：systemd 接管后，任何运行期内核死锁都会在 15 秒后自动硬重启回干净系统。

如果照搬“标准上游化教科书”去大动早期启动基础设施（例如从头手搓 Clean DTS 替换原厂 DTB、无手册移植几千行 `clk-mt6855` 并拿掉 `clk_ignore_unused`、让主线 PMIC 框架在启动早期接管全部电源轨），一旦漏掉某块 TEE/SSPM 保护内存或误关某条未文档化的总线时钟，**死机就会发生在 `simpledrm` 和 `ramoops` 就绪之前**——表现就是按开机键纯黑屏、无任何日志留存，每次试错都要盲猜并重刷 fastboot。

因此在当前约束下，全仓代码整理的最高准则是：

- **不动早期启动护城河**：凡是支撑前 2 秒亮屏、UFS 挂载和 USB SSH 存活的载荷型 Hack，哪怕不符合上游审美也原样保留；
- **只修已知寄存器上的软件并发隐患**：不猜任何未知硬件位，只把已经在真机验证过的寄存器访问收拢到统一的内核锁下；
- **模块先行、看门狗兜底**：所有新改动尽量做成进系统后手动 `insmod` 的 `.ko` 模块验证，绝不轻易把未经验证的硬件操作塞进 `boot_a` 早期路径。

基于这一准则，全仓梳理出 **2 项极低成本、高收益的必做微创手术** 与 **2 项明确“冻结大改、仅做边界规范”的防守策略**。

---

## 1. 微创手术一：收拢 AP PMIF (`0x1c804000`) 四驱无锁争抢

### 1.1 代码现状与并发隐患拆解

由于主线尚未配置 MT6855 的 `spmi-mtk-pmif` 控制器，目前仓库内有 **4 个独立驱动模块**各自通过 `ioremap(0x1c804000, 0x1000)` 直接驱动 AP 侧的同一个硬件通道 **`SWINF2`（偏移 `0x0880`–`0x08a8`）**：

| 模块 | 代码位置 | 访问目标 (SPMI SID) | 调用频率与上下文 | 当前并发保护 |
| --- | --- | --- | --- | --- |
| `wmt_drv.ko` | `drivers/wmt_drv/common_main/platform/mt6835.c:1304` | MT6363 (`0x4`), MT6369 (`0x5`), MT6685 (`0x9`) | Wi-Fi 冷启动与开关电时密集连发数十次读写 | 模块私有 `spinlock` (`g_mt6855_pmif_lock`) |
| `mt6363_keys.ko` | `drivers/mt6363_keys/mt6363_keys.c:60` | MT6363 (`0x4`) `TOPSTATUS (0x1e)` | **每 25 ms 轮询一次（40 Hz 常驻后台）** | 模块私有 `mutex` (`keys->pmif_lock`) |
| `mt6369_vtp.ko` | `drivers/mt6369_vtp/mt6369_vtp.c:55` | MT6369 (`0x5`) `VTP EN/VOSEL` | 触摸屏 probe 及供电状态查询时调用 | 模块私有 `spinlock` (`vtp->pmif_lock`) |
| `mt6685_rtc.ko` | `drivers/mt6685_rtc/mt6685_rtc.c:24` | MT6685 (`0x9`) `0x580` RTC 块与 `0x3a8` WPK | 模块加载 `rtc_hctosys` 及关机保存时间时连续读写 | 模块私有 `spinlock` (`pmif_lock`) |

深入对照这四份源码，存在三个非常具体的工程缺陷：

1. **跨模块无公共锁（Check-to-Issue 硬件竞态）**：  
   4 把锁全是模块内部静态变量，彼此完全不可见。当模块 A 检查 `PMIF_SWINF2_STA == IDLE` 通过、正准备执行 `writel(..., PMIF_SWINF2_ACC)` 的微秒级窗口内，另一个 CPU 核心上的 `mt6363_keys`（每 25 ms 触发一次）同样可能读到 `IDLE` 并写入自己的 `SWINF2_ACC`，直接破坏总线状态机。
2. **两处写操作“漏等 `IDLE`”放大了撞车窗口**：  
   对比四份实现，`mt6369_vtp.c` 的 `mt6369_pmif_wr8()` 最严谨（写入 `WDATA` 和 `ACC` 后先 `udelay(10)`，再轮询等待状态机回到 `IDLE` 才释放锁）；而 **`mt6685_rtc.c:138` 的 `pmif_wr8()` 和 `mt6835.c:1406` 的 `mt6855_spmi_write_byte()` 在写完 `SWINF2_ACC` 后没有等待硬件发完帧就直接解锁返回了**。紧接着 `rtc_mclk_on()` 连发 3 条写指令时，若后台按键轮询恰好插队，轻则触发 `-EBUSY` 丢键，重则触发 `mt6363_keys` / `mt6369_vtp` 里的孤儿清理逻辑（`clearing orphaned SWINF2 valid flag`），把另一个模块正在等待的读响应 `VLD_CLR` 误清掉。
3. **`softdep pre: wmt_drv` 寄生依赖的真相**：  
   目前 `/etc/modprobe.d/` 里为按键、触摸供电、RTC 全部配置了 `softdep ... pre: wmt_drv`，注释称“依赖 `wmt_drv` 初始化 PMIF”。但核对 `mt6835.c:1727` 可以发现，`consys_update_vs2_voter()` 仅在 `g_regmap_mt6363 != NULL` 且为副 A-die 时才会执行——在主线环境下它从未运行过！**AP 的 `PMIF SWINF2` 和 VLP 时钟本来就是 LK 初始化好、并由 `clk_ignore_unused` 一直保持工作的。** 现有的 `softdep` 实际上只是靠“等 `wmt_drv` 先把开机那几十条 SPMI 配置发完，大家再上场”来歪打正着地躲避开机撞车，却导致所有基础板级外设（甚至电源键和触摸屏）在逻辑上寄生在庞大的 Wi-Fi 驱动之上。

### 1.2 为什么不直接上主线 `spmi-mtk-pmif` + 全套 PMIC 驱动？

虽然 `defconfig` 已开启 `CONFIG_SPMI_MTK_PMIF=y` 和 `CONFIG_REGULATOR_MT6363=y`，但在无串口手机上直接把原厂 DTB 里的 `spmi@1c804000` 激活交给主线驱动接管，成本与风险很高：
- 原厂 `spmi@1c804000` 下挂有完整的 `mt6363` / `mt6369` 数十路 Buck/LDO 节点，一旦 `mt6363-regulator` 绑定成功，内核 `regulator_init_complete` 会在启动末尾自动关闭所有“DT 中未显式声明存活 consumer 且未标 `regulator-always-on`”的电源轨；只要有一路隐藏供电（如 SSPM、传感器电源或射频辅电）被关停，整机就会直接黑屏掉电；
- 同时还要大幅改造 `wmt_drv` 里的十余处直接寄存器配置（如 `mt6855_spmi_pmic_rc_init` 和 `0x039e` 时钟缓冲区解锁序列），这些私有寄存器在主线 regulator/clk 框架里根本没有对应抽象。

### 1.3 零售机微创方案：80 行 `beryl_pmif.ko` 统一仲裁层

**核心思路**：不碰任何未知寄存器、不激活原厂庞杂的 SPMI DT 子树，仅新增一个 80 行的极简树外公共模块 `drivers/beryl_pmif/beryl_pmif.c`，把已经在真机跑通的 `SWINF2` 字节读写收拢到**唯一一次 `ioremap` 和唯一一把全局自旋锁**下。

- **导出接口设计**（头文件放入 `drivers/compat_inc/beryl_pmif.h` 供各树外模块共用）：
  ```c
  int beryl_pmif_read8(u8 sid, u16 addr, u8 *val);
  int beryl_pmif_write8(u8 sid, u16 addr, u8 val);
  int beryl_pmif_update_bits(u8 sid, u16 addr, u8 mask, u8 val);
  ```
- **内部时序标准**：
  - 使用单把 `DEFINE_SPINLOCK(beryl_pmif_lock)` + `spin_lock_irqsave()` 串行化全部事务（由于单次 SPMI 字节读写硬件耗时仅数微秒，自旋等待开销极小，且同时兼容 `mt6369_vtp` / `wmt_drv` 的原子上下文与 `mt6363_keys` / `mt6685_rtc` 的睡眠上下文）；
  - 统一采纳 `mt6369_vtp.c` 中已验证最稳妥的时序：**写操作发出 `SWINF2_ACC` 后，必须 `udelay(10)` 并轮询等待 `SWINF2_STA` 回到 `IDLE` 才释放自旋锁**，彻底堵死写后未完成即解锁的漏洞；
  - 若读/写前发现通道因历史超时停留在 `WFVLDCLR`，在锁内安全写一次 `SWINF2_VLD_CLR = 1` 恢复到 `IDLE`。
- **模块解耦收益**：
  - `mt6363_keys`、`mt6369_vtp`、`mt6685_rtc`、`wmt_drv` 删掉各自重复的百余行 `pmif_rd8/wr8` 代码，直接调用 `beryl_pmif_*`（内核 `depmod` 会通过 `EXPORT_SYMBOL_GPL` 自动建立模块加载先后顺序！）；
  - `/etc/modprobe.d/` 中的三条 `softdep ... pre: wmt_drv` 可以直接删除——从此就算不加载 Wi-Fi 驱动或手动卸载重装 Wi-Fi 模块，电源键、触摸屏和硬件 RTC 依然独立可靠工作；
  - **测试安全性**：全程都是树外 `.ko` 改动，不改 DTB、不动早期启动；在 SSH 中构建替换测试，即使写错也绝无变砖风险，预计 **2–3 小时**即可闭环。

---

## 2. 微创手术二：消除 MT6375 (`i2c5` `0x34`) 充电与 OTG 的寄存器互踩

### 2.1 代码现状与寄存器级冲突拆解

MT6375 挂在 `i2c5` (`i2c@11b20000`) 上，芯片内部把不同功能块映射在同一条 I2C 总线的不同从地址上（PMU/Charger/ADC 位于 `0x34`，Type-C TCPC 位于 `0x4e`，Battery Manager 位于 `0x1a`）。

目前内核中同时内置（`=y`）了两个独立驱动操作这颗芯片：
1. **`0016-typec-tcpm-add-mt6375.patch`**（`drivers/usb/typec/tcpm/tcpci_mt6375.c`）：作为标准 `i2c_driver` 绑定在 `0x4e`，但为了开关 OTG 5V Boost 和清理 PMU 顶层中断锁存器，内部自带了一套 `mt6375_pmu_read/write/update_bits()`，直接向 `client->adapter` 上的从地址 **`0x34`** 裸发 `i2c_transfer`。
2. **`0025-power-supply-mt6375-beryl-battery.patch`**（`drivers/power/supply/mt6375_beryl.c`）：因原厂 DT 中 `mt6375` 节点存在 `fw_devlink` 循环依赖而无法作为 `i2c_client` 绑定，改为在后台遍历 `i2c_get_adapter()` 匹配 `"11b20000"`，同样直接向从地址 **`0x34`** 裸发 `i2c_transfer`。

虽然 Linux I2C 核心的 `i2c_transfer()` 会对单次总线报文加 `adap->bus_lock`，但它**无法保护跨两次 `i2c_transfer()` 的“读-改-写（Read-Modify-Write）”序列**。对照两份源码，它们在从地址 `0x34` 上存在直接重叠：

- **同一寄存器的不同比特位互踩（`PMU_CHG_TOP1 = 0x20`）**：
  - `mt6375_beryl.c:280` 的 `charge_enable_store()` 执行：`read(0x20)` → 修改 **`BIT(0)` (`CHG_TOP1_EN`)** → `write(0x20)`（且此处甚至连 `b->lock` 都未持有）；
  - `tcpci_mt6375.c:461` 的 `mt6375_otg_enable/disable()` 执行：`read(0x20)` → 修改 **`BIT(2)` (`MT6375_MSK_OTG_EN`)** → `write(0x20)`。
  - 一旦在插拔 Type-C 线缆/切换 OTG 角色的同时用户态（例如后续为长期插电当服务器写的充电上限控制守护进程）读写 `charge_enable`，后完成的一方就会用自己读到的旧值覆盖掉另一方刚改好的比特位。
- **工程测试密码窗口交错（`TM_PAS_CODE1 = 0x07`）**：
  - `tcpci_mt6375.c:423` 的 `mt6375_otg_set_boost()` 会先向 `0x34` 的 `0x07` 写入隐藏工程解锁码 `0x69`，接着连续 RMW 修改 `0x21`/`0x35`/`0x40`/`0x29` 四个电源偏置寄存器，最后向 `0x07` 写 `0x00` 重新上锁。在这整个解锁窗口期间，没有任何锁阻止 `mt6375_beryl.c` 插入每秒一次的 `PMU_ADC_CFG3 (0xa6)` 单次 ADC 触发写入。

### 2.2 为什么不去做完整 `mfd/mt6375` + DT 节点重构？

按主线标准做法（类似 `drivers/mfd/mt6370.c`），应该在 DT 里删掉原厂 `mtk-gauge`、`auxadc`、`lbat-service` 等循环引用子节点，再写一个 MFD 父驱动注册 `regmap` 和 `regmap_irq_chip` 分发子设备。但这样做：
1. 必须在 `stock_mt6855_beryl_simplefb.dts`（Path B base merge）里精细手术删除多个嵌套子节点及关联的 `phandle`（如 `low_battery_throttling`、`mt6363_dynamic_loading_throttling` 对 `mtk_gauge` 和 `mt6375_auxadc` 的引用），删漏一个 `phandle` 就会导致 `dtc` 编译报错或关联模块异常；
2. 现有的 `tcpci_mt6375` 和 `mt6375_beryl` 寄存器逻辑本来都已经真机验证稳定，重写成 MFD 子设备属于纯样板代码搬家，没有新增硬件能力。

### 2.3 零售机微创方案：零 DT 改动的 60 行共享 PMU 锁层

**核心思路**：**一行 DT 都不改**，保留两者现有的 probe 方式不动；因为 `CONFIG_TYPEC_TCPCI_MT6375=y` 和 `CONFIG_BATTERY_MT6375_BERYL=y` 都是编译进内核镜像的 built-in 驱动，只需抽一个极小的公共文件（例如 `drivers/power/supply/mt6375_pmu_io.c` 或 `include/linux/soc/mediatek/mt6375_pmu.h` + 共享实现），把对 `0x34` 从地址的所有访问收进同一把 `DEFINE_MUTEX(mt6375_pmu_lock)`：

1. 提供四个带锁原语：
   - `mt6375_pmu_read(struct i2c_adapter *adap, u8 reg, void *buf, size_t len)`
   - `mt6375_pmu_write(struct i2c_adapter *adap, u8 reg, const void *buf, size_t len)`
   - `mt6375_pmu_update_bits(struct i2c_adapter *adap, u8 reg, u8 mask, u8 val)` —— **在持有 `mt6375_pmu_lock` 的状态下原子完成 `read → modify → write`**；
   - `mt6375_pmu_lock_bus()` / `mt6375_pmu_unlock_bus()`（或专门封装 `mt6375_pmu_run_unlocked_seq()`）—— 供 `mt6375_otg_set_boost()` 将“`0x07` 写 `0x69` 解锁 → 改 4 个寄存器 → `0x07` 写 `0x00` 上锁”整个序列包裹在同一个互斥临界区内，防止解锁期间插入 ADC 采样事务。
2. 顺手给 `mt6375_beryl.c` 的 `charge_enable_store()` 走 `mt6375_pmu_update_bits(b->adap, PMU_CHG_TOP1, CHG_TOP1_EN, en ? CHG_TOP1_EN : 0)`。

**实施收益**：改动仅涉及两个现有补丁（或新增一个追加清理补丁 `0040`），代码量约 **50–60 行**，无需重刷 `vendor_boot_a` / `dtbo_a`，只刷 `boot_a` 即可在 **1 小时内**彻底消灭 `0x34` 上的并发竞态，为后续把手机作为 7×24 常驻节点配合 `charge_enable` 自动控电打下安全基础。

---

## 3. 防守策略一：冻结 `clk-mt6855` 大移植，保留 `0002` + `0013` + `clk_ignore_unused`

### 3.1 客观评估现有时钟 Hack 的实际质量

表面上看，`0002-i2c-mt65xx-mt6855-support.patch`（无时钟时回退 26 MHz）、`0013-i2c-mt65xx-enable-i2c0-clocks.patch`（在 `i2c-mt65xx.c` 中手写寄存器打开 I2C0 时钟链）以及 KMS 中的 5 个 `435 MHz` `fixed-clock` 桩非常不“主线”。

但如果从硬件安全角度审视 `0013` 的代码实现：
- 它严格通过 `of_machine_is_compatible` 和 `res->start == 0x11ed0000` 做了双重隔离；
- 它操作 `topckgen (0x10000000)`、`pericfg_ao (0x11036000)` 和 `imp_iic_wrap1 (0x11ed5000)` 时，**全部使用的是联发科硬件原子的 `CLR` 寄存器（写 1 仅清除对应 bit，写 0 无效）**，没有任何对共享时钟寄存器的非原子 Read-Modify-Write，天然幂等且绝不会误伤相邻外设的门控位。

### 3.2 为什么现在强补 `clk-mt6855` 是典型的“负收益工程”？

1. **未文档化的硬件投票（HW Voter）与协处理器共享门控**：  
   MT6855 内部不仅有 AP 在管时钟，SSPM、MCUPM、SPM 和即将适配的 **SCP (`scp@1c700000`)** 都在 VLP / INFRA 域有各自依赖的时钟树。在没有 TRM 的前提下把 downstream 约 400 个时钟节点搬进 CCF，只要漏标一个 `CLK_IS_CRITICAL`，内核启动到 `clk_disable_unused` 时就会瞬间把整机锁死在黑屏状态。
2. **与 `fw_devlink=permissive` 的连锁绑定**：  
   只要还在使用原厂 Base DTB，DT 里就有大量指向 `camsys`、`imgsys`、`vdec`、`dvfsrc` 的悬空 clock/power-domain 引用。就算只移植了“最小核心 `clk-mt6855`”，也依然不能去掉 `fw_devlink=permissive`，否则未移植的子系统照样会把关联设备卡在 deferred probe 队列里。既然去不掉 `fw_devlink=permissive`，花一两周时间搬几千行时钟表对当前功能推进几乎没有实质帮助。

### 3.3 后续新外设（SCP 传感器 / SPI7 红外）的“微创开时钟守则”

在冻结 CCF 大移植的前提下，后续推进传感器或红外若遇到“LK 默认关了某个外设时钟 gate”的情况，统一遵循以下安全流程，避免把脏代码扩散失控：

1. **严禁第一版直接改内核 built-in 驱动刷 `boot_a`**：  
   任何新的时钟 `SET/CLR` 或复位寄存器试探，一律先写进**不开机自启的独立测试 `.ko` 模块**里，通过 SSH 手动 `insmod` 测试；即便地址或位号不对导致总线卡死，15 秒硬件看门狗也会自动重启回可用系统。
2. **只写 `SET` / `CLR` 端点寄存器，绝不对共享 `CG_CON` 做软件 RMW**：  
   联发科时钟门控普遍遵循 `+0x0` 状态、`+0x4` SET（关门控）、`+0x8` CLR（开门控）（具体偏移以对应子系统 downstream 表为准），只向 `CLR` 写单 bit `BIT(n)` 可确保绝对不碰死其他正在运行的总线。
3. **集中记录**：  
   验证通过后若需固化，统一加上 `MT6855` 机器兼容串门控，并在 `docs/TECH_DEBT.md` 登记物理基址、寄存器偏移与对应 downstream clock ID，保持可追溯。

---

## 4. 防守策略二：保留原厂 Base DTB 双路径底座，仅做零风险目录消歧与文档对齐

### 4.1 为什么不迁移到 `mt6855.dtsi` Clean DTS？

仓库里的 `kernel/dts/mt6855.dtsi` 目前只是一个 275 行的早期草稿（仅含 CPU、GIC、Timer 和禁用的 UART/USB），而真机实际运行的是 `stock_mt6855_beryl_simplefb.dts`（9600+ 行）配合 `scripts/dtb/build-kms.sh` 生成的 `vendor_boot_a` + `dtbo_a`。

在无串口零售机上，**保留原厂 Base DTB + Fragments 体系是完全正确的务实选择**：
- `live_mt6855_beryl.dts` 的 `/reserved-memory` 中定义了 **41 块与固件强绑定的 `mblock` 内存区**（涵盖 `BL31`、`tee-secmem`、`gz`、`SSPM`、`MCUPM`、`consys_emi`、以及接下来传感器马上要直接用到的 **`mblock-25-reserve-memory-scp_share (0x8f000000, size 0x7a0000)`** 和 **`mblock-26-SCP-reserved (0xbf100000, size 0x480000)`**），连同 `scp@1c700000` 完整的 28 段 `reg` 映射、`send-table`、`recv-table`、`scp-mem-tbl` 全部已经在原厂 DTB 里分毫不差地写好了！
- 如果抛弃原厂 DTB 去手抄 Clean DTS，不仅极易抄错引发早期黑屏，而且等于放弃了原厂 DTB 里已经帮我们配好的 SCP 共享内存与邮箱硬件拓扑表。
- 同理，`0001` 补丁里的 `memblock_mark_nomap(0xfe0c0000, 0x01f30000)`、`init/main.c` 对 `ufshcd_core_init` 黑名单的特判放行、defconfig 里的 `CONFIG_GPIO_SHARED_PROXY=y`、以及 `/usr/local/bin/reboot-fastboot` 的 `devmem` 脚本，在原厂 DTB 底座下都已经稳定工作且互不干扰，**维持不动就是最低成本**（唯一可选的小修饰是给 `init/main.c` 的 `ufshcd_core_init` 放行加一句注释或机器判断，不改也完全无妨）。

### 4.2 真正值得花 15 分钟顺手清掉的“工程认知噪音”

虽然不换 DTB 底座，但当前仓库在目录命名和局部文档上有几处容易误导自己后续开发的“假 WIP / 过期描述”，可以零硬件风险顺手理顺：

1. **将生产 KMS 片段移出 `fragments-wip/`**：  
   目前真机默认运行的 KMS Route 2 DSC 依赖 `kernel/dts/fragments-wip/kms/dts.fragment` 和 `kernel/dts/fragments-wip/panel-full-init.dts.fragment`。它们和真正废弃的 `touch-goodix.dts.fragment` 混在名为 `fragments-wip`（Work-In-Progress / 实验废弃区）的目录下，而 `kernel/dts/fragments/README.md` 甚至还写着“不要把 `fragments-wip/` 用于生产”。  
   - **整理动作**：新建正式目录 `kernel/dts/fragments-kms/`，将 `kms/dts.fragment` 与 `panel-full-init.dts.fragment` 迁入其中，同步修改 `scripts/dtb/build-kms.sh` 中的两处路径引用；让 `fragments-wip/` 只保留真正未启用的实验文件。
2. **清理过期的文件树与配置注释**：  
   - `README.md` 的仓库结构树中仍列着 `drivers/mt6375_batt/ (Out-of-tree MT6375 battery/charger driver)`，而实际上该驱动已通过 `0025` 迁入内核树 `drivers/power/supply/mt6375_beryl.c`，`drivers/` 下已无此目录；
   - `kernel/configs/mt6855_beryl_defconfig` 末尾注释仍写着 `# Display: DSI backlight-only LK handover (simpledrm stays; no KMS/DSC yet)`，与已实装的 KMS Route 2 DSC 状态对齐即可。

---

## 5. 总结：进入传感器（加速度计 / 磁力计）适配前的行动清单

把上述 4 点浓缩成实际执行顺序，进入传感器开发前只需花 **半天以内** 完成以下轻量准备，全程无需冒任何变砖或盲调风险：

1. **[可选但强烈推荐 · 2–3h] 新增 `drivers/beryl_pmif/` 公共模块**：统一接管 `0x1c804000` `SWINF2` 自旋锁与写后等待 `IDLE` 时序，让 `mt6363_keys`、`mt6369_vtp`、`mt6685_rtc`、`wmt_drv` 全部走同一把锁，删掉 `/etc/modprobe.d/` 里对 `wmt_drv` 的 `softdep` 寄生依赖。
2. **[可选但推荐 · 1h] 增加 `mt6375` 从地址 `0x34` 共享互斥锁**：串行化 `0016` (`tcpci_mt6375`) 与 `0025` (`mt6375_beryl`) 对 `PMU_CHG_TOP1 (0x20)` 及工程解锁窗口 `0x07` 的访问，不改任何 DT。
3. **[必做 · 15min] KMS DT 片段目录正名与文档同步**：把 `fragments-wip/` 下的现役 KMS DSC 片段迁至 `fragments-kms/`，更新 `build-kms.sh` 与 `README.md`。
4. **[冻结不动]**：`stock_mt6855_beryl_simplefb.dts`、`clk_ignore_unused`、`fw_devlink=permissive`、`0001`/`0002`/`0013` 以及树外 Wi-Fi 内部实现全部保持原状。

### 附：衔接下一步 SCP 传感器适配的“无串口安全打法”

有了上面干净稳固的底座，接下来攻克 `scp@1c700000` 下的加速度计（`lsm6dsvxx`/`bmi2xy`）与磁力计（`qmc6308`/`mmc5603`）就可以完全复用这套低风险哲学：

- **第一步（静态扒协议，不碰真机）**：从原厂刷机包 `vendor_dlkm` 提取 `scp.ko`、`hf_manager.ko`、`sensorhub.ko`（以及 `scp.img`），直接对照原厂 DTB 中现成的 `scp@1c700000` 节点（`0x1c400000` SRAM、`0x1c724000` `scp_cfgreg`、`0x1c7fb000..0x1c7ff000` 5 组 `mbox`、`0x8f000000` `scp_share`），静态确认 `hf_manager` 的 IPI `mbox` 通道号、消息头结构体及共享内存 ring buffer 偏移。
- **第二步（活机只读热探测，看门狗兜底）**：编写**不加入自动加载**的极简只读模块 `scp_probe.ko`，通过 SSH `insmod` 只读检查 `scp_cfgreg` 运行状态位与 `0x8f000000` 共享内存签名——优先验证 **LK 是否已经在开机阶段拉起了 SCP 固件（Attach 模式）**。千万不要一上来写复位寄存器重启 SCP 或从 AP 强抢 `i2c@14024000`。
- **第三步（极简 IIO 桥接）**：一旦打通 `mbox` IPI 收发，无需移植庞杂的 Android `hf_manager` 字符设备框架，直接在内核模块里把 SCP 上报的三轴加速度与三轴磁力计数据包装成两个标准 Linux `iio_dev`（附带 `mount-matrix`），用户态直接运行 Debian 原生 `iio-sensor-proxy`，即可向 Orbital 输出标准屏幕朝向事件。

# MT6375 电量计（BM）与 SOC 方案研究

> 目标机型：Xiaomi Redmi Note 14 5G（`beryl` / MT6855），mainline Linux 7.4.0-rc6
> 当前驱动：`drivers/power/supply/mt6375_beryl.c`（电压查表，误差约 10 个百分点）
> 本文目标：给出可落地的、准确度可达 ±2~3% 的 SOC 读取方案

## 0. 引用约定与源码位置

本文所有寄存器结论均标注来源。为便于书写，源文件用短标签：

| 标签 | 路径（相对 `/Users/no22/.gemini/antigravity/scratch/mt6855-mainline/beryl-u-oss/`） |
| --- | --- |
| **[G]** | `drivers/power/supply/mt6375-gauge.c`（MT6375 电量计驱动，4046 行） |
| **[A]** | `drivers/power/supply/mtk_battery_algo.c`（ZCV + 库仑混合算法核心，1839 行） |
| **[B]** | `drivers/power/supply/mtk_battery.c`（电池框架/power_supply，4296 行） |
| **[H]** | `drivers/power/supply/mtk_battery.h`（1203 行）、`mtk_gauge.h`（295 行） |
| **[T]** | `drivers/power/supply/mtk_battery_table.h`（MTK **参考**表，4451 行，非本机数据） |
| **[D]** | `drivers/power/supply/mtk_battery_daemon.c`（netlink，Qmax/老化来自用户态，5218 行） |
| **[CS]** | `drivers/power/supply/mtk_battery_coulomb_service.c` |
| **[ADC]** | `drivers/iio/adc/mt6375-auxadc.c`（MT6375 片上 AUXADC） |
| **[MFD]** | `drivers/mfd/mt6375.c`（bank → i2c 从机映射） |
| **[DT-PROP]** | `arch/arm64/boot/dts/mediatek/bat_setting/mt6855_battery_prop.dtsi` |
| **[DT-TABLE]** | `arch/arm64/boot/dts/mediatek/bat_setting/mt6855_battery_table_ext.dtsi`（**本机电池曲线**） |
| **[DT-DIM2]** | `arch/arm64/boot/dts/mediatek/bat_setting/mt6855_battery_prop_dim2_ext.dtsi` |
| **[DT-DTS]** | `arch/arm64/boot/dts/mediatek/mt6855.dts`（`&mtk_gauge` 节点） |
| **[MAIN]** | 本仓库 `drivers/power/supply/mt6375_beryl.c`（由 `kernel/patches/0025` 提供，内置） |

---

## 1. 结论与推荐方案（TL;DR）

### 1.1 三个关键事实

1. **MT6375 的 BM 里没有"硬件 SOC 引擎"。** 它提供的是**原始库仑计（CAR/NCAR）、瞬时电流、硬件平均电流（IAVG）、计时器（NTER）、以及若干路"锁存 OCV"（power-on / wake-up / plug-in / ZCV）**。唯一像 SOC 的寄存器 `SYSTEM_INFO_CON0[15:9]` 是**软件写进去的持久化副本**（`[G] mt6375-gauge.c:842`），不是硬件算出来的。所以**方案 D（直接用硬件 SOC）不成立**。
2. **SOC 算法完全在软件里，而且可移植性很好。** 整个 GM30 算法的"数学核心"只有三个函数：
   - `OCV_to_DOD_c()` / `DOD_to_OCV_c()`（查表插值）：`[A] mtk_battery_algo.c:1005,1109`
   - `fgr_construct_battery_profile()`（按温度对 5 张表线性插值 + 用 vboot 归一化 Qmax）：`[A]:225`
   - `fgr_update_c_dod()`（库仑积分 + DOD 递推，**只有 11 行代码**）：`[A]:1180`
   公式是：`DOD = DOD0 − CAR × 10000 / Qmax`，`SOC = 10000 − DOD`（单位 0.01%）。**不依赖 mtk_charger 框架**，只依赖"读 4 个寄存器 + 3 张表"。
3. **本机电池曲线表就在 OSS 源码树里，可以直接抓出来用。** 位置 `[DT-TABLE]`，容量校验 **5122 mAh**（bat0）/5202 mAh（bat1）/5195 mAh（bat2），与 Note 14 5G 标称 5110 mAh 吻合 ⇒ 就是这台机器的真实表。
   ⚠️ 注意 `[T] mtk_battery_table.h` 里的 `fg_profile_t0[] / g_Q_MAX[]`（Qmax≈2946、DOD max 29760）是 **MTK 通用参考表（~3000 mAh 电池）**，**不是本机数据，不要用**。

### 1.2 当前误差有多大（可直接量化）

实测 `VBAT = 4361 mV @ IBAT ≈ 30 mA 充电中`，25 °C：

| 方法 | 取值 | 结果 |
| --- | --- | --- |
| 现有驱动 `ocv_to_capacity()` | 4361 mV 直接查表（该表 4300 mV 就算 100%） | **100 %** |
| 真实曲线 + IR 补偿（本文推荐） | OCV = 4361 − 30 mA × ~149 mΩ / 1000 ≈ 4356 mV → 查 25 °C 表 | **≈ 90 %** |

即当前"插着 USB 趴 100 %"的根因是：① 表的上限 4.30 V 太低（本机电芯满充截止 **4.469 V**）；② 没有 IR 补偿。改用真实表 + IR 补偿即可一次性修掉约 10 个百分点。

### 1.3 推荐路线（分两步）

| 阶段 | 内容 | 工作量 | 预期精度 | 上线条件 |
| --- | --- | --- | --- | --- |
| **第 1 步（立刻做）** | **方案 A**：换成真实 `[DT-TABLE]` 曲线 + 表内阻 IR 补偿 + 温度内插 + UI 平滑 | **1~2 天** | 常温 ±3~5 %，极端温度 ±6 % | 只需要已验证的 PMU ADC（ch4/6/8），不碰 BM |
| **第 2 步（目标）** | **方案 B**：BM 库仑计积分 + OCV 锚定 + Qmax 表值，即"方案 A 的树 + 累加器" | **+3~5 天** | 常温 **±2 %**，一个开机周期内基本无漂移 | 需先验证 BM（0x1a）寄存器可读、字节序正确 |

**为什么不是 C**：完整移植 = 4046（gauge）+ 1839（algo）+ 4296（battery）+ 5218（daemon）+ 4451（表）+ ~9400（mtk_charger/charger_class/jeita/pd/mt6375-charger）≈ **3.1 万行**，且强依赖 `charger_class`、netlink 用户态守护进程、12 条 IRQ、nvmem RTC cell、iio NTC 表。mainline 侧既没有 MT6375 的 MFD/irqchip（见 §1.4），也没有 Android 的 `fuelgauged`/HAL，成本收益比极差。**C 只值得"抄算法"，不值得"抄驱动"** —— 而抄算法就是方案 B。

**方案 D 结论**：不存在硬件 SOC，`SYSTEM_INFO_CON0[15:9]` 是软件写回的 scratch（0~100 的 7 bit），断电后靠 RTC spare 保持。拿它当 SOC 只能得到"上次关机前的值"。

### 1.4 mainline 侧的现实约束（重要）

- **mainline 7.4-rc6 完全没有 MT6375 驱动**：`drivers/mfd/` 无 `mt6375.c`，`drivers/power/supply/` 无 gauge，`drivers/iio/adc/` 无 `mt6375-auxadc.c`（已实测 docker volume `mt6855-linux-src`）。所以一切必须像现在这样**裸 i2c** 手写。
- **没有中断线**：vendor DT 给 `mtk_gauge` 挂了 12 个中断（`[DT-DTS] mt6855.dts:9160-9192`），mainline 的 beryl DTS 里连 MT6375 节点都没有 ⇒ **只能轮询**。这对方案 B 影响很小（库仑计是硬件累加的，轮询只是"取数"）。
- **BM 是同一 i2c 总线上的另一个从机（0x1a）**，与 PMU（0x34）共用 `i2c@11b20000`。现有驱动只跟 0x34 说过话，**0x1a 从未验证过** ⇒ 这是第 0 步必须先做的 bring-up 测试（§7.1）。
- `fw_devlink` 环导致不能走 `i2c_client` 绑定（`[MAIN] README.md:32-46`），继续沿用"直接拿 adapter 收发"的模式即可。

---

## 2. MT6375 电量计（BM）寄存器剖析

### 2.1 地址模型：bank = addr >> 8 选从机

`[MFD] drivers/mfd/mt6375.c:59-80`：

```c
enum { MT6375_SLAVE_TCPC, MT6375_SLAVE_PMU, MT6375_SLAVE_BM,
       MT6375_SLAVE_HK1, MT6375_SLAVE_HK2, MT6375_SLAVE_TM, ... };
static const u8 mt6375_slave_addr[] = { 0x4E, 0x34, 0x1A, 0x4A, 0x64, 0x3F };
```

⇒ 16 位寄存器地址的**高 8 位就是 `mt6375_slave_addr[]` 的下标**，低 8 位是该从机的寄存器偏移。因此：

| bank | 从机 | 本文涉及的内容 |
| --- | --- | --- |
| 0 (`0x0xx`) | `0x4E` TCPC | 本方案不涉及 |
| **1 (`0x1xx`)** | **`0x34` PMU** | 充电控制、PMU AUXADC（VBAT/IBAT/TEMPJC）、`VBAT_MON_RPT` |
| **2 (`0x2xx`)** | **`0x1A` BM** | **全部 FGADC 电量计寄存器（CAR/CUR/IAVG/NTER/ZCV 配置/INT/SYSTEM_INFO）** |
| 3 (`0x3xx`) | `0x4A` HK1 | HK 复位、写保护 key、BATON 检测 |
| **4 (`0x4xx`)** | **`0x64` HK2** | **AUXADC 原始/锁存输出（含各路 OCV）、efuse trim、bat temp 阈值、NAG** |
| 5 (`0x5xx`) | `0x3F` TM | `AUXADC_EFUSE_GAIN_ERR` |

> 实现要点：现有 `mt6375_read()/mt6375_write()` 已经把 `addr` 作为从机地址参数传入，**只要把 8 位偏移和从机地址配对**即可读 BM —— 不需要新机制。

### 2.2 原始测量值寄存器（全部在 BM，从机 0x1A）

| 偏移 | 宏（`[G]` 定义行） | 宽度/端序 | 含义 | LSB / 单位 | 代码位置 |
| --- | --- | --- | --- | --- | --- |
| `0x278` | `RG_FGADC_CAR_CON0`（低 16）+ `0x27A RG_FGADC_CAR_CON1`（高 16） | 32 bit，**bit31 = 1 表示净放电** | **库仑计累计电荷**（充为正、放为负） | `UNIT_CHARGE = 85` ⇒ **0.085 µAh/LSB**（注释 "CHARGE_LSB 0.085 uAh"） | `[G]:60-61,190-193, 1508-1597` |
| `0x284`/`0x288` | `RG_FGADC_NCAR_CON0/_CON2` | 32 bit，bit31 符号 | **负向（放电专用）库仑计**（不随充电回退），用于 cycle/coulomb 中断 | 同上 | `[G]:66-68, 1388-1446` |
| `0x27C..0x282` | `RG_FGADC_CARTH_CON0..3` | 32 bit | 库仑**中断门限**（高/低水位） | 同上 | `[G]:62-65, 3108-3300` |
| `0x28C` + `0x28F` | `RG_FGADC_IAVG_CON0`（低 16）/`CON2`（高 12） | 28 bit（bit27 = 符号） | **硬件平均电流**（可设周期，掉电保持） | `UNIT_FG_IAVG = 305176` ⇒ **0.305176 mA/LSB** | `[G]:69-74, 1599-1723` |
| `0x28E` | `RG_FGADC_IAVG_CON1` bit0 | 1 bit | IAVG 有效标志 | — | `[G]:73` |
| `0x2E7` | `RG_FGADC_CUR_CON0` | 16 bit 有符号 | **瞬时电流**（coulomb ADC 单次值） | `UNIT_FGCURRENT = 610352` ⇒ **0.610352 mA/LSB** | `[G]:87,190, 623-668, 1057-1090` |
| `0x2ED` | `RG_FGADC_CUR_CON3` | 16 bit | 第二路瞬时电流（冗余/诊断） | 同上 | `[G]:88, 1342-1386` |
| `0x299` | `RG_FGADC_NTER_CON0` bits[29:0] | 30 bit | **FG 计时器**（"跑了多久"） | `UNIT_TIME=50`，`time = reg×50/100` ⇒ **0.5 s/LSB** | `[G]:77-78,198, 1448-1473` |
| `0x2E5` | `RG_FGADC_R_CON0` | 16 bit | PTIM 用（配 IMP 通道算电池内阻/PTIM 电流） | 0.610352 mA | `[G]:86, 2577-2610, 3748-3773` |

> 32 位 CAR/NCAR 的符号约定：**bit31 = 1 表示净放电**。vendor 用 `dvalue − 0x7fffffff` 再取负来还原（`[G]:1531-1585`），与"直接当 `int32_t` 二补码读"只差 1 LSB，**实现时直接读 `int32_t` 即可**（充电为正、放电为负）。

**读一致性（必须照抄 vendor 的锁存握手）**：`[G]:532-613`

```
pre_gauge_update():  FGADC_CON3(0x270) |= BIT(0)  (SW_READ_PRE)
                     轮询 FGADC_CON2(0x26F) BIT(7) (LATCHDATA_ST) == 1
   ... 读 CAR / CUR / IAVG / NTER ...
post_gauge_update(): FGADC_CON3(0x270) |= BIT(3)|BIT(0)  (SW_CLEAR|SW_READ_PRE)
                     轮询 FGADC_CON2(0x26F) BIT(7) == 0
                     FGADC_CON3(0x270) &= ~BIT(3)
```

> 直接读 32 位 CAR 可能撕裂（跨字节更新），**务必用上面的 latch 序列**，或至少确认两次读一致。

### 2.3 OCV / ZCV 锁存寄存器（AUXADC，HK2 = 从机 0x64）

BM 侧（HK2 bank 的 AUXADC）在**特定时刻自动抓一次 battery sense 电压并锁存**，这就是"硬件 OCV"。转换公式 `[G]:486-500`：

```c
mv_0p1mV = raw × VOLTAGE_FULL_RANGES(1840) × R_VAL_TEMP_3(40) / ADC_PRECISE(32768)
         = raw × 2.246...   /* 返回值单位是 0.1 mV */
```
即 **15 bit，满量程 7360 mV，LSB = 224.6 µV**（与 `[ADC]:278-287` 的 `7360/2^15` **完全一致**，可交叉验证）。

> 为什么断定返回值是 **0.1 mV** 而不是 mV：`boot_zcv_get()` 用 `_hw_ocv < 28000` 判"不合理"、用 `now_thr = 300` 判"软硬 OCV 相差过大"（`[G]:2470-2530`），单位只有按 0.1 mV 解释才合理（2.8 V / 30 mV）；若按 mV 解释则变成 28 V / 300 mV，自相矛盾。

| 偏移 | 宏（`[G]` 定义行） | 位域 | 含义 | 读取函数 |
| --- | --- | --- | --- | --- |
| `0x40C` | `RG_AUXADC_ADC_OUT_PWRON_PCHR` | bit15 = RDY，bits[14:0] = 值 | **芯片上电瞬间**的 VBAT 锁存（最好的"静置 OCV"来源） | `read_hw_ocv_6375_power_on()` `[G]:1126-1168` |
| `0x40E` | `RG_AUXADC_ADC_OUT_WAKEUP_PCHR` | bit15 = RDY | 唤醒（插入充电器前）锁存 | `read_hw_ocv_6375_before_chgin()` `[G]:1170-1200` |
| `0x412` | `RG_AUXADC_ADC_OUT_FGADC_PCHR` | bits[14:0]（无 RDY） | **FG ZCV** 机制抓的 OCV（低电流时） | `zcv_get()` `[G]:2363-2378` |
| `0x414` | `RG_AUXADC_ADC_OUT_BAT_PLUGIN_PCHR` | bit15 = RDY | 电池插入瞬间锁存 | `read_hw_ocv_6375_plug_in()` `[G]:1092-1124` |
| `0x418` | `RG_AUXADC_ADC_OUT_NAG` | bit15 = RDY，bits[14:0] | NAFG（no-ADC-FG）周期抓的 VBAT | `get_nafg_vbat()` `[G]:1262-1282` |
| `0x467` | `RG_AUXADC_CON42` | bit3/bit2/bit0 | 清上面各 RDY | `[G]:1126,1160,1170` |
| `0x46E` / `0x470` | `AUXADC_EFUSE_GAIN_TRIM` / `_OFFSET_TRIM` | 16 bit | 出厂 efuse 增益/偏置校准（读 PWRON OCV 时要做 `raw*(32768+gain)/32768 + offset`） | `mt6375_auxadc_init_vbat_calibration()` `[G]:2931-2965` |
| `0x579` | `AUXADC_EFUSE_GAIN_ERR`（TM 从机 0x3F） | 16 bit | efuse 增益误差参考值（HTOL 自校准用） | `[G]:180,2955` |

另有**实时 AUXADC 通道**（不是锁存，需要手动触发）：`[ADC] mt6375-auxadc.c:130-136,176-224`
- `0x410` BATSNS（15 bit，scale `7360/2^15`，RDY 在 `0x411` bit7，触发写 `0x438` bit0）
- `0x408` BATON（12 bit，scale `2760/2^12` = 0.674 mV/LSB）—— **电池 NTC 温度**
- `0x40A` VREF（12 bit，scale 2760/4096）
- `0x41C` IMP（电池阻抗 / PTIM）

### 2.4 配置、中断与阈值寄存器（BM）

| 偏移 | 宏 | 位域/含义 | 代码 |
| --- | --- | --- | --- |
| `0x263` | `RG_FGADC_ANA_ELR4` | `FG_GAINERR_SEL[1:0]` = R_fg sense 增益档 → `{50,20,10,5}`（单位 0.1 mΩ，即 5/2/1/0.5 mΩ）。**由 LK/bootloader 设定，驱动只读不写** | `[G]:44-45, 3851-3857` |
| `0x26D` | `RG_FGADC_CON0` | **bit2 = `FG_ZCV_DET_EN`**（ZCV 检测使能） | `[G]:46-48, 2076-2098` |
| `0x26F` | `RG_FGADC_CON2` | bit7 `LATCHDATA_ST`；bit3 `N_CHARGE_RST`（NCAR 复位）；bit2 `CHARGE_RST`（CAR 复位）；bit1 `TIME_RST` | `[G]:49-53, 2061-2075, 2565-2575` |
| `0x270` | `RG_FGADC_CON3` | bit3 `SW_CLEAR`，bit0 `SW_READ_PRE`（锁存握手） | `[G]:54-56, 532-613` |
| `0x277` | `RG_FGADC_RST_CON0` | bit0 `FG_RSTB_STATUS` | `[G]:57-59` |
| `0x2AE` | `RG_FGADC_ZCV_CON0` | bits[3:0] = ZCV 检测间隔 `FG_ZCV_DET_IV`；**bit7 = RSV，冷启动/船运复位标志**（`is_ship_rst`，为 1 时 PWRON OCV 才需要做 gain/offset 校正） | `[G]:79-82, 1126-1150, 1284-1328` |
| `0x2B0` | `RG_FGADC_ZCV_CON2` | ZCV 触发时刻的电流（16 bit 有符号） | `[G]:83, 2313-2360` |
| `0x2B6` | `RG_FGADC_ZCVTH_CON0` | bits[30:0] ZCV 触发的**库仑增量门限**（`fg_zcv_car_th`） | `[G]:84-85, 1284-1328` |
| `0x2F9` | `RG_SYSTEM_INFO_CON0` | 16 bit 系统信息，见 §2.5 | `[G]:89, 812-891` |
| `0x225..0x236` | INT | `CON0_SET/CLR`、`MASK_CON0(+SET/CLR)`、`STATUS0`，3 组 8 bit；12 个中断：`COULOMB_H/L, VBAT2_H/L, NAFG, BAT_OUT, ZCV, FG_N_CHARGE_L, IAVG_H/L, BAT_TMP_H/L` | `[G]:36-42, 459-480, 315-372` |

**ZCV 中断门限怎么算**（`[G]:2100-2116` + `1284`）：
```
zcv_suspend_time = 自定义（ZCV 检测窗口，秒）
fg_zcv_car_th    = (zcv_suspend_time + 1) × 4 × zcv_avg_current / 60
寄存器值          = fg_zcv_car_th × 100×1000 / 0.085 / (R_fg 修正) / CAR_TUNE
```
含义：休眠时如果电流很小、但累计电荷已经移动了 `car_th`，就重新抓一次 ZCV（用来校正"自以为的 SOC"）。

### 2.5 持久化 / 系统信息

`[G] fgauge_set_info() / fgauge_get_info()`（`:812-891`）—— `RG_SYSTEM_INFO_CON0 (0x2F9)` 位域：

| bit | 名称 | 含义 |
| --- | --- | --- |
| 0 | `2SEC_REBOOT` | 是否 2 秒内重启（掉电连续性判断） |
| 1 | `PL_CHARGING_STATUS` | preloader 记录"开机时在充电" |
| 2 | `MONITER_PLCHG_STATUS` | 同上，监视副本 |
| 3 | `BAT_PLUG_STATUS` | 电池拔插标志 |
| 4 | `IS_NVRAM_FAIL_MODE` | NVRAM 失效 |
| 5 | `MONITOR_SOFF_VALIDTIME` | 关机计时有效 |
| **[15:9]** | **`CON0_SOC`** | **软件写回的 SOC（0~100，7 bit）** —— 唯一像 SOC 的寄存器，用于跨重启保持，**不是硬件算的** |

另外两个"跨重启"存储：RTC spare 寄存器（经 nvmem cell）
- `nvmem-cell "initialization"`（spare0）：电池拔插标志 + 拔插时长（`[G]:670-717, 772-810`）
- `nvmem-cell "state-of-charge"`（spare3）：**上次的 UI SOC**（bit7 = 有效标志）（`[G]:719-770`）
- DT 绑定：`[DT-DTS] mt6855.dts:9188-9189`（`nvmem-cells = <&fg_init>, <&fg_soc>`）

⚠️ 这两个 cell 挂在 **MT6359/PMIC 的 RTC** 上，mainline 侧没有该 RTC nvmem 提供者 ⇒ **我们读不到 RTC spare**，跨重启只能靠"OCV 重新锚定"或自己在 rootfs 里落盘（见 §6.5）。

### 2.6 上电是否需要初始化 / 校准？

| 问题 | 答案 | 依据 |
| --- | --- | --- |
| 需要 NVRAM 初始化吗？ | **不需要**。BM 内没有电量计 NVRAM；唯一"标定"是 `0x263` 的 R_fg 档位（bootloader 已设）和 AUXADC 的 efuse gain/offset（`0x46E/0x470`，出厂烧好，芯片自动应用，只有 PWRON OCV 的 ship-reset 分支需要软件补一次） | `[G]:1126-1168, 3851-3857, 2931-2965` |
| 需要 Qmax 学习吗？ | **芯片侧不需要，但 MTK 的 Qmax 老化是 Android 用户态干的**：`FG_DAEMON_CMD_SET_QMAX` / `SET_AGING_FACTOR` / `SET_BAT_CYCLES` 通过 netlink 下发（`[D]:3928-3945`）。内核只使用 DT 表里的 qmax（`[A]:1810-1833`） | `[D]:3860-3950`, `[A]:772-773` |
| 需要 cycle count 吗？ | 无硬件寄存器；`fg_sw_bat_cycle_accu()` 是 weak 函数，由用户态/MD 实现（`[B]:94-97`） | `[B]:94, 651-665` |
| 上电要做什么？ | ① 确认 FGADC 在跑（CAR 会动）；② 需要低电流 OCV 就打开 `FG_ZCV_DET_EN`；③ 不要盲目复位 CAR（会丢掉 bootloader 已累计的量） | `[G]:2076-2098, 2565-2575, 3309-3340` |
| 每颗机器要单独校准吗？ | 不需要。`CAR_TUNE_VALUE=101`（1.01）是**项目级常数**，不是单机校准；R_fg 5 mΩ、PCB 70 mΩ 也是常数 | `[DT-PROP]:16-30`, `[B]:1488-1492` |

**结论**：BM 的初始化成本远低于预期 —— 没有 NVRAM，没有 Qmax 学习依赖，没有单机校准数据。**这正是方案 B 可行的关键前提。**

---

## 3. 厂商算法拆解（mtk_battery_algo）

### 3.1 数据流

```
Android HAL/batterypwr ──sysfs/netlink──> mtk_battery (gm)  ──gauge_get_property()──> mtk6375-gauge
                                              │                      │
                                        mtk_battery_algo         FGADC 寄存器 (CAR/CUR/IAVG/ZCV)
                                              │
                                        power_supply "battery" → CAPACITY
```
`gauge_get_property()` 只是"按枚举下标调 gauge 驱动里注册的 getter"（`[B]:1361-1403`），**没有任何框架耦合**。我们要做的，就是在 mainline 驱动里把这几个 getter 直接实现掉。

### 3.2 单位约定（务必对齐，否则差 10 倍）

| 量 | 内核内部单位 | 说明 |
| --- | --- | --- |
| `car` / `ncar`（库仑） | **0.1 mAh** | `coulomb_get()` 把 `raw×0.085µAh` 换算成 0.1 mAh（`[G]:1571-1585`） |
| 电流 | **0.1 mA** | `instant_current()` 输出 0.1 mA，`[B]:681-694` 再 `×100` 变 µA |
| 电压（FG/AUXADC 锁存） | **0.1 mV** | `reg_to_mv_value()` 实际输出 0.1 mV（见 §2.3 的交叉验证） |
| 电压（PMU ADC / iio） | mV | `[MAIN]` 现在用的就是 mV |
| SOC / DOD | **0.01 %**（0~10000） | `fg_c_soc = 10000 - fg_c_dod` |
| Qmax | **0.1 mAh** | 默认 `QMAX_SEL=1`（by vboot）时直接取表格 mah 列（已是 0.1 mAh）；`QMAX_SEL=0` 时才用 `g_Q_MAX(mAh)×10`（`[A]:370-380, 495-593`） |
| `ui_soc` | **0.01 %** | 送入 power_supply 时 ÷100 |

### 3.3 核心公式（只有三行）

`[A] fgr_update_c_dod():1180-1201`：

```c
car        = gauge_get_int_property(GAUGE_PROP_COULOMB);   /* 0.1 mAh，充正放负 */
fgr_update_quse(gm, 1);                                    /* quse_tb1 = qmax × aging/10000 */
fg_c_dod   = fg_c_d0_dod - car * 10000 / quse_tb1;         /* 0.01 % */
fg_c_soc   = 10000 - fg_c_dod;
```
- `fg_c_d0_dod`：**锚点 DOD**（来自 OCV 查表，见 §3.4）
- `quse_tb1`：**Qmax（0.1 mAh）**，= DT 表 qmax × 老化系数（正常 10000 = 1.0）
- `car` 本身带符号，所以放电时 DOD 自然增大

### 3.4 锚点 DOD 怎么来（`fgr_dod_init()`，`[A]:1203-1266`）

```
1) con0_soc  = SYSTEM_INFO_CON0[15:9]     (上次软件写的 SOC，0~100)
   rtc_soc   = RTC spare3 (ui_soc 持久化)
2) init_swocv = PTIM_BATTERY_VOLTAGE × 10   (0.1mV)   ← 开机时的电池电压
3) if (rtc_soc == 0 || con0_soc == 0)        /* 都不靠谱 → 纯 OCV 锚定 */
        fg_c_d0_soc = OCV_to_SOC_c(init_swocv);
   else
        fg_c_d0_soc = con0_soc × 100
4) fg_c_d0_ocv = SOC_to_OCV_c(fg_c_d0_soc);
   Set_fg_c_d0_by_ocv(fg_c_d0_ocv);          /* dod = OCV_to_DOD_c(ocv) */
5) fg_adc_reset();  fgr_update_c_dod();      /* 记录 car 基线 */
```
**boot OCV 的选取**还有一层可靠性逻辑（`[G] boot_zcv_get():2401-2560`）：在 `PWRON / PLUG_IN / WAKEUP / CHARGER_ZCV / SW_OCV` 五个候选里选，若 `|hw_ocv − sw_ocv| > 阈值(300，即 30 mV)` 或 `< 28000`（2.8 V）就判定硬件 OCV 不可靠，退回软件 OCV。**这套逻辑我们没必要全抄**，但"多源候选 + 合理性检查"的思想要保留（见 §6.2）。

### 3.5 ZCV 表：温度插值 + vboot 归一化（`fgr_construct_battery_profile()`，`[A]:225-445`）

```
温度 t 落在表 i-1 / i 之间（表按 T0=50℃, T1=25℃, T2=10℃, T3=0℃, T4=-7℃ 排列）
  → 对 100 个表格点逐点线性插值：mah / voltage / resistance / rdc
  → 同时插值 qmax、pseudo1、pseudo100、shutdown_hl_zcv
```
**Qmax 的确定方式（`QMAX_SEL`，默认 1 ⇒ "by vboot"）**，`[A] fg_construct_battery_profile_by_vboot():495-593`：

```
vboot_t = pmic_min_vol(T) + iboot × Rac / 10000      /* 关机点电压 */
qmax    = 表中"电压 = vboot_t"处插值出来的 mah       /* 0.1 mAh */
for i in 0..99: percentage[i] = mah[i] × 10000 / qmax
```
也就是说 **0% 定义在"关机电压点"，100% 定义在表格第一点（4.47 V）**，Qmax 由曲线自己决定 —— 不需要外部给 Qmax 常数。这和我们的表结构一致，可以照抄。

> 表里 `pmic_min_vol` 来自 `[DT-DIM2] g_PMIC_MIN_VOL`（T0..T9 对应 33000/32500/32500/32200/31360/31000…，单位 0.1 mV），`pon_iboot` 来自 `g_PON_SYS_IBOOT`（5000 = 500 mA），`Rac` 来自 PTIM 通道。

### 3.6 IR 补偿（`fg_compensate_battery_voltage_from_low()`，`[A]:595-697`）

```c
/* curr 单位 mA，电阻单位 0.1 mΩ */
IR = (curr × (R_profile×DC_ratio/100 + r_fg_value + fg_meter_resistance)) / 1000 / 10   [mV]
V_with_IR = V_table(percent) + IR
```
代入本机参数（`[DT-PROP]:16-30`）：`r_fg_value = 10×5 = 50`（5 mΩ）、`fg_meter_resistance = 10×70 = 700`（70 mΩ）、`DC_ratio = 100`。
⇒ **R_total(mΩ) = R_profile(mΩ) + 5 + 70 = R_profile + 75**。用表格裸值反算验证：空电附近 `R_profile = 580 → 58 mΩ`，`500 mA × (58+75) mΩ = 66.5 mV`，与代码 `(500×1330/1000+5)/10 = 66.5` 完全吻合 ⇒ **表格 resistance 列的单位就是 0.1 mΩ**。

厂商用"从低 SOC 往上扫、找到 V_table+IR 首次超过实测电压"的方式求解（即隐式迭代），我们直接做 2~3 次不动点迭代等价且更简单。

### 3.7 UI SOC：迟滞 + 平滑（决定用户看到什么）

- `fgr_update_uisoc_threshold()`：`ht_gap/lt_gap` 随 Qmax 与当前 SOC 动态调整，下限 `CAR_MIN_GAP`（`[A]:863-905`）
- `fgr_bat_int2_h_handler()` / `_l_handler()`：按 `delta_car × 100 / gap` 每次最多走 1%（`[A]:1483-1601`）
- 放电末端强制线性下爬：`low_tracking_enable` 时每 10 s 减 1%（`fgr_time_handler():1623-1654`）
- 最后还有一道 **UI 平滑** `battery_soc_smooth_tracking_new()`：84~90% 有一个映射表，遇到跳变时限速（充电 15~60 s/1%，放电 30~60 s/1%）（`[B]:475-570`）
- 满充逻辑：`PSEUDO100`（本机 97%）+ `KEEP_100_PERCENT`（`[DT-PROP]:36-56`）

⇒ **方案 B 里我们需要一个简化版：单调性约束 + 限速（例如 60 s 内最多 1%）+ 末端线性下爬**。这是"看起来准"的关键，不能省。

---

## 4. 四种方案对比

| # | 方案 | 工作量 | 精度预期 | 风险 | 结论 |
| --- | --- | --- | --- | --- | --- |
| **A** | 纯电压 OCV 表 + IR 补偿（现有驱动的增强版） | **1~2 天**（~200 行） | 常温 **±3~5 %**；低温/大电流 **±6~8 %**；充电 CV 段误差小（电流小） | 低。只用已验证的 PMU ADC；缺点是重载/温度突变时仍会偏，且**无法感知 Qmax 老化** | ✅ **立刻做**，作为 baseline 与 B 的 fallback |
| **B** | **BM 库仑计积分 + OCV 锚定 + 表值 Qmax** | **+3~5 天**（~450~600 行，含表） | 常温 **±2 %**；一个开机周期内几乎无漂移；跨重启靠 OCV 锚定（±2~3 %） | 中。需先验证 0x1a 可读 + 字节序（§7.1）；无中断只能轮询；跨重启 SOC 可能跳变（需平滑） | ✅ **推荐目标** |
| **C** | 移植 vendor `mt6375-gauge.c` 算法核心，剥离 mtk_charger | 直接移植：**3~6 周**（3.1 万行依赖）；"只抄算法"：**≈ 方案 B** | 理论最好（±1~2 %，含 Qmax 学习/NAFG/ZCV 全部机制） | **高**：依赖 charger_class/netlink 守护进程/12 路 IRQ/nvmem RTC/iio NTC 表，mainline 全都没有；厂商代码内部单位混乱（`×100` vs `×1000`），调试成本极高 | ❌ 不推荐整驱动移植；**只取其公式（= B）** |
| **D** | 直接用 BM 硬件 SOC 寄存器 | 0.5 天（试读） | — | **不存在该功能**。`SYSTEM_INFO_CON0[15:9]` 是软件写的 scratch，冷启动后不更新（要等我们的驱动写） | ❌ 设计上不成立 |

### 4.1 A 与 B 的差距到底在哪

| 场景 | A（OCV+IR） | B（库仑计） |
| --- | --- | --- |
| 静置 30 min 后 | ±1~2 %（很好） | ±1~2 % |
| 持续 1 A 放电 | ±4~6 %（内阻表若不准则更差） | ±2 % |
| 充电 CV 段（30 mA） | ±2 %（电流小，IR 小） | ±2 %，且能正确停在 100 % |
| 快充大电流（2~3 A） | ±8 %（IR 项主导，表不准） | ±2~3 % |
| 温度骤变（-7 ℃ ↔ 25 ℃） | 需 R 随温度变（58→298 mΩ，**5 倍**），误差可到 ±8 % | 同样依赖 R，但只用于锚点，累计误差不放大 |
| 电池老化（Qmax 从 5122 降到 4500） | 无感知，满充后仍报 100 %，实际少 12 % | 同样无感知，但可后续加"满充/关机双锚点"自学习（§6.6） |
| 手机放一夜（自放电/休眠电流） | 电压法天然正确 | 库仑计漏计休眠电流会有漂移（BM 在休眠时仍在积分，若 PMIC 掉电则丢） |

---

## 5. ZCV / 电池参数表在哪（可不可以直接用）

### 5.1 位置与格式

**本机真实表**：`[DT-TABLE] arch/arm64/boot/dts/mediatek/bat_setting/mt6855_battery_table_ext.dtsi`

```
battery0_profile_t0_num = <100>;
battery0_profile_t0_col = <4>;
battery0_profile_t0 =
<
0	44640	580	406      ← 列含义：mah(0.1mAh)  voltage(0.1mV)  resistance(0.1mΩ)  charge_rdc0(0.1mΩ)
517	44468	576	403
...
>;
```
- **15 张表**：`battery{0,1,2}_profile_t{0,1,2,3,4}`，每张 100 点、4 列
- 对应的 **C 数组名**：DT 属性由 `[B] fg_custom_parse_table():1859-1930` 解析进 `struct fuelgauge_profile_struct fg_profile[MAX_TABLE][100]`（字段 `mah / voltage / resistance / percentage / charge_r.rdc[]`，结构见 `[H] mtk_battery.h:365-387`）；编译期内置的兜底数组是 `[T] fg_profile_t0..t9[4][100]`（**非本机数据**）。第 4 列落在 `charge_r.rdc[0]`。
- 3 个 battery id × 5 个温度点；温度映射来自 `[DT-PROP]`：
  `TEMPERATURE_T0=50 ℃, T1=25 ℃, T2=10 ℃, T3=0 ℃, T4=-7 ℃`（`[DT-PROP]:32-47`）
- 引用链：`mt6855.dts → bat_setting/mt6855_battery_prop.dtsi → mt6855_battery_table_ext.dtsi`（`[DT-PROP]:73-74`），`ACTIVE_TABLE = <(6)>`（`[DT-PROP]:70`）
  > 小陷阱：dtsi 里声明了 `TEMPERATURE_T0..T5`（6 档，含 `-10 ℃`）且 `ACTIVE_TABLE=6`，但 ext 表文件里**只提供了 t0..t4 五张表**。`[A] fg_get_profile()` 按 `active_table_number` 遍历时第 6 项是空表（全 0）。**我们只取 t0..t4 这 5 张即可**（vendor 实际生效的也是这 5 张 + 温度插值），不要照抄 `ACTIVE_TABLE=6`。
- 电池 id 来源：`g_battery_id_voltage = {500000, 1000000, 1500000, -1}`（`[T]:338-340`）+ 认证芯片（本机 `auth_battery.dtsi`：`acl_slg`=main / `st_stick`=second / `maxim_ds28e30`=third，`arch/arm64/boot/dts/mediatek/auth_battery.dtsi`）⇒ bat0/1/2 对应三家供应商电池

**校验**（脚本解析出来的）：`DOD_max = 51220 / 52020 / 51950`（0.1 mAh）⇒ **5122 / 5202 / 5195 mAh**，与 Note 14 5G 标称 5110 mAh 一致 ✅
（对比：`[T] mtk_battery_table.h:527` 的 `fg_profile_t0` DOD_max = 29760、`g_Q_MAX = 2946`，那是 **MTK 参考表**，**不是本机数据** ❌）

### 5.2 抓出来的表（bat0，已按 vendor 规则 `qmax = 表中电压=3300 mV 处的 mah` 归一化成 SOC→OCV）

**25 ℃（T1，推荐默认表）**，`qmax = 5057 mAh`：

| SOC % | 100 | 95 | 90 | 85 | 80 | 75 | 70 | 65 | 60 | 55 | 50 | 45 | 40 | 35 | 30 | 25 | 20 | 15 | 10 | 5 | 0 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| OCV mV | 4469 | 4407 | 4357 | 4301 | 4241 | 4179 | 4119 | 4064 | 4014 | 3956 | 3901 | 3867 | 3840 | 3819 | 3800 | 3777 | 3754 | 3726 | 3696 | 3681 | 3300 |
| R mΩ | 78 | 75 | 74 | 72 | 73 | 75 | 76 | 83 | 93 | 89 | 70 | 68 | 70 | 73 | 76 | 68 | 68 | 69 | 68 | 79 | 179 |

其它温度（同样已归一化，用于温度插值）：

| T | qmax | OCV@100% | OCV@50% | OCV@10% | OCV@0% | R@50% |
| --- | --- | --- | --- | --- | --- | --- |
| 50 ℃ (t0) | 5023 mAh | 4464 | 3900 | 3684 | 3300 | 55 |
| 25 ℃ (t1) | 5057 mAh | 4469 | 3901 | 3696 | 3300 | 70 |
| 10 ℃ (t2) | 5063 mAh | 4472 | 3898 | 3696 | 3300 | 98 |
| 0 ℃ (t3) | 5122 mAh | 4473 | 3891 | 3688 | 3534 | 144 |
| -7 ℃ (t4) | 5122 mAh | 4474 | 3887 | 3682 | 3645 | 248 |

**两个重要发现**：
1. **各温度点的 OCV 曲线几乎重合**（100% 只差 10 mV，50% 只差 14 mV）⇒ **温度补偿对"电压→SOC"映射几乎无影响**；温度的影响全在 **Qmax（±2 %）** 和 **内阻（58→298 mΩ，5 倍！）**。
   ⇒ 结论：方案 A/B 里，"温度补偿"要做在 **IR 项和 Qmax** 上，不必花力气做 OCV 曲线的温度表（保留插值框架即可）。
2. 0 ℃/-7 ℃ 的 0% 点电压抬到 3.53/3.65 V，这是低温下放电截止电压上移的真实特性 —— 低温时**不能**再用 3.3 V 当 0%。

### 5.3 能否直接抓出来用？

**可以，而且建议直接内嵌到驱动里**（因为 mainline 侧没有 DT 绑定这条路，也没有 OF 解析的便利）：

- 从 `[DT-TABLE]` 用脚本导出成 C 数组（`{ocv_mv[21], r_mohm[21]}` × 5 温度 = 210 个 short ≈ 420 B，完全可接受）
- 保留 100 点原始分辨率更好（线性插值精度更高，尤其 0~5% 的陡降段）；100 点 × 5 温度 × 3 电池 × 3 字段 = 4.5 k 个常量，也才 ~9 KB，推荐 **保留 100 点 + 常数表**
- 生成脚本一行命令即可（`python3` 解析 dtsi 的 `<>` 块），**建议把生成脚本一并入库**（`scripts/gen_batt_table.py`），保证可追溯

⚠️ 缺口：`beryl/cust.dtsi`（`beryl.dts:296` 的 `#include <beryl/cust.dtsi>`）**没有随 OSS 发布**，所以无法 100% 确认 beryl 是否覆盖了 `mt6855_battery_prop.dtsi` 里的值。但 `mt6855_battery_table_ext.dtsi` 的容量/曲线与本机电池规格高度吻合（5110 mAh、4.47 V 满充），可以放心使用；若以后拿到 cust.dtsi，只需替换表数据，不动代码。

---

## 6. 最小实现方案（关键代码骨架）

### 6.1 总体结构（在现有 `mt6375_beryl.c` 上增量扩展，不重写）

```
mt6375_beryl.c
├── reg access 层（已有）
│   ├── mt6375_read/write(adap, slave, off, ...)      ← 现有，slave 参数即 bank 对应从机
│   └── bm_read/bm_write(off,...)    = slave 0x1A      ← 新增（bank 2）
├── PMU ADC 层（已有，已验证）
│   └── adc_mv(chan)  ch4 VBAT±1.25mV, ch6 IBAT±2.5mA, ch8 TEMPJC
├── FG 原语层（新增，~150 行）
│   ├── fg_latch_pre() / fg_latch_post()               ← 0x270/0x26F 握手
│   ├── fg_read_car()        → 0x278 32bit, 0.1 mAh
│   ├── fg_read_current()    → 0x2E7 16bit, 0.1 mA（备用/交叉校验）
│   ├── fg_read_poweron_ocv()→ 0x40C 15bit + rdy, 0.1 mV
│   ├── fg_read_zcv()        → 0x412 15bit, 0.1 mV
│   ├── fg_zcv_det_en(bool)  → 0x26D bit2
│   └── fg_echo_soc_to_hw()  → 0x2F9[15:9] 写回（可选，跨重启用）
├── 表 & 数学层（新增，~200 行）
│   ├── batt_tbl[5][100] = { ocv_0p1mv, r_0p1mohm }    ← 从 DT-TABLE 生成
│   ├── tbl_pick(temp) → 上下两张表 + 权重
│   ├── ocv_to_dod(ocv_0p1mv, temp) → DOD 0.01%
│   ├── dod_to_ocv(dod, temp) → 0.1 mV
│   ├── qmax_at_temp(temp) → 0.1 mAh
│   └── r_at_dod(dod, temp) → 0.1 mΩ
└── SOC 引擎层（新增，~200 行）
    ├── soc_anchor_from_ocv()
    ├── soc_update_from_car()
    ├── soc_ui_smooth()            ← 单调 + 限速 + 末端线性
    └── soc_poll_work()            ← delayed_work 30 s
```

### 6.2 状态机与锚定策略（方案 B）

```c
struct beryl_soc {
    /* 硬件基线 */
    s32 car_base;            /* 锚定时刻的 CAR，0.1 mAh */
    int dod_base;            /* 锚定时刻 DOD，0.01% */
    int qmax;                /* 0.1 mAh（表值 × 老化系数/10000） */
    int aging_factor;        /* 10000 = 1.0，可后续持久化 */

    /* 最近一次测量 */
    int vbat_mv, ibat_ma, temp_c;
    int ocv_0p1mv, ir_mv;

    /* 输出 */
    int dod, soc, soc_ui;    /* 0.01%, 0.01%, 0..100 */
    unsigned long anchor_jiffies;
    bool anchored, full_seen, empty_seen;
};
```

**开机锚定（`soc_anchor_from_ocv`）**

```
ocv = fg_read_poweron_ocv();                    /* 0x40C，返回 0.1mV，rdy 位 */
if (!rdy || ocv < 28000 || ocv > 46000)         /* 不可靠 → 软件 OCV */
        ocv = (vbat_mv - ibat_ma * R(dod_guess, temp) / 1000) * 10;
/* IR 补偿：iboot 电流用当前 IBAT；R = R_table + 75 mΩ */
dod_base = ocv_to_dod(ocv, temp_c);
car_base = fg_read_car();
qmax     = qmax_at_temp(temp_c) * aging_factor / 10000;
```
无害化处理：`dod_base` 夹在 [0, 10000]；若 `ocv` 落在 3300~3400 mV 这种"空电崖"区间，赋值范围收窄到 9500~10000。

**运行期（`soc_update_from_car`，每 30 s 或每次 `get_property`）**

```
car  = fg_read_car();
dod  = dod_base + (car - car_base) * 10000 / qmax;   /* 充正放负 */
dod  = clamp(dod, 0, 10000);
soc  = 10000 - dod;
```

**静置重锚（重要，对抗自放电/漏计）**

```
if (!charging && |ibat| < 50 mA && 已稳定 > 5 min)
        ocv = vbat_mv - ibat*R/1000;
        dod_new = ocv_to_dod(ocv, temp);
        if (|dod_new - dod| > 500)           /* > 5% */
                dod = (dod_new*3 + dod) / 4;  /* 慢融合，避免跳变 */
        /* 融合后重置 car_base/dod_base，避免重复计入 */
```

**满充/放空锚点（顺带做极简 Qmax 学习，可选）**

```
if (charging && vbat > 4380 && |ibat| < 120) full_seen = true;   /* CV 收尾 */
if (full_seen && !charging && soc < 200) {
        /* 本次完整放电实际放出的容量 = car 变化量 → 反推 Qmax */
        qmax_measured = (car - car_at_full) * -1;    /* 0.1 mAh */
        if (qmax_measured > 30000 && qmax_measured < 60000)
                qmax = (qmax*15 + qmax_measured) / 16;
        full_seen = false;
}
```
（这一步是"穷人版 Qmax 学习"，厂商是放 Android 用户态做的；我们只在**完整循环**上做，风险可控，可默认关闭。）

### 6.3 方案 A 的骨架（第 1 步，先上这个）

```c
static const short ocv_25c_mv[21] = {   /* 来自 [DT-TABLE] bat0 t1 */
 4469,4407,4357,4301,4241,4179,4119,4064,4014,3956,3901,3867,3840,3819,3800,3777,3754,3726,3696,3681,3300 };
static const short r_25c_mohm[21] = {
   78,75,74,72,73,75,76,83,93,89,70,68,70,73,76,68,68,69,68,79,179 };

#define R_FG_MOHM        5
#define R_PCB_MOHM       70

static int capacity_ocv_ir(int vbat_mv, int ibat_ma, int temp_c)
{
    int soc = 100, i, r, ir;

    /* 初值：用 25℃ 表直接查 */
    soc = ocv_lookup(ocv_25c_mv, 21, vbat_mv);
    /* 2~3 次不动点迭代：R 依赖 SOC，SOC 又依赖 IR */
    for (i = 0; i < 3; i++) {
        r  = r_lookup(r_25c_mohm, 21, soc) + R_FG_MOHM + R_PCB_MOHM;
        ir = ibat_ma * r / 1000;                 /* mV */
        soc = ocv_lookup(ocv_25c_mv, 21, vbat_mv - ir);
    }
    return soc;
}
```
温度补偿（第 1 步可先只对 R 做）：`r = interp(r_25c, r_10c, temp)`，表已在 §5.2 备好。
> 注意 `ibat_ma` 符号：**充电为正**（PMU ADC ch6 现在的读数就是正 25~32 mA 充电）。若实测反向，只改一个符号。

### 6.4 轮询与上报

```c
#define SOC_POLL_MS 30000
static void soc_poll_work(struct work_struct *w)
{
        beryl_read_all();            /* vbat/ibat/temp（PMU ADC）+ car（BM） */
        soc_update_from_car();
        if (!charging && quiet) soc_reanchor();
        soc_ui_smooth();             /* 单调 + 限速 */
        power_supply_changed(b->psy);
        schedule_delayed_work(&b->soc_work, msecs_to_jiffies(SOC_POLL_MS));
}
```
- `get_property(CAPACITY)` **必须只返回缓存值**（不能每次读 i2c 做 latch，太慢/可能睡死）；若缓存超过 5 s，就地触发一次轻量更新（只读 CAR，不做 latch 全流程）。
- 一并上报：`POWER_SUPPLY_PROP_CHARGE_COUNTER`（= soc × qmax / 100，µAh）、`CURRENT_AVG`（用 IAVG 0x28C）、`CAPACITY_LEVEL`。

### 6.5 跨重启 SOC 保持（可选，但建议做）

mainline 读不到 RTC spare（§2.5），两个可行办法：

1. **最佳**：开机用 `0x40C` power-on OCV 锚定（前提是关机后放了一会儿或关机时接近静置）——**默认走这条**，不需要持久化。
2. **补强**：`soc_ui` 变化超过 1% 时写一个小文件 `/var/lib/mt6375-batt`（JSON/两行文本：`soc`、`boot_id`），开机读到就用它做 `dod_base`，然后与 OCV 锚定值做合理性检查（相差 > 10% 就以 OCV 为准，并限速爬过去）。
   注意：只要 rootfs 可写（`rootfs/debian13/debian-init` 挂的是 eMMC 根，可写）。
3. 也可顺手把 `soc` 写回硬件 `0x2F9[15:9]`（`fgauge_set_info(GAUGE_PROP_CON0_SOC)` 等价），这样即使换成 Android 也能读到，但对我们自己重启**没有**帮助（只能读回上次自己写的值——除非别人写，否则就等于文件）。

### 6.6 需要新增/修改的代码清单

| 文件 | 改动 | 说明 |
| --- | --- | --- |
| `drivers/power/supply/mt6375_beryl.c` | +400~600 行 | 上述 FG 层 + 表 + 引擎 |
| `drivers/power/supply/batt_table.h`（新） | ~4.5 k 常量 | 由 `scripts/gen_batt_table.py` 从 `[DT-TABLE]` 生成 |
| `scripts/gen_batt_table.py`（新，可选） | ~60 行 | 解析 dtsi → C 数组，保证可追溯 |
| `drivers/power/supply/README.md` | 更新 | 删掉"capacity 是电压推导的"那段已知限制 |
| 其它 | 不改 | 不做 DT 绑定，不动 i2c 补丁 |

---

## 7. 验证方法

### 7.1 第 0 步：BM 通路 bring-up（**先做这个，失败则回退方案 A**）

| 测试 | 方法 | 判据 |
| --- | --- | --- |
| 0x1a 是否在线 | 读 `0x263`、`0x2F9`、`0x26F` | 读出非 0xFF/0x00 且多次一致；不干扰对 0x34 的访问 |
| power-on OCV | 读 `0x40C` | bit15 常为 1；`raw×0.2246 mV` 落在 3.0~4.5 V |
| **字节序（关键）** | 充电中读 `0x2E7`，按 LE 和 BE 各解一次 16 bit 有符号，与 PMU ADC ch6（2.5 mA/LSB，已知 ~25~32 mA）比 | 只有一种解与 PMU 值同量级、同符号（<±20%） |
| CAR 是否在跑 | 60 s 内读 3 次（带 latch） | 单调变化；`ΔCAR×0.085 µAh` ≈ `∫IBAT dt` |
| **CAR 端序（决定性）** | 放电 10 min @ ~1 A（`charge_enable=0` + 满载），记录 ΔCAR | 正确端序：1000 mA × 10 min = 166.7 mAh ⇒ 原始计数 ΔCAR ≈ 166.7 mAh / 0.085 µAh ≈ **1.96e6**（经 `coulomb_get()` 换算后 ≈ **1667**，单位 0.1 mAh）；错误端序会给出荒谬值或符号相反 |

> 端序提示：**PMU AUXADC 结果已实测为大端**（`0x1AA+…`，现有驱动 `d[0]<<8|d[1]` 得到 4361 mV 正确）；而 `0x40C/0x412` 这类锁存在 HK2 bank（从机 0x64），**尚未实测**，vendor 代码同样用 `regmap_raw_read` 直接落 `u16` 后按主机序解释（arm64 ⇒ 小端）。**两者可能不一致，必须以 §7.1 的实测为准，把结论写进注释，别猜。**

### 7.2 表与转换的基本自检

```bash
# 静置后：cell 电压 vs 表
cat /sys/class/power_supply/battery/{voltage_now,current_now,temp}
# 25C、静置 30min、|I|<20mA 时应满足（对照 §5.2 的 25C 表）：
#   4465 mV → 100%      4361 mV → ~90%   ← 当前驱动在这里报 100%
#   4241 mV → ~80%      4014 mV → ~60%
#   3901 mV → ~50%      3840 mV → ~40%
#   3754 mV → ~20%      3700 mV → ~11%
#   3400 mV → ~1%       3300 mV → 0%
```
多点比对：至少取 **4.45 / 4.20 / 4.00 / 3.85 / 3.70 / 3.45 V** 六个点，与 Android 同一状态下 `Settings → 电池` 显示的百分比对比。

### 7.3 库仑计精度（方案 B 的验收）

**放电积分法**（最强证据）：
```bash
# 固定负载：charge_enable=0，跑 stress-ng --cpu 8，每 30 s 记一行
# 记录 t, voltage_now, current_now, capacity, temp, 以及（调试）car
# 结束后：Σ(I×Δt) = 实际放出容量；与 Qmax=5057 mAh 比
```
判据：`|Σ - 5057| / 5057 < 3%`（允许温度/老化偏差）。

**充放电全程对比 Android**（最实用）：
1. 充满到 100%（CV 收尾，`IBAT<100 mA`），记 Android 的 100%
2. 同步放电（同一负载脚本跑两遍：一次 Android、一次 mainline，或用同一台机反复刷机对比曲线）
3. 每 5% 记录一次，画两条曲线
4. 判据：**中段（20~90%）绝对误差 ≤ 2%，两端（<10%、>95%）≤ 4%**，且**不允许出现向上的跳变（放电时）**，`d(capacity)/dt` 在末端应线性

**充电测试**：从 ~5% 充到 100%，检查容量单调上升、到 100% 后不再回退；CV 段（`IBAT` 30 mA 左右）仍能保持 100%。

**重启测试**：50% 时 `reboot`，开机 60 s 内读容量，应在 **47~53%** 之间（不能跳回 100%，也不能掉到 20%）。

**24 h 混合使用漂移**：与 Android 读数对比，误差不应随时间单调扩大（若扩大 ⇒ 休眠漏计电流，需缩短轮询或在 suspend/resume 时补一次）。

### 7.4 回归与回退

- 保留 `/sys/devices/platform/mt6375-battery/soc_source`（`ocv` / `coulomb`）开关，出问题时 `echo ocv >` 立即回到方案 A；
- 暴露调试属性：`fg_car`、`fg_ocv_mv`、`fg_ir_mv`、`fg_qmax`、`soc_raw`、`soc_ui`、`dod_base`、`car_base` —— 验证期全靠这些；
- 每次改动都跑 7.1 的 CAR 端序测试（最容易悄悄错的地方）。

---

## 8. 风险清单（按严重度）

| # | 风险 | 影响 | 缓解 |
| --- | --- | --- | --- |
| 1 | **BM（0x1a）在 mainline 下不可访问**（从未验证过） | 方案 B 不可行，退回 A | 第 0 步先测；失败则只上 A（A 本来就要做） |
| 2 | **BM 多字节寄存器端序不明**（vendor 代码与实测 PMU 端序矛盾） | 库仑值完全错，SOC 乱跳 | §7.1 决定性测试；驱动里做显式 decode 函数 + 自检（ΔCAR vs ∫I dt） |
| 3 | 无中断线，只能轮询 | ZCV/NAFG/水位中断全都用不上；响应变慢（30 s 粒度） | 30 s 轮询足够（硬件在积分）；`get_property` 时按需刷新 |
| 4 | **温度来源不准**：`TEMPJC`（ch8）是 PMIC 结温，不是电池温度；真正的电池温度要走 `BATON`（`0x408`，0.674 mV/LSB），但 NTC 分压参数（`RBAT_PULL_UP_R`）在未发布的 `beryl/cust.dtsi` 里 | 低温/大电流时 IR 与 Qmax 取错档（R 差 5 倍） | 阶段 1 用 `TEMPJC`（+ 经验偏置）；同时记录 `BATON` 原始值，与 Android `mtk_battery` 报的温度做 3 点（冰/室温/体温）标定，反推 NTC 参数 |
| 5 | 跨重启 SOC 跳变 | 用户观感差 | OCV 锚定 + 文件持久化 + 限速平滑（§6.5） |
| 6 | battery id 读不到（认证芯片驱动未移植：onewire/ds28e30/slg） | 若实际是 bat1/bat2，Qmax 差 1.5%、曲线略有差异 | 默认 bat0 表（|ΔQmax| = 80 mAh ≈ 1.5%，可接受）；把 id 做成模块参数备用 |
| 7 | 方案 B 的"Qmax 老化"无输入（Android 靠用户态） | 电池老化后满充仍报 100%，实际容量低 | 可选 §6.2 的"满充-放空双锚点"极简学习，默认关闭 |
| 8 | 休眠/挂起时驱动不跑 | 若 BM 也掉电，则会漏计 | 实测 BM 在 suspend 期间是否继续累加（读 CAR 前后对比）；掉电就必须靠 OCV 重锚 |
| 9 | 现有 `status` 判定（`vbat>=4250` 判 FULL）与新表冲突 | 会在 90% 就报 FULL | 改用 `IBAT < 100 mA && vbat > 4400` 判满；见 `[MAIN]:200-209` |

---

## 9. 附录：证据索引（claim → file:line）

| 结论 | 证据 |
| --- | --- |
| bank→从机映射（0x1a=BM, 0x34=PMU, 0x64=HK2…） | `[MFD] mt6375.c:59-80` |
| CAR/NCAR/CUR/IAVG/NTER 寄存器与 LSB | `[G]:60-89, 190-212, 623-668, 1057-1090, 1388-1473, 1508-1723` |
| latch 握手（0x270/0x26F） | `[G]:532-613` |
| ZCV/OCV 锁存与转换公式（2.246 mV/LSB，即 0.1 mV 输出） | `[G]:486-521` + `[ADC]:278-300`（7360/2^15 交叉验证） |
| PWRON/WAKEUP/PLUGIN ZCV 读取 | `[G]:1092-1200` |
| ZCV 中断门限计算 | `[G]:1284-1328, 2100-2116` |
| SYSTEM_INFO_CON0 位域 + CON0_SOC 是软件 scratch | `[G]:812-891` |
| RTC spare nvmem（initialization / state-of-charge） | `[G]:670-810`, `[DT-DTS]:9188-9189` |
| R_fg 档位 `0x263` 由 LK 设定 | `[G]:3851-3857` |
| efuse gain/offset trim | `[G]:2931-2965` |
| 核心积分公式 `dod = dod0 - car*10000/qmax` | `[A]:1180-1201` |
| DOD0 初始化（OCV/PTIM/CON0_SOC） | `[A]:1203-1266` |
| 温度插值 + vboot 归一化 Qmax | `[A]:225-445, 495-593` |
| IR 补偿公式与电阻单位（0.1 mΩ） | `[A]:595-697`，参数 `[DT-PROP]:16-30` |
| UI SOC 迟滞/平滑 | `[A]:863-905, 1468-1601, 1623-1654`；`[B]:475-570` |
| CAPACITY/CURRENT_NOW 上报口径（×100 = µA） | `[B]:667-694, 724-745` |
| Qmax/aging/cycle 来自用户态 netlink | `[D]:3928-3945`，`[B]:94-97` |
| 本机电池曲线表与格式 | `[DT-TABLE]:13-537`（+ 解析脚本输出） |
| 温度点定义、CAR_TUNE、R_FG、PCB 电阻 | `[DT-PROP]:16-72` |
| 参考表（非本机） | `[T]:306-334, 527-940` |
| mainline 无 MT6375 驱动 | docker `mt6855-linux-src`：`drivers/mfd`, `drivers/power/supply`, `drivers/iio/adc` 目录列举 |
| 现有驱动只能读 PMU ADC、且 capacity 用 4.30 V 封顶表 | `[MAIN] mt6375_beryl.c:120-145, 225-227`；`README.md:72-82` |

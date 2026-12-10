# WiFi 去 Android 化改造：L1 进度（MT6855 / MT6631 CONNAC 1.x）

本文件记录「让 WiFi 不再依赖 Android 用户态（`wmt_loader` / `wmt_launcher`）」这一阶段
（记为 L1）的进展。**L1 已完成；冷启动 WiFi 全自动可用**：`wlan0` 自动关联
`OpenWrt_AX6S`、DHCP 拿到地址、`ping`/DNS/HTTP 全通（功能修复见 §6，
系统化 / 真实 MAC 持久化见 §7）。

> 2026-12-10 晚最终结论：此前所有「RAM code 下载阶段芯片异常
> （`<EXCEPTION> ipc=0xF03128B8`）」的根因是 **WiFi 驱动 probe 时 EMI 窗口还没就绪**，
> 导致 RAM code 的 EMI 段被静默丢弃、芯片在未写入的 EMI 上启动。**不是** DMA/地址映射
> 问题，也不是固件版本问题（1b patch + 1b RAM code 完全匹配）。修复见 §6。

## 1. 结论：L1 已完成，不需要 launcher 了

改动前：内核要 ROM patch 信息时走
`wmt_ctrl_get_rom_patch_info()` → `wmt_ctrl_ul_cmd("srh_rom_patch")` → 通过 `/dev/stpwmt`
请求 `/vendor/bin/wmt_launcher` → launcher 冷启动崩溃（`FORTIFY: memcpy 128→96`）→
6 秒超时 → 补丁下不去 → MCU 跑进 `0x74` 异常向量 → `CONSYS-HW-PWR-ON, failed!(-7)` → 卡死。

改动后：**完全内核侧自给自足**，`wmt_launcher` 可以彻底不跑。

### 1.1 改动清单（都在仓库里）

| 文件 | 改动 |
| --- | --- |
| `drivers/wmt_drv/common_main/core/wmt_ctrl.c` | 新增 `wmt_rom_patch_files[]` 表 + `wmt_ctrl_rom_patch_info_local()`：用 `request_firmware()` 直接读 `/vendor/firmware/soc2_2_ram_{bt,wifi,mcu}_1c_1_hdr.bin`（1b 作回退），从 `struct wmt_rom_patch` 头里解析 `u4PatchAddr` / `u4PatchType`，自己填 `pWmtRomPatchInfo[]` |
| `drivers/wmt_drv/common_main/core/wmt_core.c` | `wmt_core_stp_init()`：检测到没有 HIF 配置时，直接装默认 BTIF 配置（`wmt_lib_set_hif(0x23)` = `STP_BTIF_FULL | WMT_FM_COMM<<4`），不再需要 launcher 的 `WMT_IOCTL_SET_STP_MODE` |
| `scripts/build_wifi_modules.sh` | **新增**：从仓库源码构建 5 个 WiFi 模块（用 docker 卷，不依赖 `/work` 硬编码路径），产物在 `/tmp/beryl-wifi-build/out/modules/` |

### 1.2 关键常量（逆向 + 实测确认）

补丁头 `struct wmt_rom_patch`（大端，偏移从文件头算）：

```
0x00 ucDateTime[16]   0x10 ucPLat[4]    0x14 u2HwVer   0x16 u2SwVer
0x18 u4PatchAddr      0x1c u4PatchType  0x20 u4CRC[4]
```

- EMI 偏移 = `u4PatchAddr & 0x00FFFF00` → **bt `0x170000` / wifi `0x2a0000` / mcu `0x0`**
  （注意：**不要**先做 `swab32`，直接对 `memcpy` 得到的值取掩码；实测两者差 256 倍）
- `patchName` 必须是 basename，内核 `firmware_class.path=/vendor/firmware` 会去那里找
- 本机固件是 **1c 版**（`soc2_2_ram_*_1c_1_*`，`WIFI_RAM_CODE_soc2_2_1c_1.bin`），
  1b 版是错的（会导致固件异常 `stp_trace32_dump <EXCEPTION> irq=0x16`）

## 2. 实测验证链（2026-12-10，冷启动）

```
[20.05] local patch info: soc2_2_ram_bt_1b_1_hdr.bin   type=0 hdrType=0 emiOff=0x170000
[20.05] local patch info: soc2_2_ram_wifi_1b_1_hdr.bin type=3 hdrType=3 emiOff=0x2a0000
[20.05] local patch info: soc2_2_ram_mcu_1b_1_hdr.bin  type=4 hdrType=4 emiOff=0x0
[20.06] [Rom Patch]Name=soc2_2_ram_bt_1c_1_hdr.bin,EmiOffset=0x170000,Size=0xa9710
[20.18] go into idle loop pass, count=[15]!
[20.18] consys_polling_goto_idle:0x18002600(0x1d1e)
[20.23] CONSYS-HW-PWR-ON, finish(0)                      ← 硬件上电成功
[20.23] WMT-CORE: default BTIF HIF info installed         ← 内核自装 HIF
[20.23] mtk_wcn_btif_open:btif_open succeed
[20.23] wmt_core_hw_check:get hwcode (chip id) (0x6855)
[20.23] mtk_wcn_soc_ver_check: SOC_CONSYS.E1 (0x8a00/0x8a00)
[20.26] wmt_stp_init_wpa / ant swap mode = 1 ...
[20.27] mtk_wcn_soc_do_calibration: Calibration start     ← 卡在这里
```

再往后（1c 固件）还能看到：

```
wlanDownloadFW: FW download Start
kalFirmwareOpen: Request FW image: WIFI_RAM_CODE_soc2_2__1.bin done
wlanGetConnacTailerInfo: N9: chip_info[14:E1] region_num[5] ...
asicFillInitCmdTxdInfo: TX CMD: ID[0x00] SEQ[10] LEN[2080]
```

## 3. 当前阻塞点：射频校准阶段卡死

`mtk_wcn_soc_do_calibration: Calibration start` 之后内核失去响应，
约 30 秒后看门狗复位（`bootinfo.pureason=kernel_panic`）。

昨晚（Android 预热状态下）同一步是可以过的：

```
mtk_wcn_soc_do_calibration: Calibration end (gWiFiCalSize=8192, Backup success)
```

### 可能原因（按可能性排序）

1. **NVRAM 数据是全零**：现在喂给 `WR-BUF:NVRAM` 的是 1024 字节 0。
   真实板级参数（MAC、TX power、Xtal trim）应该在设备的 `nvdata`/`protect1` 分区或
   `/vendor/firmware` 里，需要找出来喂进去。
2. **校准需要更长时间**：`do_calibration` 可能只是慢（RF 校准 10–30 s），
   我们 25 s 的超时 + 看门狗把它当卡死了。可以试着放宽超时/关掉看门狗再观察。
3. **EMI MPU 保护**：`mtk_wcn_wlan_emi_mpu_set_protection(false)` 在 mainline 上是空指针，
   校准要写 EMI 里的校准区，可能被 MPU 挡住。
4. **RF/PA 供电**：`wmt_plat_soc_gps_lna_ctrl: get consys pinctrl fail` 之类的告警说明
   部分 RF 引脚没配，校准可能需要。


## 3.1 校准卡点的精确定位（2026-12-10 追加）

加了 `init_script [i/N] <name> / tx done / rx done` 三行打印后，卡点精确到：

```
[112.312] mtk_wcn_soc_do_calibration: Calibration start
[112.314] init_script [0/1] start RF calibration data          <- 发送前
[112.315] init_script [0/1] start RF calibration data tx done  <- 发送成功！
[112.317] [HIF-SDIO][E]wmt_dev_rx_timeout(431):gRxCount != 0 (6), reset it!
          <- 之后内核完全静默（控制台死），31 秒后被看门狗复位
```

关键点：

- **命令 TX 是成功的**（iRet=0），卡在 RX 等待；
- `gRxCount != 0 (6)` 说明 `wmt_dev_rx_event_cb()` 在 `wmt_dev_rx_timeout()` 期间被调用了 **7 次**，
  而校准响应事件正好是 **6 字节**（`{0x02,0x14,0x02,0x00,0x00,0x01}`）——
  即**芯片确实回了数据，但 STP 层的投递/计数是坏的**（疑似每字节回调一次），
  随后 `mtk_wcn_stp_receive_data()` 再进入时死锁，控制台都不再输出。

对比：同一次开机里前面的 `query stp / set stp / wmt set chipid / query A-die /
get bt tssi / ant swap` 六条命令的 tx/rx **全部成功**，所以 STP 链路基本是通的，
只有这条 6 字节带 payload 的校准响应会把 RX 路径打崩。

### 下一步（按优先级）

1. 查 `btif_drv` 的 RX 路径：`wmt_dev_rx_event_cb` 是由
   `mtk_wcn_sys_event_set(WMT_TASK_INDX)` 调用的，确认它是否被**每个字节/每个分片**调用一次
   （正常情况下应该每个 STP 包一次）。若是，需要在 `stp_core`/`btif` 层按包投递。
2. 查 `mtk_wcn_stp_receive_data()` 的锁：死锁发生在第二次进入时，
   大概率是 RX 线程与调用者之间的互斥问题（移植版可能少了临界区保护或语义不同）。
3. 临时的绕过手段（仅用于验证后续流程）：让校准命令的 RX 不等待，
   直接认为成功，看能否走到 `func_on` → 固件下载 → `wlan0`；
   但这不能当作最终修复。


## 3.2 关键突破：校准已通过（2026-12-10 晚）

**根因是固件版本**：本机必须用 **1b** 补丁（`soc2_2_ram_*_1b_1_hdr.bin`），
用 1c 时芯片对 RF 校准命令**完全不响应**（`start RF calibration data` 发出去后 RX 永远空），
驱动侧超时 + 看门狗复位，看起来像死锁。1c 文件是之前实验时被挪进 `unused_1c/` 的，
现在已恢复成 1b 优先（`wmt_ctrl.c` 的表里 1b 在前，1c 作回退）。

切回 1b 后的实测链路：

```
[29.00] [Rom Patch]Name=soc2_2_ram_bt_1b_1_hdr.bin,EmiOffset=0x170000,Size=0xa9090
[29.02] [Rom Patch]Name=soc2_2_ram_wifi_1b_1_hdr.bin,EmiOffset=0x2a0000,Size=0x3b038
[29.03] [Rom Patch]Name=soc2_2_ram_mcu_1b_1_hdr.bin,EmiOffset=0x0,Size=0x2da3c
[29.24] mtk_wcn_soc_do_calibration: Calibration start
[30.37] mtk_wcn_soc_do_calibration: Calibration end        ← 1.1 秒，成功
[30.38] mtk_wcn_soc_do_calibration: Backup success          ← 8192 字节 WiFi 校准数据写 EMI
[30.58] [wlan] wlanDownloadFW: FW download Start
[30.59] [wlan] kalFirmwareOpen: Request FW image: WIFI_RAM_CODE_soc2_2__1.bin done
          ← 之后内核挂死/复位
```

### 新的阻塞点：WiFi RAM code 下载阶段

`wlanDownloadFW` 开始下载 `WIFI_RAM_CODE_soc2_2__1.bin`（已指向 1b）之后就挂了。
之前用 1b 时这里还会打出 `stp_trace32_dump: <EXCEPTION>, id=0x2 WIFI, irq=0x16`，
说明 **WiFi 固件跑起来后异常**。

已知可以达到的目标状态（历史记录）：`wlan0` 起来、`inet 192.168.22.130/24`、
`Connected to 5c:02:14:b3:8e:54`，说明硬件链路本身没问题。

### 接下来

1. 抓 `wlanDownloadFW` 阶段的完整日志（`dmesg -w` 串流 + 关看门狗），定位是下载超时还是固件异常；
2. 对照 `WIFI_RAM_CODE` 与 ROM patch 的版本匹配（`soc2_2_ram_wifi_1b_1_hdr` vs `WIFI_RAM_CODE_soc2_2_1b_1`）；
3. 检查 `wlanDownloadFW` 里 PDMA/TXD 的初始化与 mainline 的 DMA 约束（`vmalloc=400M`、swiotlb=noforce）。


### 3.3 WiFi RAM code 下载失败的具体现象（实测）

```
[207.156] wlanDownloadFW: FW download Start
[207.162] kalFirmwareOpen: Request FW image: WIFI_RAM_CODE_soc2_2__1.bin done
[207.163] N9: chip_info[14:E1] region_num[5] date[20260303132606]
[207.166] Release manifest: t-neptune-sp-soc2_2-2609-tc8sp-PAVIE_SOC2_2_E1_MT6631_ASIC_MINIROM
[207.169..207.180] asicFillInitCmdTxdInfo: TX CMD ID[0x01]/[0x00] SEQ 3..10, LEN 44/2080/1712/224...
[207.253] conn2ap_btif0_wakeup_out_b EIRQ handler
[207.255] wmt_dev_rx_timeout: gRxCount != 0 (-1), reset it!
[207.437] stp_tx_timeout_handler: call retry btm retry wq ...
[207.462] [stp.ctx] rxack/txack/txseq=3/3/5 (Resend from4->4)
[207.464] tx_seq=4 : a3 40 05 e8 01 03 01 00
[207.563] mtk_wcn_stp_coredump_start_ctrl: set f/w assert (1)
[207.571] stp_trace32_dump: <EXCEPTION>, id=0x2 WIFI, isr=0x0, irq=0x16,
          lr=0x7748C, ipc=0xF03128B8, eva=0xF03128B8, exp_t=51167
```

解读：

1. 固件下载是分片 TX 的（每片 2080 字节左右），前 7 片发出去了；
2. 然后 **STP TX 超时**（芯片没回 ACK，`tx_seq=4` 被重传）；
3. 紧接着芯片上报 **WiFi 子系统异常**（`irq=0x16`, `eva=0xF03128B8`）。

也就是说：**固件下载到一半，芯片侧的 WiFi MCU 就崩了**，不是驱动超时那么简单。

### 3.4 下一步排查方向（按可能性）

1. **DMA/地址映射**：`wlanDownloadFW` 用 TXD 把固件分片交给芯片，芯片要按地址去读。
   本机 cmdline 有 `swiotlb=noforce`，如果下载缓冲是 vmalloc/普通内存而芯片访问不到
   （或没有 IOMMU/EMI 映射），芯片读到的就是垃圾 → 崩溃。要确认 `wlanDownloadFW`
   用的是 `dma_alloc_coherent` 还是 vmalloc，以及传给芯片的地址是什么。
2. **固件/补丁配套**：`WIFI_RAM_CODE_soc2_2_1b_1.bin`（763836 B）与
   `soc2_2_ram_wifi_1b_1_hdr.bin`（241768 B）是否同一次 release
   （manifest 显示 `20260303131933` / `20260303132606`，需要核对）。
3. **NVRAM 全零**：芯片 firmware 解析 NVRAM 时若遇到非法内容也可能异常。
   本机 nvram/nvdata/connsys_wifi 分区都是空的，需要确认 Android 上这份 1024B
   NVRAM 到底从哪来（可能来自 `WMT.cfg` 的默认值合成）。
4. **EMI MPU**：WiFi 固件下载区如果被 MPU 保护挡住写，也会表现为异常。


## 3.5 关键结构发现：控制面走 BTIF，数据面走 WFDMA/AXI

这解释了"小命令全成功、2 KB 固件分片一崩"的现象：

- `pwr_on / chipid / calibration / ant swap` 这些 **WMT 控制命令走 BTIF**（每包几十字节），
  我们的移植版 `btif_drv` 处理得很好；
- 但 **WiFi 固件下载走的是 WFDMA（AXI）**：`wlanDownloadFW()` → `downloadPatch()` /
  `downloadFirmware(IMG_DL_IDX_N9_FW)` → `asicFillInitCmdTxdInfo()` 填 TXD 描述符，
  主机把固件分片（每片 ~2080 B）放到内存，芯片通过 WFDMA 直接读主机内存。

所以芯片侧异常（`irq=0x16`, `eva=0xF03128B8`）说明：**芯片按描述符去读主机内存时读到的不是有效固件**，
把垃圾当代码执行 → 异常。可能的原因：

| # | 可能原因 | 检查方法 |
| --- | --- | --- |
| 1 | WFDMA 的 DMA 地址没有按芯片视角转换（主机物理地址 ≠ 芯片可见地址） | 在 `asicFillInitCmdTxdInfo` / `halTxData` 打出传给芯片的地址，与 `dma_map_single` 的结果对比 |
| 2 | 固件分片地址/长度字段大小端或偏移错（移植时结构体对齐变化） | dump 前几个 TXD 的 `u2TxByteCount` / 目标地址字段 |
| 3 | WMT 驱动已经把 WiFi patch 下到 EMI 0x2a0000，wlan 驱动又用 WFDMA 下一遍，互相踩踏 | 临时让 `mtk_wcn_soc_rom_patch_dwn()` 只下 BT+MCU、跳过 WIFI，观察 wlan 驱动自己下 patch 是否成功 |
| 4 | 主机侧 TXD 缓冲没有对设备可见（`swiotlb=noforce`、cache 未刷） | 检查分配方式（`dma_alloc_coherent` vs `vmalloc`）与 `dma_sync_*` 调用 |

### 建议的下一步顺序

1. **先试第 3 条**（最省事）：让内核侧补丁下载跳过 WIFI 类型，把 WiFi patch 完全交给
   wlan 驱动；这是 Android 上的正常分工（WMT 只管 MCU/BT patch）。
2. 然后在 `asicFillInitCmdTxdInfo` 里打印前 3 个 TXD 的目标地址/长度，确认芯片视角地址。
3. 若地址确实不对，查 `hif_axi` 的地址转换（`HIF_MAP_ADDR` 之类）在 mainline 上的实现。


## 3.6 固件下载阶段的实验结果（2026-12-10 晚，三轮对照）

| 实验 | 结果 | 结论 |
| --- | --- | --- |
| 内核跳过 WiFi patch（只下 BT+MCU） | 芯片立刻报 `<EXCEPTION> ipc=0xF02A0000 eva=0xF02A0000` | **WiFi patch 必须由内核下载**；顺带证明芯片执行 patch 的地址 = EMI 基址 `0xF0000000` + offset `0x2a0000` |
| 不喂 NVRAM（全零） | 仍然在 `0xF03128B8` 崩 | NVRAM 全零不是直接原因 |
| RAM code 换 1c（patch 仍 1b） | 仍然崩，但崩在 `0xF0312D44` | 固件确实被下载并**开始执行**，是执行中崩溃，不是没加载 |

共同特征：

```
<EXCEPTION> id=0x2 WIFI, isr=0x0, irq=0x16, lr=0x7748C,
            ipc=0xF0312xxx, eva=0xF0312xxx, itype=0x1
```

`lr` 恒定 `0x7748C`，`ipc/eva` 落在 RAM code 被加载的区域里（约 0xF0270000 起 + 0xAxxxx），
且崩溃发生在**下载开始后约 16 KB**（8 个 2080 字节分片）时 —— 说明固件在下载过程中就开始执行了，
并在早期的某段公共代码里出错。

### 剩余最可能的三个方向

1. **WFDMA 环 / 主机内存地址映射**：固件早期就要用 TX/RX 环，如果环基地址给芯片的是它访问不到的
   主机物理地址（缺 IOMMU 映射或缺 AXI 窗口换算），芯片读到的描述符是垃圾 → 早期崩溃。
   要 dump `HIF PDMA` 环的基地址寄存器与 `dma_alloc_coherent` 返回的物理地址做对比。
2. **固件早期待访问的某个时钟/电源域没开**（例如 `consys_hw_vcn33_primary_rc_mode_enable` 因为
   `regmap is NULL`（本机 PMIC 是 MT6369 不是 MT6368）被整段跳过）。
3. **固件与芯片 ECO 匹配**：`chip_info[14:E1]`、manifest `SOC2_2_E1_MT6631_ASIC_MINIROM`，
   需要确认 1b/1c 哪套 RAM code 才是 E1 对应的正式版本。

### 下一步的具体动作（给后续会话）

1. 在 `wlanDownloadFW()`/`asicFillInitCmdTxdInfo()` 打印前 3 个 TXD 的目标地址与长度，
   确认芯片视角地址；对照 `HIF_MAP_ADDR`/`hif_axi` 的地址转换实现。
2. 打印 WFDMA 环基地址（chip register）+ 主机侧 `dma_addr_t`，确认两者一致。
3. 在 `mt6855_spmi_ldo_ctrl` / `consys_hw_vcn33_primary_rc_mode_enable` 处把 MT6369 的
   RC-mode 配置补上（当前直接跳过）。
4. 检查 `ErrCode`：`wlanDownloadFW` 之后驱动是否打印了具体失败码（`kalIndicateStatusAndComplete`）。


## 3.7 wlan_gen4m 编译修复进度（为改 DMA 同步做准备）

`scripts/build_wifi_modules.sh` 现已包含 `wlan_gen4m` 的构建参数，修掉的问题：

1. **缺 include**：补上
   `-I/work/wifi_port/compat_inc`、`wmt_chrdev_wifi`、`wmt_drv/common_main/include`、
   `wmt_drv/common_main/linux/include`、`wmt_drv/debug_utility`
   （来源：`wifi_port/wlan_gen4m_build6.log` 里历史成功构建的实际 CCFLAG）。
2. **栈保护冲突**：`cc1: error: incompatible options '-mstack-protector-guard=global'
   and '-mstack-protector-guard-offset=1272'` —— 内核 `CONFIG_STACKPROTECTOR_PER_TASK=y`
   用 sysreg 保护，模块侧又出现 global；用 `KCFLAGS=... -fno-stack-protector` 绕过（仅调试用）。
3. **当前剩余错误**：
   ```
   os/linux/gl_rst.c:1384: error: 'WMTRSTMSG_RESET_END' undeclared
   os/linux/gl_rst.c:1391: error: 'WMTRSTMSG_RESET_END_FAIL' undeclared
   ```
   这三个枚举在 `drivers/wmt_drv/common_main/include/wmt_exp.h:266` 里有
   （`WMTRSTMSG_RESET_START/END/END_FAIL`），但 `gl_rst.c` 没包含到该头文件
   （构建时带 `-DCFG_MTK_ANDROID_WMT=0`，WMT 集成被关掉，而 gl_rst 仍引用这些符号）。
   修法二选一：
   - 在 `gl_rst.c` 里显式 `#include "wmt_exp.h"`；
   - 或 KCFLAGS 加 `-DWMTRSTMSG_RESET_END=1 -DWMTRSTMSG_RESET_END_FAIL=2`。

编译通过后就能验证 **DMA 缓存同步** 这个假设（见 3.6 的三条方向里的第 1 条）。

> **后记（2026-12-10 晚）**：本节判断有误 —— 真正的问题不是 DMA 缓存同步，而是
> `wlan_gen4m` 的构建配置（应该 `MTK_ANDROID_WMT=y` + 修 `KCFLAGS` 引号 bug）和
> EMI 窗口的初始化时序。最终修复与验证见 §6，`wmt_port_compat.h` 那套 stub 已删除。

## 4. 下一步

1. 找 NVRAM：`/dev/disk/by-partlabel` 里找 `nvdata`/`nvcfg`/`protect1`，或解包 stock
   `nvdata.img`；也看 Android 的 `/data/vendor/wifi/` 类路径。
   （注：§6 证明全零 NVRAM 不影响 bring-up，只影响 MAC/功率/trim 精度。）
2. 放宽超时：临时把 `mtk_wcn_soc_do_calibration` 的超时加大 / 用 `dmesg` 观察它卡在哪个
   子步骤（校准内部有分步日志）。
3. 对照昨晚成功的完整日志（在会话记录里 `Calibration end` 附近）确认校准耗时。
4. ~~校准过了之后，`wlan_drv_gen4m_6855` 应该能注册出 `wlan0`，然后就能 `wpa_supplicant` 连网。~~
   已完成，见 §6。

## 5. 复现步骤（不用刷机、无自定义脚本）

架构见 §7：模块由 `modprobe` 依赖自动排序，驱动自己完成 CONNSYS 初始化/上电，
NVRAM（含真实 MAC）由驱动通过 `request_firmware` 读取，连网交给系统的
`wpa_supplicant` + `dhcpcd` 守护进程。

```sh
# 1) 宿主机：构建 5 个模块（产物在 /tmp/beryl-wifi-build/out/modules/）
bash scripts/build_wifi_modules.sh

# 2) 部署到设备（用设备自己的 uname -r 目录 + depmod，让 modprobe 能找到）
K=$(ssh root@172.16.42.1 uname -r)
scp /tmp/beryl-wifi-build/out/modules/{btif_drv,mtk_wifi_shim,wmt_drv,wmt_chrdev_wifi,wlan_drv_gen4m_6855}.ko \
    root@172.16.42.1:/lib/modules/$K/extra/
ssh root@172.16.42.1 "depmod -a $K"

# 3) 板级 NVRAM（真实 MAC + RF 校准）：从 stock nvram 分区提取一次
#    设备上（分区名以 blkid 为准，这里 mainline 是 sdc41，Android 上是 by-name/nvram）
ssh root@172.16.42.1 "dd if=/dev/sdc41 of=/tmp/nvram.bin bs=1M count=4"
scp root@172.16.42.1:/tmp/nvram.bin /tmp/
python3 scripts/extract_mtk_wifi_nvram.py /tmp/nvram.bin -o prebuilt/firmware
scp prebuilt/firmware/WIFI_NVRAM.bin root@172.16.42.1:/vendor/firmware/

# 4) 一次性配置文件（新 rootfs 里已带示例，见 §7.3）
#    /etc/modprobe.d/beryl-wifi.conf      -> options wlan_6855_axi nvram=WIFI_NVRAM.bin
#    /etc/modules-load.d/beryl-wifi.conf  -> wlan_drv_gen4m_6855
#    /etc/wpa_supplicant/wpa_supplicant.conf -> SSID/PSK
# 5) 重启即自动生效（或手工：modprobe wlan_drv_gen4m_6855）
```

**注意**：`wmt_drv` 目前**不支持 rmmod**（卸载会卡在 `Unloading`）。
要重新加载整套模块就先重启；或只 `rmmod wlan_6855_axi` 后按上面顺序重来。

## 6. 2026-12-10 晚（最终）：WiFi 已通，根因是 EMI 窗口的初始化时序

### 6.1 根因

`wlan_drv_gen4m_6855` 的 probe（`mtk_axi_probe`）里会 `emi_mem_init()`：
CONNAC 的 RAM code **不是**通过 WFDMA 下载的，而是 host 直接写 EMI 窗口
（`wlanDownloadEMISection()` → `emi_mem_write()`）。

EMI 窗口的 `pa/size` 是 `wmt_drv` 导出的 `gConEmiPhyBase/gConEmiSize`，它们**只有在
WMT 被初始化后才有效**（`wmt_loader` 对 `/dev/wmtdetect` 发 `COMBO_IOCTL_DO_MODULE_INIT`
→ `mtk_wcn_common_drv_init()` → `wmt_allocate_connsys_emi()`）。

旧流程（模块全装完再跑 loader）的结果：

```
[probe]  emi_mem_init: request_mem_region failed, pa(0x0) size(0x0)   ← gConEmiPhyBase 还是 0
[power]  ... Calibration end
[dl]     wlanDownloadFW: FW download Start
         region[0..2] 走 WFDMA 正常下载
         region[3..4] 走 emi_mem_write() → emi->initialized == FALSE → 返回 -EINVAL
                      → 但调用方忽略了返回值，两段 EMI 代码根本没写进去
[dl]     wlanConfigWifiFunc: FW_START → 芯片跳到未写入的 EMI 上执行
         <EXCEPTION> id=0x2 WIFI irq=0x16 ipc=0xF03128B8 eva=0xF03128B8
```

`0xF03128B8` = RAM code 的 EMI 目标区（`0xF02F0000`）+ `0x428B8`，正好落在
tailer 里 region[3] 的范围里 —— 说明芯片确实按预期的入口地址在跑，只是那块内存是空的。
之前 §3.6 猜测的 WFDMA/DMA 地址映射问题因此**不成立**。

固件版本也确认匹配（解析 `soc2_2_ram_wifi_1b_1_hdr.bin` 头）：

| 文件 | build date | 说明 |
| --- | --- | --- |
| `soc2_2_ram_wifi_1b_1_hdr.bin` | `20260303131933` | ROM patch，hw/sw=0x8a00 (E1)，EMI offset 0x2a0000 |
| `WIFI_RAM_CODE_soc2_2_1b_1.bin` | manifest `20260303131933` / date `20260303132606` | RAM code，同一 release |

顺带发现设备上 `/vendor/firmware/WIFI_RAM_CODE_soc2_2__1.bin` 是个指向 **0 字节**
`WIFI_RAM_CODE_soc2_2_1c_1.bin` 的符号链接（之前实验残留），必须指回 1b：

```sh
ln -sfn WIFI_RAM_CODE_soc2_2_1b_1.bin /vendor/firmware/WIFI_RAM_CODE_soc2_2__1.bin
ln -sfn WIFI_RAM_CODE_soc2_2_1b_1.bin /vendor/firmware/WIFI_RAM_CODE_soc2_2_1_1.bin
```

（驱动会先试 `<fw>_<flavor>_<eco>.bin` = `WIFI_RAM_CODE_soc2_2__1.bin`；flavor 为空时
这个名字就是首选，所以 symlink 内容必须是好的 1b 镜像。）

### 6.2 代码修复

| 文件 | 修复 |
| --- | --- |
| `drivers/wlan_gen4m/os/linux/hif/axi/axi.c` | `mtk_axi_probe()`：`emi_mem_init()` 失败时**让 probe 失败**并清理已申请资源（EMI 不可用时报错，而不是带着空 EMI 继续跑）；`axiCsrIoremap()` 失败时返回非 0 |
| `drivers/wlan_gen4m/os/linux/gl_emi.c` | `emi_mem_init()`：`gConEmiPhyBase/size` 还没就绪时打印明确提示并返回 `-ENODEV`；`emi_mem_write()` 在未初始化/越界时打印错误而不是静默丢数据 |
| `drivers/wlan_gen4m/chips/common/fw_dl.c` | `wlanDownloadEMISection()`：**检查 `emi_mem_write()` 返回值**，失败则让 FW 下载失败（原来无条件返回成功） |
| `drivers/wlan_gen4m/os/linux/*`（gl_kal/gl_init/gl_cfg80211/gl_p2p/gl_p2p_cfg80211/gl_bow/gl_nan） | netdev `dev_addr` 不再直接 `memcpy`/`COPY_MAC_ADDR`，改用 mainline 的 `dev_addr_set()`；否则 7.x 的 `dev_addr_check()` 会在 `ip link set up` 时打 `Incorrect netdev->dev_addr` WARNING |
| `scripts/build_wifi_modules.sh` | 修复 `KCFLAGS` 的引号 bug（之前 shell 把参数拆散，所有 `-I/-D` 实际没传给 make）；`wlan_gen4m` 改用**与 Android 一致**的 `MTK_ANDROID_WMT=y`（这样 Makefile 才会把 `compat_inc`/`wmt_*` 头文件加进 include path、`gl_rst.c` 才能拿到 `wmt_exp.h` 的类型）；用 `KBUILD_EXTRA_SYMBOLS` 引 `wmt_drv/wmt_chrdev_wifi/mtk_wifi_shim` 的 symvers；产物额外输出 `wlan_drv_gen4m_6855.ko`（strip 后 5.2 MB） |
| `rootfs/debian13/mainline-wifi-up.sh` | 正确的加载顺序（loader 在 wlan 之前，且**不重复**跑 loader）、去掉 `wmt_launcher`、不再用 `wpa_supplicant -B`（该环境下 daemonize 会失败）、等待 power-on 后 `wlan0` 出现再关联/DHCP。__该脚本已在 §7 中删除__，现在全部由内核自举 + 系统守护进程完成 |
| `rootfs/debian13/debian-init` | 重新启用 mainline 分支的开机自动拉起 |

> 关于 `MTK_ANDROID_WMT`：仓库里原先的 `wmt_port_compat.h`（为 `CFG_MTK_ANDROID_WMT=0`
> 手写的 WMT 枚举 stub）是走错方向了 —— 正确做法是像 vendor 一样
> `MTK_ANDROID_WMT=y`，直接用 `wmt_exp.h`。该 stub 已删除。

### 6.3 冷启动实测（2026-12-10 晚，断电/`busybox reboot -f` 后自动拉起）

```
[ 14.76] [wlan]emi_mem_init: type: 1, emi pa=0x7e000000 va=0x87000000 size=0x500000
[ 14.77] [wlan]mtk_axi_probe: done, ret: 0
[ 14.89] [Rom Patch]Name=soc2_2_ram_bt_1b_1_hdr.bin,  EmiOffset=0x170000, Size=0xa9090
[ 14.91] [Rom Patch]Name=soc2_2_ram_wifi_1b_1_hdr.bin,EmiOffset=0x2a0000, Size=0x3b038
[ 14.92] [Rom Patch]Name=soc2_2_ram_mcu_1b_1_hdr.bin, EmiOffset=0x0,      Size=0x2da3c
[ 15.06] CONSYS-HW-PWR-ON, finish(0)
[ 15.13] mtk_wcn_soc_do_calibration: Calibration start
[ 16.26] mtk_wcn_soc_do_calibration: Calibration end          ← 1.1 s
[ 16.47] wlanGetConnacTailerInfo: N9: chip_info[14:E1] region_num[5] date[20260303132606]
[ 16.54] wlanConfigWifiFunc: FW_START EVT success!!            ← RAM code + 启动成功
[ 16.70] wlanProbe: probe success, feature set: 0x84881418
[ 16.71] WMT turn on WIFI success!
         wlan0: CTRL-EVENT-CONNECTED - Connection to 5c:02:14:b3:8e:54 completed
         wlan0  192.168.22.120/24  default via 192.168.22.1
         ping 223.5.5.5 → 0% loss, ~33 ms
```

### 6.4 仍未做的事（不阻塞使用）

1. ~~NVRAM 真数据~~ 已完成，见 §7.2：从 stock `nvram` 分区提取板级 NVRAM，
   MAC 固定为 `48:7e:25:73:e1:d6`，5 GHz / Tx power / Xtal trim 用真实板级数据。
2. **`wmt_drv` 卸载会卡死**（`Unloading`）：reload 只能重启；电源/复位路径的 teardown
   还没做干净。只 `rmmod wlan_6855_axi` 是干净的。
3. **EDL/异常复位路径**：出现 FW coredump 时 `wmt_drv` 的
   `dump_peri_bus_log()` 会读未上电的 PERI 寄存器触发 SError（§3.3 的二次崩溃）。
   正常联网不需要它，但真出问题时会把内核一起带挂，值得加固。
4. **可选配置文件**：`wifi_sigma.cfg` / Moto 的 `.cfg` 缺失，
   dmesg 有 `Direct firmware load for ... failed(-2)`，不影响联网。

## 7. 系统化：无自定义脚本、无 Android 用户态（2026-12-10 深夜）

§6 修好了功能，但当时的 bring-up 仍依赖 `/usr/local/bin/mainline-wifi-up.sh`
（手动 insmod 顺序、写 `/dev/wmtWifi`、手动起 wpa_supplicant/dhcpcd）。
本节把它换成标准 Linux 机制，运行时**零自定义脚本、零 Android 二进制**。

### 7.1 内核侧自举（去掉 `wmt_loader`）

`wmt_loader` 的作用只是对 `/dev/wmtdetect` 发四个 ioctl
（`CONNSYS_SOC_HW_INIT` → `GET_SOC_CHIP_ID` → `SET_CHIP_ID` → `DO_MODULE_INIT`）。
现在由 `wmt_drv` 自己在 `module_init` 里完成
（`common_detect/wmt_detect.c: wmt_detect_kernel_init()`）：

```
wmt_plat_consys_hw_init()   // 注册 CONNSYS 平台驱动、等 probe、发布 gConEmiPhyBase/Size
wmt_plat_get_soc_chipid()   // 0x6855
mtk_wcn_wmt_set_chipid() + wmt_detect_set_chip_type()
mtk_wcn_common_drv_init()   // WMT_init -> wmt_lib_init（建 /dev/stpwmt、wmtd 线程）
```

`wmt_auto_init=0` 可关掉这个自举（回退到旧 loader 流程）；`/dev/wmtdetect`
仍然保留，所以老的 `wmt_loader` 也还能用。

### 7.2 驱动自动上电 + 板级 NVRAM（真实 MAC 持久化）

1. **自动上电**：Android 上由 `wlan_assistant` 写 `1` 到 `/dev/wmtWifi` 触发
   `mtk_wcn_wmt_func_on(WIFI)`。现在 wlan 驱动在注册完 WMT 回调后自己做这件事
   （`gl_init.c`,模块参数 `auto_power_on=1`),`modprobe` 完成时 `wlan0` 已经就绪。
   `auto_power_on=0` 恢复 vendor 行为。
2. **NVRAM / MAC**：驱动本来就有 Linux 路径
   `insmod ... nvram=<file>` → `glLoadNvram()` → `request_firmware()`
   （注释写明 "In Linux scenario, bring nvram by insmod"），只是以前没人给它文件。
   现在给它的是**本机 stock 数据**：

   - 本机 `nvram` 分区（mainline 里是 `/dev/sdc41`，64 MB）是 MTK 的 BinRegion：
     `AllMap` 目录项 + `AllFile` 数据区（起始 0x20000）。
   - `scripts/extract_mtk_wifi_nvram.py` 从里面解析出
     `APCFG/APRDEB/WIFI`（2050 B：4B 头 + 6B MAC + 2048B `WIFI_CFG_PARAM_STRUCT`
     校准 + `aa CC` trailer）和 `BT_Addr`（440 B），并校验 trailer 校验和
     （偶数字节加法/奇数字节异或）。
   - 实测：WiFi MAC `48:7e:25:73:e1:d6`、BT MAC `48:7e:25:73:e1:d7`，
     `NVRAM Version = [00000102,00000003], 5G = [1,1]` —— 5 GHz 也被使能了。
   - 文件安装为 `/vendor/firmware/WIFI_NVRAM.bin`，由
     `/etc/modprobe.d/beryl-wifi.conf` 里的 `options ... nvram=WIFI_NVRAM.bin`
     传给驱动。**MAC 从此每次开机固定，且来自本机出厂数据**。

### 7.3 模块与网络：全部交给系统配置

| 组件 | 机制 |
| --- | --- |
| 模块安装 | `/lib/modules/$(uname -r)/extra/*.ko` + `depmod -a`（`modprobe` 用符号依赖自动排出 `btif_drv → mtk_wifi_shim → wmt_drv → wmt_chrdev_wifi → wlan_drv_gen4m_6855` 的顺序） |
| 模块自动加载 | `/etc/modules-load.d/beryl-wifi.conf` 只写一行 `wlan_drv_gen4m_6855`；`/sbin/debian-init` 里有一个**通用**的 modules-load.d 读取循环（本 rootfs 没有 systemd，语义与 systemd-modules-load 一致） |
| NVRAM 参数 | `/etc/modprobe.d/beryl-wifi.conf` |
| WiFi 连接 | 标准 `wpa_supplicant` 守护进程 + `/etc/wpa_supplicant/wpa_supplicant.conf`（auto-connect 由 wpa_supplicant 自己完成） |
| DHCP / DNS | `dhcpcd` 守护进程（等 carrier、自动续租、写 `/etc/resolv.conf`） |

冷启动实测（2026-12-10 深夜，`busybox reboot -f` 后）：

```
[ 16.44] [wlan]glLoadNvram: Find nvram file: WIFI_NVRAM.bin ... size:2050
[ 16.61] [wlan]wlanOnPreNetRegister: MAC0 address: 48:7e:25:73:e1:d6
[ 16.70] [wlan]wlanProbe: probe success
[ 16.72] [wlan]initWlan: auto power on done
         wpa_supplicant: wpa_state=COMPLETED, ssid=OpenWrt_AX6S
         dhcpcd: wlan0 -> 192.168.22.157/24, default via 192.168.22.1
         ping 223.5.5.5 → 0% loss
```

没有任何 `insmod`/`wmt_loader`/`mainline-wifi-up.sh` 参与；`/usr/local/bin/mainline-wifi-up.sh`
已从 rootfs 删除。

### 7.5 dmesg 日志量（默认静音，可运行时打开）

wlan 驱动默认 `DBG_LOG_LEVEL_DEFAULT = 0x2f`（ERROR|WARN|STATE|EVENT|INFO），
其中 INFO 里包含每秒一次的 `kalPerMonUpdate`、每个动作帧的 `nicRxProcessActionFrame`、
`halDumpHifStats` 等大量噪声（单次开机 2654 行 `[wlan]`）。现在构建时通过
`CFG_DEFAULT_DBG_LEVEL=0x03`（ERROR|WARN）把它压下来：

```sh
# 构建时可覆盖（build_wifi_modules.sh 的 WLAN_DBG_LEVEL 环境变量）
WLAN_DBG_LEVEL=0x03 bash scripts/build_wifi_modules.sh    # 默认值
WLAN_DBG_LEVEL=0x2f bash scripts/build_wifi_modules.sh    # 想要全量调试日志
```

运行时可随时调整（不用重编译）：

```sh
cat /proc/net/wlan/dbgLevel          # 看每个模块当前 level
echo "0xFF:0x2f" > /proc/net/wlan/dbgLevel   # 全部模块 -> 全量日志（调试用）
echo "0xFF:0x03" > /proc/net/wlan/dbgLevel   # 恢复静音
```

实测（冷启动到 5 GHz 联网完成）：

| 指标 | 改前 | 改后 |
| --- | --- | --- |
| dmesg 总行数 | 3403 | **790** |
| `[wlan]` 行数 | 2654 | **49**（只剩 WARN/ERROR） |
| 空闲 20 s 新增行数 | ~40（每秒 kalPerMon 等） | **0** |

WMT/BTIF 的日志保持 INFO 不变（约 160 行，内容是 ROM patch / 校准 / 上电等
bring-up 关键信息），没有继续压。

### 7.4 关于 iwd / NetworkManager

试过 **iwd 3.8**（更现代的文件式配置 + 内置 DHCP），但它需要内核的
`CONFIG_CRYPTO_USER_API_HASH` / `CONFIG_CRYPTO_USER_API_SKCIPHER`（AF_ALG），
当前内核 config 未开（`/proc/crypto` 里有 `ccm(aes)`/`cmac(aes)`，但没有 user API 入口），
iwd 启动即报缺配置退出。**NetworkManager** 在这套 rootfs 上也不合适：
它依赖 udev 做设备枚举，而本镜像用 busybox mdev、没有 systemd/udev 守护进程。
所以选了 `wpa_supplicant + dhcpcd`（Debian 标准工具，零额外内核需求）。

> 如果以后重建内核，打开 `CONFIG_CRYPTO_USER_API_HASH`、`CONFIG_CRYPTO_USER_API_SKCIPHER`、
> `CONFIG_CRYPTO_ECB/CBC/CMAC/HMAC/AES/DES/SHA1/SHA256/SHA512`、`CONFIG_KEY_DH_OPERATIONS`
> 后，可以再评估用 iwd 或 NetworkManager 替代（届时连网配置会更集中）。

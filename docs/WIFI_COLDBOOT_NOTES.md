## 0. 关键发现（2026-12-10 更正）：根因是 `wmt_launcher` 崩溃，不是"冷启动状态丢失"

之前怀疑"冷启动丢了 Android 预热的状态"，**这个判断已被推翻**。真正的因果链是：

1. 内核 `consys_hw_pwr_on()` 走到 ROM patch 下载这一步时，需要向用户态要补丁信息：
   `wmt_ctrl_get_rom_patch_info()` → `wmt_ctrl_ul_cmd(pDev, "srh_rom_patch")`
   → 通过 `/dev/stpwmt` 把命令发给 **`/vendor/bin/wmt_launcher`**，等它回 `patchName` + `addRess`。
2. `wmt_launcher` 收到命令后**直接崩溃**：

```
FORTIFY: memcpy: prevented 128-byte write into 96-byte buffer
libc: FORTIFY: memcpy: prevented 128-byte write into 96-byte buffer
libc: Fatal signal 6 (SIGABRT), code -1 (SI_QUEUE) in tid 382 (wmt_launcher), pid 382
```

3. 没人回应 → `wmt_ctrl_ul_cmd fail(-2)`（6000 ms 超时）→
   `mtk_wcn_soc_rom_patch_dwn: failed to get patch (type: 0, ret: -1)` →
   MCU 拿不到补丁就解复位 → 跑裸 ROM 掉进异常向量 `PC=0x74` →
   `0x18002600` 永远不是 `0x1d1e` → `CONSYS-HW-PWR-ON, failed!(-7)` → 内核卡死 → AP 看门狗复位。

实测复现（模块全部现装、单实例、无并发）：

```
loader rc=255
launcher DEAD (SIGABRT)
[110.818] wmt_ctrl_get_rom_patch_info: wmt_ctrl_ul_cmd fail(-2)
[110.820] mtk_wcn_soc_rom_patch_dwn: failed to get patch (type: 0, ret: -1)
[111.135] CONSYS-HW-PWR-ON, failed!(-7)
```

`wmt_launcher` 单独启动（没有 /dev/stpwmt、不触发 pwr_on）是**能活着**的，
只有在响应内核命令时才崩 —— 所以是**内核↔launcher 的 ABI/缓冲区不匹配**。

## 0.1 两条可选修复路线

| 路线 | 做法 | 代价 | 风险 |
| --- | --- | --- | --- |
| **A（推荐）** | 内核侧自给自足：绕过 launcher，直接 `request_firmware()` 读 `/vendor/firmware/soc2_2_ram_{bt,wifi,mcu}_1b_1_hdr.bin`，从 `struct wmt_rom_patch` 头里取 `u4PatchAddr`，自己填 `pWmtRomPatchInfo[]`，然后走已有的补丁下载逻辑 | 驱动里约 60~100 行；模块热替换即可，不用刷机也不用重启 | 文件名硬编码，换固件要改 |
| B | 修 launcher 崩溃 | 只有二进制，需要逆向往 `memcpy(dst96, src, 128)` 的调用点 | 成本高、容易踩到别处 |

路线 A 的关键前提：`wmt_loader` 能把 `/dev/stpwmt` 建出来（已确认可以），
以及补丁 payload 本身就是内核侧读文件下载的（`WMT_CTRL_GET_PATCH` 走 request_firmware）。

---

# WiFi 冷启动失败诊断（MT6855 / MT6631 CONNAC 1.x）

> **状态（2026-12-10 晚）：已修复且已系统化，冷启动 WiFi 全自动连网。** 本文件是过程记录。
> 最终根因见 `docs/WIFI_L1_PROGRESS.md` §6：WiFi 驱动 probe 时 CONNSYS EMI 窗口
> 还没由 `wmt_drv` 发布（`gConEmiPhyBase == 0`），RAM code 的 EMI 段被静默丢弃，
> 芯片在空 EMI 上启动而异常。§7 进一步把它做成了标准系统形态：`wmt_drv` 在
> `module_init` 里自行完成 WMT/CONNSYS 初始化和 EMI 发布（不再需要
> `/vendor/bin/wmt_loader`），wlan 驱动自己上电，模块由 `modprobe` 依赖自动排序加载，
> NVRAM（真实 MAC）由 `request_firmware` 读取，连网交给 `wpa_supplicant` + `dhcpcd`。
> 下面 §0 的 `wmt_launcher` 结论仍然成立（内核侧已自给自足，不再需要 launcher）。

状态（历史）：**未修复**。当前 WiFi 在 `/lib/modules/7.4.0-rc6-mainline/` 里是 `.ko.off`，
且 `/sbin/debian-init` 里开机自动拉起 WiFi 的那行已加 `#DISABLED#` 注释。
这样机器能稳定跑（电池、USB 网络、SSH 都正常）。

## 1. 附：2026-12-09 那次成功的情形（当时的判断）

2026-12-09 深夜的会话里，`wlan0` 确实起来并连上了 `OpenWrt_AX6S`
（`Connected to 5c:02:14:b3:8e:54`、`192.168.22.139/24`、`ping 223.5.5.5` 通）。
当时的成功日志特征：

```
[13.910] consys_polling_goto_idle:0x18002600(0x1d1e)      ← MCU 进 idle loop
[13.910] consys_polling_goto_idle:0x1800216c(0x0)
[13.910] consys_polling_goto_idle:0x18007104(0x229fc)     ← MCU PC 正常
[13.931] CONSYS-HW-PWR-ON, finish(0)
[..]     [Rom Patch] soc2_2_ram_bt/wifi/mcu_1b_1_hdr.bin 全部写入 0x7e000000
```

而那次成功的环境前提是：**同一供电周期内机器先前跑过 Android 的 GKI 6.12 内核**
（为了抓对照日志，在 6.12 和 7.4 之间来回切过）。GKI 的 CONNSYS 驱动把
MCU、SPM 资源、PMIC 时钟都置好过，切回 mainline 后这些状态还在。

## 2. 冷启动（真正断电再上电）之后的失败链

`dmesg` 实测（`goto_idle_fail` 现场）：

```
[WMT-CONSYS-HW][I]mtk_wcn_consys_hw_pwr_on:CONSYS-HW-PWR-ON, start
[WMT-CONSYS-HW][I]consys_reset_emi_coredump:Reset EMI(0xF0088000 ~ 0xF014FFFF)
[WMT-CONSYS-HW][I]mt6855_spmi_mt6685_conck_ctrl:[SPMI] MT6685 BBCK2=0x31 RFCK1B=0x01 ...
[WMT-CONSYS-HW][I]mt6855_spmi_ldo_ctrl: VRFIO18/VCN33_1/VCN33_2: 0x00 -> 0x01
[WMT-CONSYS-HW][I]consys_hw_vcn33_primary_rc_mode_enable:failed due to regmap is NULL.   ← 跳过
[HIF-SDIO][E]DISABLE_PSM_MONITOR(257):--->lock psm_lock failed, ret=-4
[HIF-SDIO][E]mtk_wcn_wmt_func_ctrl(167):wake up failed,OPID(3) type(9) abort
[HIF-SDIO][W]wmt_ctrl_get_rom_patch_info:wmt_ctrl_ul_cmd fail(-2)
[WMT-IC][E]mtk_wcn_soc_rom_patch_dwn(3548):failed to get patch (type: 0, ret: -1)
[WMT-CONSYS-HW][I]consys_polling_goto_idle:0x18002600(0x0)      ← 应为 0x1d1e
[WMT-CONSYS-HW][I]consys_polling_goto_idle:0x18007104(0x74)     ← MCU PC 落在异常向量
can not go into idle loop!
[WMT-CONSYS-HW][E]mtk_wcn_consys_hw_pwr_on(959):CONSYS-HW-PWR-ON, failed!(-7)
```

之后内核卡死，AP 看门狗复位（重启后 `bootinfo.poffreason=AP_WDT`），
所以现场表现为"日志滚一会儿就断网"。

关键状态量：

| 寄存器 | 失败值 | 期望值 | 含义 |
| --- | --- | --- | --- |
| `0x18002600` | `0x0` | `0x1d1e` | MCU 没进 boot ROM 的 idle loop |
| `0x18007104` | `0x74` | 正常 PC（如 `0x229fc`） | MCU 跑裸 ROM 掉进异常向量 |
| SPM `ackc1` | `0x0` | 非 0 | CONNSYS 申请的 SPM 资源没人回 ACK |
| SPM `pcm0` | `0x4` | — | 主线上没有 `mtk-lpm` SPM 协处理器固件 |

## 3. 缺的三块冷启动初始化

1. **SPM 资源 ACK**：CONNSYS 通过 SPM 申请内存/时钟（`req1/req2`），
   主线没有 MTK 的 `mtk-lpm` 固件来回应，`ackc1` 恒为 0，MCU 就卡在等。
   需要像 vendor 那样直接往 SPM 的 ACK 寄存器写入（而不是等固件）。
2. **`consys_hw_vcn33_primary_rc_mode_enable()` 被跳过**：
   `drivers/wmt_drv/common_main/platform/mt6835.c:1149` 里它找
   `g_regmap_mt6368` / `g_regmap_mt6377`，而 beryl 用的是 **MT6369**，
   两个 regmap 都是 NULL，于是直接 `failed due to regmap is NULL` 返回。
   需要改成用现成的直接 SPMI 写通道（`mt6855_spmi_ldo_ctrl` 那套已经能用）。
3. **MT6685 的 CONNSYS 26MHz 时钟缓冲 / CCIF4 解门控**：
   冷启动后这些寄存器全为默认值，需要确认 `XO_CONCK1/2`、`RFCK*`、
   `infracfg_ao` 的 CCIF4 门控是否真的按 vendor 顺序打开。

另外 `DISABLE_PSM_MONITOR` 拿 `psm_lock` 返回 `-EINTR`，是这条失败链的**首因**
（唤醒流程在拿到锁前就被中断，后面的 ROM patch 下载因此全部失败），
修好上面三块之后这一条大概率会自愈，但也值得单独确认是不是有重复加锁。

## 4. 建议的修复顺序（每次只需一次冷启动验证）

1. SPM ACK 强制写入（最可能直接让 MCU 进 `0x1d1e`）
2. `vcn33_primary_rc_mode_enable` 改成直接 SPMI 写（MT6369 寄存器）
3. 复核 MT6685 时钟缓冲 + CCIF4 门控的使能顺序
4. 最后再打开 `#DISABLED#` 那行，恢复开机自启

验证脚本可以复用仓库里的思路：串流 `dmesg -w` 到电脑，再手动 `insmod`
五个模块 + `wmt_loader`/`wmt_launcher`，看 `0x18002600` 是否变成 `0x1d1e`。

## 5. 重要教训

**任何会让 CONSYS 上电失败的改动都不要在开机脚本里自动执行** ——
失败会导致内核卡死、看门狗复位，机器连 SSH 都进不去，
只能靠抢开机窗口或手动断电恢复（见 `/tmp/beryl-batt/race-disable-wifi.sh` 的思路：
开机几秒内 `pkill` 掉拉起脚本 + `rmmod` + 把 `.ko` 改名）。

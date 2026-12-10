# wmt_launcher / wmt_loader 逆向与去 Android 化方案（MT6855 beryl / MT6631 CONNAC 1.x）

> 目标：把 CONNSYS 上电路径里对 `/vendor/bin/wmt_launcher`、`/vendor/bin/wmt_loader`（Bionic 用户态）的依赖去掉，
> 改成纯 mainline 内核实现或极简静态工具。
>
> 全部结论都带证据来源（内核源码行号 / 二进制文件偏移 / 反汇编片段 / 字符串）。
> 复现命令见附录 A。
>
> **后记（2026-12-10）：本文件描述的两条路线都已落地。** ROM patch 信息由内核直接解析
> （`wmt_ctrl_rom_patch_info_local()`），WMT/EMI 初始化改为 `wmt_drv` 的 module_init 自举
> （`wmt_detect_kernel_init()`，即 §2.2/§3 的"内核内联"方案），`wmt_loader`/`wmt_launcher`
> 在运行时均已不需要。最终形态与冷启动验证见 `docs/WIFI_L1_PROGRESS.md` §6–§7。

---

## 0. 结论（先看这里）

### 0.1 现场诊断需要两处更正

**更正 1：`wmt_launcher` 的崩溃点不在 `srh_rom_patch` 的处理代码里，也不在内核↔launcher 的 patch 缓冲区 ABI 上。**

崩溃发生在 `main()` 的启动初始化阶段，比命令循环早：

```
0x64d0  ioctl(fd, 0x8008a02b /* WMT_IOCTL_GET_FIRMWARE_VERSION */, buf128)
0x64e8  strlen(buf)  > 13
0x6524  launcher_set_prop("vendor.connsys.bt_fw_ver", buf)   ← 传 value 给 96 字节缓冲
        └─ 0x752c  mov w3, #0x60        (dstlen = 96)
           0x7530  bl __memcpy_chk      (len = strlen+1 = 128)  ← FORTIFY abort
```

内核侧 `WMT_IOCTL_GET_FIRMWARE_VERSION` 会从 EMI 里拷 **128 字节**并强制 `version[127]='\0'`
（`wmt_dev.c:1455-1466` + `wmt_lib.c:3549-3583`），而 `wmt_launcher` 用 `launcher_set_prop()`
（`0x7490`，内部 `struct { char *key; char value[96]; }`，`__memcpy_chk(dst+0x10, val, strlen(val)+1, 96)`）。
只要 EMI 里那段"fw version 字符串"的前 127 字节没有 NUL（冷启动 EMI 是垃圾），
`strlen = 127 → memcpy 128`，就精确得到现场那条 **"prevented 128-byte write into 96-byte buffer"**。
数字 128 只可能来自"被内核强制 NUL 截断的 127 字符满宽字符串"，是强证据。

这同时解释了"2026-12-09 那次为什么成功"：那时同一供电周期内先跑过 Android GKI，MCU 已经把
**短的**版本串写进 EMI（`EMI+0x3f400`），`strlen ≤ 13` 时 launcher 走的是错误分支
（`0x64ec: cmp x0,#0xd; b.hi`），**根本不会调用** `launcher_set_prop`，所以不崩。

**更正 2：`srh_rom_patch` 的协议本身极简，而且它要求的不是"缓冲区协商"，只是"3 条描述符 + ok"。**

内核真正需要的只有 5 个 `struct wmt_rom_patch_info` 槽位里的 3 个（BT / WIFI / WMT=MCU），
每个 = `{u32 type, u8 addRess[4], u8 patchName[256]}`（264 字节），内容全部可以直接从
`/vendor/firmware/soc2_2_ram_{bt,wifi,mcu}_1b_1_hdr.bin` 的 48 字节头里算出来。
patch **内容**、分片、EMI 写入、CRC、buildtime 都是内核自己做，用户态只提供"文件名 + EMI 偏移 + type"。

### 0.2 三条可执行结论

| # | 结论 | 依据 |
|---|---|---|
| 1 | **`wmt_loader` 完全不需要**（SoC 形态；它的 COMBO/SDIO 分支在 `!MTK_WCN_COMBO_CHIP_SUPPORT` 下是 no-op，属性/chown 纯 Android） | §2.2；实测 `loader rc=255` 时内核照样走到 rom patch 阶段 |
| 2 | **`wmt_launcher` 只有一个功能是必需的**：回答 `srh_rom_patch`（+ 一次 `SET_ROM_PATCH_INFO`×3 + `write("ok")`）。其余（属性上报、fwlog、thermal、cfgdump、stp mode、patch version 上报、信号处理）全可砍 | §2.1、§3、§4 |
| 3 | **方案 A 已经有人在写，但地址字节序算错了一个字节** —— 会把 patch 写到 `EMI+0x17F0` 而不是 `EMI+0x170000` | §3.1，`wmt_ctrl.c:700` 的 `swab32(...) & 0x00FFFFFF` |

> ⚠️ 第 3 点非常重要：现在的 WIP 代码 `addr = swab32(hdr.u4PatchAddr) & 0x00FFFFFF` 对
> `soc2_2_ram_bt_1b_1_hdr.bin` 得到 `0x0017F0`，正确值是 `0x170000`。这会静默地把 BT patch
> 写到 EMI 开头附近（可能覆盖 MCU patch 或其它表），失败现象比现在更隐蔽。修法见 §3.2。

### 0.3 但"launcher 不崩"≠"冷启动成功"

`WIFI_COLDBOOT_NOTES.md` 第 3 节列的另三块（SPM ACK 强制写入、`vcn33_primary_rc_mode_enable`
走 MT6369、MT6685 时钟缓冲/CCIF4 门控）依然独立存在。本报告只负责"去掉用户态依赖"这一层。
顺序建议：**先做本报告（让 ROM patch 能下进去）→ 再修 SPM/时钟**，否则 `0x18002600` 永远等不到 `0x1d1e`。

---

## 1. `srh_rom_patch` 协议逐字节剖析

### 1.1 通道：`/dev/stpwmt`（字符串命令 + ioctl 数据 + 字符串应答）

`/dev/stpwmt` 由 `wmt_drv` 的 `wmt_dev_init()` 在 insmod 时创建（动态 class）：

```c
/* drivers/wmt_drv/common_main/linux/wmt_dev.c:1666-1673 */
wmt_class = class_create("stpwmt");
wmt_dev   = device_create(wmt_class, NULL, devID, NULL, "stpwmt");
```

所以**只要 `insmod wmt_drv`，`/dev/stpwmt` 就存在**（devtmpfs 自动建节点），不需要 loader。

四个方向：

#### (a) 内核 → 用户态：命令字符串（`read()`，配合 `poll()`）

```c
/* wmt_ctrl.c:450-492  wmt_ctrl_ul_cmd() */
if (osal_test_and_set_bit(WMT_STAT_CMD, &pWmtDev->state)) return -1;   /* 单命令锁 */
osal_signal_init(pCmdSignal); pCmdSignal->timeoutValue = 6000;         /* ← 6 秒超时就是这里 */
osal_strncpy(pWmtDev->cCmd, pCmdStr, NAME_MAX);                        /* NAME_MAX = 256 */
osal_trigger_event(&pWmtDev->cmdReq);                                  /* 唤醒 poll() */
waitRet = osal_wait_for_signal_timeout(pCmdSignal, NULL);
if (waitRet == 0) return -2;                                           /* ← 现场 fail(-2) */
return pWmtDev->cmdResult;
```

```c
/* wmt_dev.c:806-838  WMT_read() */
pCmd = wmt_lib_get_cmd();          /* test_and_clear_bit(WMT_STAT_CMD) && return gDevWmt.cCmd */
cmdLen = strlen(pCmd); if (cmdLen > count) cmdLen = count;
copy_to_user(buf, pCmd, cmdLen);
```

```c
/* wmt_dev.c:840-860  WMT_poll() */
poll_wait(filp, &pEvent->waitQueue, wait);
if (wmt_lib_get_cmd_status() == TRUE) mask |= POLLIN | POLLRDNORM;
```

要点：
* 命令是**纯 ASCII 字符串，无长度头、无 NUL 保证**（`read()` 返回长度）。用户态按 `strncmp` 前缀匹配即可。
* 一次只有一条命令在飞（`WMT_STAT_CMD` 位）；`read()` 取走字符串时清位。
* 超时 6000 ms（`pCmdSignal->timeoutValue`），超时返回 `-2`。

#### (b) 内核 → 用户态：命令参数（`ioctl`，就在 `read()` 拿到命令之后由用户态主动调用）

本次用到的两个：

| ioctl | 值（`_IOW/_IOR(0xa0, nr, ...)`） | 内核处理 | 作用 |
|---|---|---|---|
| `WMT_IOCTL_GET_CHIP_INFO` | `0x8004a00c`（`_IOR(0xa0,12,int)`） | `wmt_dev.c:1122-1132` | `arg=0`→chipid（`0x6855`）；`arg=2`→FWVER；`arg=1`→HWVER；`arg=3`→IPVER |
| `WMT_IOCTL_SET_ROM_PATCH_INFO` | `0x4008a01f`（`_IOW(0xa0,31,char*)`） | `wmt_dev.c:1362-1390` | 拷入 264 字节 `struct wmt_rom_patch_info` |

```c
/* wmt_dev.c:100 */
#define WMT_IOC_MAGIC 0xa0
/* wmt_dev.c:120 */
#define WMT_IOCTL_SET_ROM_PATCH_INFO  _IOW(WMT_IOC_MAGIC, 31, char*)   /* → 0x4008a01f */
```

```c
/* wmt_dev.c:1362-1390 */
case WMT_IOCTL_SET_ROM_PATCH_INFO: {
    struct wmt_rom_patch_info wmtRomPatchInfo;
    if (copy_from_user(&wmtRomPatchInfo, (PVOID)arg, sizeof(struct wmt_rom_patch_info))) ...
    if (wmtRomPatchInfo.type >= WMTDRV_TYPE_ANT) { ... iRet = -EFAULT; break; }   /* type ∈ [0,4] */
    wmt_lib_set_rom_patch_info(&wmtRomPatchInfo, wmtRomPatchInfo.type);
}
```

#### (c) 用户态 → 内核：应答字符串（`write()`）

```c
/* wmt_dev.c:781-805  WMT_write() */
copySize = (count < NAME_MAX) ? count : NAME_MAX;
copy_from_user(wrBuf, buf, copySize); wrBuf[NAME_MAX] = '\0';
if (!strncasecmp(wrBuf, "ok", NAME_MAX)) wmt_lib_trigger_cmd_signal(0);    /* cmdResult = 0 */
else                                     wmt_lib_trigger_cmd_signal(-1);   /* cmdResult = -1 */
```

要点：**只有 `"ok"` 前缀才算成功**（`ok\0...` 均可），其它任何字符串都返回 `-1`。
所以"回 `ok`"是全部的成功语义；launcher 里那条 `"resp_%d"` 只用于调试（返回非 0/1 时）。

#### (d) 数据结构：`struct wmt_rom_patch_info`（本次唯一的二进制 ABI）

```c
/* drivers/wmt_drv/common_main/core/include/wmt_lib.h:175-179 */
struct wmt_rom_patch_info {
    UINT32 type;              /* offset 0   : 0=BT 1=FM 2=GPS 3=WIFI 4=WMT(MCU) */
    UINT8  addRess[4];        /* offset 4   : 24-bit EMI offset，[0..2] 有效 */
    UINT8  patchName[256];    /* offset 8   : request_firmware() 的**相对**文件名 */
};                            /* sizeof = 264，无 packing，无 padding */
```

`type` 枚举（`wmt_exp.h:107-121`）：`WMTDRV_TYPE_BT=0, FM=1, GPS=2, WIFI=3, WMT=4, ANT=5`。
数组大小 `pWmtRomPatchInfo[WMTDRV_TYPE_ANT]` = 5（`wmt_lib.h:287`）。

写入端行为（`wmt_lib.c:2574-2592`）：**每个 type 只允许设置一次**（已存在则直接 return），
`kcalloc` 一块 264 字节并 `memcpy`。

### 1.2 调用者：`mtk_wcn_soc_rom_patch_dwn()`（内核侧完整上下文）

```c
/* wmt_ic_soc.c:3514... */
UINT8 addressByte[4];
for (type = WMTDRV_TYPE_BT; type < WMTDRV_TYPE_ANT; type++) {     /* 0..4，5 次！ */
    ctrlData.ctrlId          = WMT_CTRL_GET_ROM_PATCH_INFO;
    ctrlData.au4CtrlData[0]  = type;
    ctrlData.au4CtrlData[1]  = (SIZE_T)&gFullPatchName;           /* 256 字节 */
    ctrlData.au4CtrlData[2]  = (SIZE_T)&addressByte;              /* 4 字节 */
    ctrlData.au4CtrlData[3]  = ip_ver;
    ctrlData.au4CtrlData[4]  = fw_ver;
    iRet = wmt_ctrl(&ctrlData);
    if (iRet > 0) { WMT_INFO_FUNC("There is no need to download (%d) type patch!\n", type); continue; }
    else if (iRet < 0) goto done;

    /* <2.2> 读 patch 内容（内核自己 request_firmware，与用户态无关） */
    ctrlData.ctrlId = WMT_CTRL_GET_PATCH;
    ctrlData.au4CtrlData[0] = (SIZE_T)NULL;
    ctrlData.au4CtrlData[1] = (SIZE_T)&gFullPatchName;
    ...
    patchHdr = (struct wmt_rom_patch *)pPatchBuf;
    patchSize -= sizeof(struct wmt_rom_patch);      /* 剥掉 48 字节头 */
    pPatchBuf += sizeof(struct wmt_rom_patch);

    patchEmiOffset = (addressByte[2] << 16) | (addressByte[1] << 8) | addressByte[0];  /* wmt_ic_soc.c:3598 */
    if (patchEmiOffset + patchSize < emiInfo->emi_size) {
        patchAddr = ioremap(emiInfo->emi_ap_phy_addr + patchEmiOffset, patchSize);
        osal_memcpy_toio(patchAddr, pPatchBuf, patchSize);
        /* 另外把 ucDateTime[16] 写到 buildtime offset 调试用 */
    }
    ...
}
```

关键点：
1. **循环 5 次**（type 0..4）。没有对应文件的 type（本平台 FM=1、GPS=2）必须返回 `1`
   （`get_rom_patch_info` 里 `pPatchinfo == NULL → ret = 1`）→ 内核打印 "no need to download" 并 `continue`。
2. `addressByte[3]` **内核从不使用**，`addressByte[0]` 只在上面那个表达式里参与。
3. patch 内容走 `WMT_CTRL_GET_PATCH` → `wmt_dev_patch_get()` → `request_firmware()`：

```c
/* wmt_dev.c:439-467 */
iRet = request_firmware((const struct firmware **)&fw, pPatchName, NULL);
```

```c
/* wmt_ctrl.c:913-957  wmt_ctrl_get_patch() */
pFullPatchName = pWmtCtrlData->au4CtrlData[1];       /* launcher 给的 patchName */
if (pFullPatchName && wmt_dev_patch_get(pFullPatchName, &pPatch) == 0) { ... }
pDefPatchName = pWmtCtrlData->au4CtrlData[0];        /* rom_patch_dwn 传的是 NULL，跳过 */
```

**"patchName 必须是 basename"** 这一点经常被误解，必须记牢：
`request_firmware()` 的路径拼接是 `fw_path[i] + "/" + fw_name`（`drivers/base/firmware_loader/main.c:522-528`），
而这台机器的 cmdline 里有 `firmware_class.path=/vendor/firmware`（见附录 B 的 `/proc/cmdline`）。
所以 `patchName = "soc2_2_ram_wifi_1b_1_hdr.bin"` → 解析成 `/vendor/firmware/soc2_2_ram_wifi_1b_1_hdr.bin` ✔；
如果传绝对路径 `/vendor/firmware/xxx.bin`，会拼成 `/vendor/firmware//vendor/firmware/xxx.bin` ✘。

launcher 正是这么做的：完整路径只用于 `open()/fopen()/日志`，传给内核的是 `d_name`：
```
0x4c50-0x4c64  __strncpy_chk2(sp+0x140, patch_path, ...)   ; 完整路径
0x4c6c         __strncat_chk(sp+0x140, "/", 1)             ; '/' @ .rodata 0x19cd
0x4c94-0x4ca0  __strncat_chk(sp+0x140, d_name, strlen)     ; 完整路径 = path + "/" + name
0x4f80-0x4f98  snprintf(sp+0x40, 0x100, 0x100, "%s", d_name) ; ← 交给内核的只有 d_name！
0x5180-0x5188  launcher_set_rom_patch_info(fd, sp+0x38, sp+0x40)
```

### 1.3 `struct wmt_rom_patch` 头格式（48 字节，含实测值）

```c
/* drivers/wmt_drv/common_main/core/include/wmt_core.h:441-449 */
struct wmt_rom_patch {
    UINT8  ucDateTime[16];   /* 0x00  例如 "20260303132401" */
    UINT8  ucPLat[4];        /* 0x10  "ALPS" */
    UINT16 u2HwVer;          /* 0x14  实测 0x008a */
    UINT16 u2SwVer;          /* 0x16  实测 0x008a */
    UINT32 u4PatchAddr;      /* 0x18  ← EMI 偏移来源 */
    UINT32 u4PatchType;      /* 0x1c  ← patch type 来源 */
    UINT32 u4CRC[4];         /* 0x20 */
};                           /* sizeof = 48 = 0x30 */
```

实测（本机库存镜像 `unpacked/vendor_wifi/firmware/`，与手机 `/vendor/firmware/` 同名同大小，sha256 见附录 A）：

```
=== soc2_2_ram_bt_1b_1_hdr.bin  size=692416
00000000: 3230 3236 3033 3033 3133 3234 3031 0000   20260303132401..
00000010: 414c 5053 8a00 8a00 1100 17f0 0000 0000   ALPS............
00000020: 0000 0000 0000 0000 0000 0000 0000 3322   ..............3"

=== soc2_2_ram_wifi_1b_1_hdr.bin  size=241768
00000010: 414c 5053 8a00 8a00 1100 2af0 0000 0003   ALPS......*.....
00000020: 0000 0000 ...

=== soc2_2_ram_mcu_1b_1_hdr.bin  size=186988
00000010: 414c 5053 8a00 8a00 1100 00f0 0000 0004   ALPS............
00000020: 0000 0000 ...
```

`u4PatchAddr` / `u4PatchType` 是**小端**存放（与 `UINT32` 直接 `memcpy` 进结构体一致）：

| 文件 | 文件 `[0x18..0x1b]` | `u4PatchAddr`（LE） | 文件 `[0x1c..0x1f]` | `u4PatchType`（LE） | 推导 EMI offset | 宏定义对照 |
|---|---|---|---|---|---|---|
| `..._ram_bt_1b_1_hdr.bin` | `11 00 17 F0` | `0xF0170011` | `00 00 00 00` | `0x00000000` | **`0x170000`** | `CONSYS_EMI_BT_ENTRY_ADDRESS  0xF0170000`（`mt6835.h:83`）|
| `..._ram_wifi_1b_1_hdr.bin` | `11 00 2A F0` | `0xF02A0011` | `00 00 00 03` | `0x03000000` | **`0x2A0000`** | `CONSYS_EMI_WIFI_ENTRY_ADDRESS 0xF02A0000`（`mt6835.h:84`）|
| `..._ram_mcu_1b_1_hdr.bin` | `11 00 00 F0` | `0xF0000011` | `00 00 00 04` | `0x04000000` | **`0x000000`** | （MCU patch 放 EMI 起始）|

由此得到**两个必须是这个样子的公式**：

```c
/* 从 struct wmt_rom_patch 直接算（u4PatchAddr 按小端读进 UINT32） */
emi_offset = hdr.u4PatchAddr  & 0x00FFFF00;   /* 清掉低字节 tag(0x11) 和高字节 0xF0      */
type       = hdr.u4PatchType  >> 24;          /* 0x03→WIFI, 0x04→WMT, 0x00→BT           */

/* 等价地，按 launcher 的字节搬运方式： */
addRess[0] = 0;                                /* launcher 强制清零（0x77ec strb wzr,[sp,#4]）*/
addRess[1] = ((UINT8 *)&hdr.u4PatchAddr)[1];   /* 0x00 */
addRess[2] = ((UINT8 *)&hdr.u4PatchAddr)[2];   /* 0x17 / 0x2A / 0x00 */
addRess[3] = ((UINT8 *)&hdr.u4PatchAddr)[3];   /* 0xF0（内核不用） */
```

`0xF0xxxx11` 里：`0xF0` 是 CONNSYS 侧 EMI 固定基址 `0xF0000000` 的最高字节，`0x11` 是 patch 标记；
`0x1100_0000` 以上的位内核根本不看（它只关心"相对 AP EMI 基址的偏移"）。
AP 侧 EMI 基址实测 `0x7E000000`（dmesg: `reserved mem: 0x7e000000..0x7e4fffff (5120 KiB) mblock-40-consys_emi_reserved`），
所以 wifi patch 落在 **`0x7E2A0000`**、bt 落在 `0x7E170000`、mcu 落在 `0x7E000000`，
与 `WIFI_COLDBOOT_NOTES.md` 里那次成功日志的 "写入 0x7e000000" 完全对上。
`gConEmiSize = 0x500000`（stock DTS `emi-size = <0x500000>`），三个 patch 都放得下
（`0x2A0000+0x3B068 = 0x2DB068 < 0x500000`）。

### 1.4 launcher 如何应答 `srh_rom_patch`（逐条，含偏移）

`.gnu_debugdata`（xz 压缩的 mini symtab，见附录 A）给出了完整符号表，这是全部分析的基础：

```
0x40e0  cmd_hdr_sch_patch          (2208 B)  ← 处理 "srh_patch"
0x4980  cmd_hdr_sch_rom_patch      (3056 B)  ← 处理 "srh_rom_patch"
0x5570  main                       (6296 B)
0x6ec0  launcher_get_patch_pattern
0x7300  launcher_set_patch_info
0x7490  launcher_set_prop          ← FORTIFY 崩溃点所在
0x76a0  launcher_set_prop_thread
0x7730  launcher_set_rom_patch_info
0x7960  launcher_pwr_on_thread
0x7a80  launcher_set_fwdbg_thread
```

命令分派是**表驱动**的，表在 `.data`（`0xc238`/`0xc248`），`.rela.dyn` 直接给出字符串和函数指针
（`readelf -r wmt_launcher` 第 28-31 条）：

```
00000000c238  R_AARCH64_RELATIV  1895        ; "srh_patch"
00000000c240  R_AARCH64_RELATIV  40e0        ; cmd_hdr_sch_patch
00000000c248  R_AARCH64_RELATIV  29b6        ; "srh_rom_patch"
00000000c250  R_AARCH64_RELATIV  4980        ; cmd_hdr_sch_rom_patch
```

分派循环（`main`，`0x69f0` 起）：

```
0x6a2c  read(fd, buf, 0xff)                     ; ← 拿命令字符串
0x6a68/0x6a70..0x6a8c  strncmp(buf, "srh_patch", min(len,strlen))
0x6aa0/0x6aac          blr [0xc240]             ; → cmd_hdr_sch_patch
0x6ab8..0x6ad8         strncmp(buf, "srh_rom_patch", ...)
0x6ae4/0x6af0          blr [0xc250]             ; → cmd_hdr_sch_rom_patch
0x6af8..0x6b18         snprintf(g_resp, 256, "ok")        ; 返回 0 时
                       snprintf(g_resp, 256, "cmd not found")   ; 返回 1 时
                       snprintf(g_resp, 256, "resp_%d", ret)    ; 其它
0x6b90  __write_chk(fd, g_resp, strlen(g_resp), 256)  ; ← 回给内核
```

`cmd_hdr_sch_rom_patch(void *ctx)`（`ctx` 是 `main` 里的全局 `0xc3c4`，`ctx+0xc` 是 256 字节 patch 目录字符串）：

| 偏移 | 动作 | 证据 |
|---|---|---|
| `0x49bc` | `w0 = g_fd`（全局 `0xc260`）；`< 0` 直接返回 `-1` | `wmt_dev.c` 无对应，纯 launcher 侧 |
| `0x4a20` | `ioctl(fd, 0x8004a00c, 0)` → chipid（`0x6855`） | `wmt_dev.c:1122` |
| `0x4a38..0x4ad8` | chipid → SOC 代号字符串：`0x6833/0x6855/0x6873 → "soc2_2"`，`0x6779/0x6853 → "soc2_0"`，其余 `"soc1_0"` | 字符串 `0x22e2 "soc2_0"`、`0x1e7f "soc2_2"`、`0x19ea "soc1_0"` |
| `0x4af4` | `strncpy(prefix, soc_str, 6)` + `strncat(prefix, "_ram", 4)` → `"soc2_2_ram"` | 字符串 `0x156e "_ram"` |
| `0x4b34` | `launcher_get_patch_pattern(chipid, &pattern)` | **见下** |
| `0x4b6c` | `ioctl(fd, 0x8004a00c, 2)` → FWVER（只用于日志/校验） | `0x19ba "fw_version:0x%04x\n"` |
| `0x4ba8` | `strncpy(ctx+0xc, "/vendor/firmware", 16)` → 默认 patch 目录（`-p` 会覆盖，脚本里是 `-p /vendor/firmware/`） | `0x20b1 "/vendor/firmware"` |
| `0x4bb4` | `opendir(ctx+0xc)`；失败返回 `-3`（`"patch path cannot be opened"`） | `0x2395` |
| `0x4c10..0x4c40` | 遍历目录：`strncmp(d_name, "soc2_2_ram", 11)` 且 `strstr(d_name, pattern)` | |
| `0x4f80` | `snprintf(basename, 256, "%s", d_name)` | 见 §1.2 |
| `0x4fa0..0x4fbc` | `open(fullpath)`、`lseek(fd, 22, SEEK_SET)` | |
| `0x4fd8` | `read(fd, &b22, 1)` | 文件偏移 22 = `u2SwVer` 低字节 |
| `0x5048` | `read(fd, &b23, 1)` | 文件偏移 23 = `u2SwVer` 高字节 |
| `0x5098..0x50c0` | `if ((b23 ^ kernel_fwver) & 0xff) continue;` —— 版本不匹配就跳过该文件 | |
| `0x50cc` | `read(fd, pi, 8)` —— **此时文件偏移正好 24**，即 `u4PatchAddr`(4) + `u4PatchType`(4) 的前 4 字节 | |
| `0x5128/0x5134` | `pi[3] >= 0x10`（`u4PatchAddr` 的 `0xF0` 字节）且 `pi[7] <= 5`（type 合理） | |
| `0x517c/0x5188` | `launcher_set_rom_patch_info(fd, pi, basename)` | |
| `0x508c` | 继续下一个目录项；循环完返回 0 | |

`launcher_set_rom_patch_info(fd, pi, name)`（`0x7730`）：

```
0x7768  type      = pi[7]                   ; u4PatchType 的最高字节
0x77d8  w8        = *(u32*)pi               ; pi[0..3] = u4PatchAddr
0x77e8  *(u32*)&info.addRess = w8
0x77ec  info.addRess[0] = 0                 ; ← 强制清低字节（对齐到 64KB）
0x77f0  strncpy(info.patchName, name, 255); info.patchName[255] = 0
0x7808  ioctl(fd, 0x4008a01f, &info)        ; struct wmt_rom_patch_info, 264 B
```

`launcher_get_patch_pattern(chipid, &out)`（`0x6ec0`）—— 名字规则的另一半，靠 **Android 属性**
`vendor.connsys.adie.chipid` 区分 ADIE：

```
0x706c  property_get("vendor.connsys.adie.chipid", buf, NULL)
        buf == "0x6631" → "1b_1"      (0x7054/0x7058)
        buf == "0x6635" → "1c_1"      (0x7268/0x7274)
chipid 0x6855 → 上面两条；0x6853 → "2a_1"；0x6779 → "3a_1"；0x6781/0x6789 → "1d_1"/"1e_1" ……
匹配失败 → 打印 "Unknown A-DIE chipid"，pattern 留空（**空 pattern 时 strstr(hay,"") 恒真**，
所以手机上的 fakeprop 恰好缺这条属性反而没影响：三个 *_hdr.bin 都会被扫到）
```

结论：**文件名 = `<soc>_ram_<bt|wifi|mcu>_<adie>_hdr.bin`，本机 = `soc2_2_ram_*_1b_1_hdr.bin`**。
type 不靠文件名判断，而是从文件头 `u4PatchType` 读（更鲁棒）。

### 1.5 崩溃点定位：`memcpy(dst96, src, 128)` 到底在哪、为什么

**先看两个 `__memcpy_chk` 调用点**（全二进制只有两处，`objdump -d | grep __memcpy_chk`）：

| 地址 | dst | len | dstlen | 会不会越界 |
|---|---|---|---|---|
| `0x53ac` | `sp-0x80`（`cmd_hdr_sch_rom_patch` 里 92 字节版本串缓冲） | `min(epos-spos, 91)`（`csel` 硬夹紧） | `0x5c` = 92 | **不可能**，最多 91 |
| `0x7530` | `x19+0x10`（`launcher_set_prop` 的 96 字节属性值缓冲） | `strlen(x21)+1` | `0x60` = 96 | **可能**，只要 value ≥ 96 字节 |

`0x53ac` 那段把长度夹到 91，是不可能有事的；所以现场那条报错只能来自 `0x7530`：

```
0x7514  bl strlen                      ; x8 = strlen(value)
0x751c  mov x8, x0
0x7520  add x0, x19, #0x10             ; dst = malloc(0x70) 块 + 0x10
0x7524  add x2, x8, #0x1               ; len = strlen + 1  →  现场 = 128
0x752c  mov w3, #0x60                  ; dstlen = 96        →  现场 "96-byte buffer"
0x7530  bl __memcpy_chk
```

即 `strlen(value) == 127`。

**再看哪个调用点能产生 127 字符的 value**。`launcher_set_prop(name, value)` 的全部 9 个调用点：

| 调用点 | 属性名 | value 来源 | 最大长度 |
|---|---|---|---|
| `0x4570` | `persist.vendor.connsys.patch.version` | `read(fd, buf16, 16)` | 16 |
| `0x4ee4` | `persist.vendor.connsys.wifi_fw_ver` | `read(fd, buf16, 16)` | 16 |
| `0x4f74` | `persist.vendor.connsys.patch.version` | `read(fd, buf16, 16)` | 16 |
| `0x5480` | `vendor.connsys.bt_fw_ver` | 92 字节缓冲，夹紧到 91 | 91 |
| `0x6448` | `vendor.connsys.formeta.ready` | `snprintf(…, 92, …)` | 91 |
| `0x6524` | **`vendor.connsys.bt_fw_ver`** | **`ioctl(GET_FIRMWARE_VERSION)` 的 128 字节缓冲** | **127** |
| `0x6548` | `persist.vendor.connsys.patch.version` | 同一缓冲末 14 字符 | 14 |
| `0x6558` | `persist.vendor.connsys.wifi_fw_ver` | 同上 | 14 |
| `0x6640` | `vendor.connsys.bt_nv_ver` | `strncpy(buf32, …)`，`strlen` 检查 32 | 31 |

**唯一能到 127 的就是 `0x6524`。** 上下文：

```
0x64a4  w8 = 0xa01e ; movk w8,#0x8008,lsl16 ; w1 = w8 + 0xd      ; = 0x8008a02b
0x64b8  x2 = sp + 0x20                                          ; 128 字节缓冲
0x64bc..0x64cc  memset(sp+0x20 .. sp+0x9f, 0)                   ; 先清零
0x64d0  bl ioctl(fd, 0x8008a02b, sp+0x20)                       ; GET_FIRMWARE_VERSION
0x64d8  tbnz w0,#31 → 错误分支
0x64e8  bl __strlen_chk(sp+0x20, 0x80)
0x64ec  cmp x0, #0xd ; b.hi 0x6518                              ; 只有 strlen > 13 才继续
0x6518  add x0, ..., #0x7f0                                     ; "vendor.connsys.bt_fw_ver"
0x6520  add x1, sp, #0x20                                       ; value = 那个 128 字节缓冲
0x6524  bl launcher_set_prop                                    ; ← 崩在这
```

**内核侧对这个缓冲做了什么**：

```c
/* wmt_dev.c:1455-1468 */
case WMT_IOCTL_GET_FIRMWARE_VERSION:
    char version[128];
    iRet = wmt_lib_get_firmware_version(version, sizeof(version));   /* = 128 */
    if (iRet) { iRet = -EFAULT; break; }
    if (copy_to_user((PVOID)arg, version, strlen(version))) iRet = -EFAULT;
```

```c
/* wmt_lib.c:3549-3583 */
INT32 wmt_lib_get_firmware_version(char *buffer, UINT32 buffer_len)
{
    info = mtk_wcn_consys_soc_get_emi_phy_add();
    if (!info) return -2;
    if (info->emi_ap_phy_addr == 0 || info->emi_fw_ver_offset == 0) return -3;
    virt_addr = ioremap(info->emi_ap_phy_addr + info->emi_fw_ver_offset, buffer_len);
    memcpy_fromio(buffer, virt_addr, buffer_len);      /* ← 原样拷 128 字节 EMI */
    iounmap(virt_addr);
    buffer[buffer_len - 1] = '\0';                     /* ← 强制 127 处截断 */
    return 0;
}
```

`emi_fw_ver_offset = CONSYS_EMI_FW_VER_OFFSET = 0x3f400`（`mt6835.h:75`），
`emi_ap_phy_addr = gConEmiPhyBase = 0x7E000000`（`mtk6835.c:2270-2273`，`mtk_wcn_consys_hw.c:289-290`
从 DT reserved-memory 读出）→ 读的是 **`0x7E03F400`**。

于是：
* 冷启动：EMI 这块是 DRAM 残留/垃圾，前 127 字节没有 NUL 的概率很高
  （`(255/256)^127 ≈ 61%`，且同一供电周期内内容稳定 → 可复现）
  → `strlen = 127` → `memcpy 128` → **FORTIFY abort（SIGABRT）**，报错数字精确是 `128 / 96`。
* 跑过 Android GKI 之后：MCU 固件已在 EMI 写了合法短版本串 → `strlen ≤ 13` → 走 `0x64f4` 错误分支，
  **不调用 `launcher_set_prop`** → 不崩 → `srh_rom_patch` 正常应答 → 2026-12-09 那次成功。

> **这就是"为什么单独启动不崩、内核一给命令就崩"的真正机制**：
> 不是命令处理里有什么 ABI 不匹配，而是 `main()` 在**进入命令循环之前**就会调
> `GET_FIRMWARE_VERSION` 并把结果当 Android 属性值上报。只要 `/dev/stpwmt` 打得开、ioctl 成功，
> 它就会崩，与有没有命令无关。
>
> 现场日志的顺序也印证了这一点：`launcher DEAD (SIGABRT)` 之后内核才等满 6 秒
> （`wmt_ctrl_get_rom_patch_info: wmt_ctrl_ul_cmd fail(-2)`），因为根本没人去 `read()`。

### 1.6 时序图（实测 + 反汇编还原）

```
insmod wmt_drv
  └─ wmt_dev_init(): class_create("stpwmt") / device_create → /dev/stpwmt
  └─ consys probe: gConEmiPhyBase=0x7E000000, emi_ap_phy_addr=0x7E000000

/vendor/bin/wmt_launcher -p /vendor/firmware/ -o 1   (LD_PRELOAD=libfakeprop)
  main 0x5570:
   0x55f8-0x5654  轮询 property vendor.connsys.driver.ready（fakeprop 返回 "yes"）
   0x5658         open("/dev/stpwmt", O_RDWR)
   0x5794/0x57a4  ioctl GET_CHIP_INFO(0) / property persist.vendor.connsys.chipid 取 chipid
   0x5b94/0x5ba0  ioctl SET_CHIP_ID / WMT_TELL_CHIPID
   0x5bc4..      读 /system/vendor/firmware/WMT.cfg（不存在 → 用默认）
   0x60c0/0x60f4 ioctl WMT_CFG_NAME / SET_STP_MODE
   0x6104         ioctl SET_LAUNCHER_KILL(1)
   0x6474         pthread_create(launcher_pwr_on_thread)   ← 触发 pwr_on 的线程
   0x64d0         ioctl GET_FIRMWARE_VERSION   → 128 字节 EMI 垃圾
   0x6524         launcher_set_prop("vendor.connsys.bt_fw_ver", buf)  ☠ SIGABRT
   ...（永远到不了）0x66f8 命令循环：poll → read → 分派 → write resp

（与此同时）内核 pwr_on:
  consys_hw_pwr_on → mtk_wcn_soc_rom_patch_dwn
    → wmt_ctrl_get_rom_patch_info(type=0)
      → cCmd="srh_rom_patch", trigger cmdReq, 等 6000ms
      → 无人应答 → -2 → "failed to get patch (type: 0, ret: -1)"
    → MCU 无 patch → 掉异常向量 0x74 → 0x18002600 != 0x1d1e → failed!(-7)
```

---

## 2. `wmt_loader` / `wmt_launcher` 职责清单（必需 / 可砍）

### 2.1 `wmt_launcher`：全部动作与 ioctl 清单

符号表（`.gnu_debugdata`）+ 反汇编 + `.rodata` 字符串三重印证，按启动顺序：

| 序 | 位置 | 动作 | 依赖 | 结论 |
|---|---|---|---|---|
| 1 | `0x55f8-0x5654` | 等 Android 属性 `vendor.connsys.driver.ready`（300 ms 一次，死循环） | `libfakeprop.so` | **砍**（Android 专有） |
| 2 | `0x5658` | `open("/dev/stpwmt", O_RDWR)`，失败每 300 ms 重试 | — | **必需** |
| 3 | `0x5780-0x57a4` | chipid：先读属性 `persist.vendor.connsys.chipid`，否则 `ioctl(GET_CHIP_INFO, 0)` 重试 | — | 方案 B 可选用；方案 A 不需要 |
| 4 | `0x581c-0x58d4` | 按 chipid 设"chip type"全局（0x6620 掩码 → type 2 等） | — | 砍（只影响 launcher 内部） |
| 5 | `0x594c-0x5b40` | `getopt("m:d:b:c:p:n:o:?")`：`-m` stp 模式、`-d` 设备节点、`-b` 波特率、`-c` 流控、`-p` patch 目录、`-n` 直指 patch 文件、`-o` 开机就上电 | — | 只保留 `-p`（方案 B 里可硬编码） |
| 6 | `0x5b94/0x5ba0` | `ioctl(WMT_TELL_CHIPID)` / `SET_CHIP_ID` 把 chipid 告诉内核 | — | 砍（内核自己能读寄存器） |
| 7 | `0x5bc4-0x5e18` | 读 `/system/vendor/firmware/WMT.cfg`，解析 `m:` 行得到 stp mode | 文件 | **砍**（本机 hifType 由内核固定为 BTIF） |
| 8 | `0x60c0` | `ioctl(WMT_CFG_NAME, "…/WMT_SOC.cfg")` | — | 砍（内核侧已有默认 cfg 路径） |
| 9 | `0x60f4` | `ioctl(SET_STP_MODE, mode)` | — | 砍（UART/COMBO 才需要） |
| 10 | `0x6104` | `ioctl(SET_LAUNCHER_KILL, 1)` | — | 砍 |
| 11 | `0x6474` | `pthread_create(launcher_pwr_on_thread)` | — | 砍（pwr_on 由 WLAN 驱动触发） |
| 12 | `0x79e0` | （线程内）`ioctl(LPBK_POWER_CTRL, 0)` | — | 砍 |
| 13 | `0x64d0-0x6558` | `ioctl(GET_FIRMWARE_VERSION)` + 3 次 `property_set`（bt_fw_ver / patch.version / wifi_fw_ver） | — | **砍（这就是崩溃源）** |
| 14 | `0x6560-0x65f8` | `ioctl(WMT_TELL_CHIPID, 0x6855)`、按 ADIE chipid 选 `connsys_mt6835_mt6631.bin` / `mt6635.bin` 并 `property_set("vendor.connsys.bt_nv_ver")` | — | 砍 |
| 15 | `0x6870` / `0x693c` | `ioctl(FW_DBGLOG_CTRL)` / `ioctl(DYNAMIC_DUMP_CTRL)` | — | 砍（固件日志上报） |
| 16 | `0x6808` | `pthread_create(launcher_set_fwdbg_thread)` → 循环 `ioctl(FW_DBGLOG_CTRL)` | — | 砍 |
| 17 | `0x7aec` | （dbglog 线程内）`ioctl(FW_DBGLOG_CTRL)` | — | 砍 |
| 18 | **`0x6af0` → `0x4980`** | **处理 `srh_rom_patch`：`GET_CHIP_INFO` ×2 + 扫目录 + `SET_ROM_PATCH_INFO` ×3** | `/vendor/firmware/*_hdr.bin` | **必需** |
| 19 | `0x6aac` → `0x40e0` | 处理 `srh_patch`（老 patch 流程，`WMT_IOCTL_SET_PATCH_NUM`(14) + `SET_PATCH_INFO`(15)） | — | 砍（本平台不走 `CFG_WMT_MULTI_PATCH`/`normal_patch_dwn`） |
| 20 | `0x6b90` | `write(fd, "ok")` 回应 | — | **必需** |
| 21 | `0x78a0-0x7960` | `SIGTERM/SIGINT/SIGHUP/SIGPIPE` 处理（`SET_LAUNCHER_KILL(0)` + exit） | — | 砍 |
| 22 | `0x6dc8-0x6e00` / `0x6c80` | 打印 usage 字符串表 | — | 砍 |

`.rodata` 里 Android 专有痕迹（用于判定"可砍"）：`vendor.connsys.driver.ready`(0x14ee)、
`persist.vendor.connsys.chipid`(0x19fd)、`persist.vendor.connsys.fwlog.status`(0x1a5a)、
`persist.vendor.connsys.dynamic.dump`(0x15e4)、`persist.vendor.connsys.patch.version`(0x2a01)、
`persist.vendor.connsys.bt_fw_ver`(0x27f0)、`vendor.connsys.adie.chipid`(0x2907)、
`persist.vendor.connsys.bt_nv_ver`(0x1d9e)、`vendor.connsys.formeta.ready`(0x24b2)、
`/system/vendor/firmware/WMT.cfg`(0x18eb)、`mt6630_ant_m1.cfg`/`mt6632_ant_m1.cfg`（`.data 0xc020/0xc130`）。

**必需集合只有 3 条**：
1. `/dev/stpwmt` 能开（`insmod wmt_drv` 即有）；
2. 收到 `srh_rom_patch` 后用 `SET_ROM_PATCH_INFO` 交 BT/WIFI/WMT 三条描述符；
3. `write(fd, "ok", 2)`。

### 2.2 `wmt_loader`：可以完全不要

单函数程序（symtab：`main @0x40e0`，2832 B）。动作：

| 序 | 位置 | 动作 | 内核侧实现 | 是否必需 |
|---|---|---|---|---|
| 1 | `0x4160-0x41cc` | `open("/dev/wmtdetect")`，重试 | `wmt_detect.c` | 否 |
| 2 | `0x41e4` | `ioctl(0x8004770a, 0)` = `COMBO_IOCTL_CONNSYS_SOC_HW_INIT`；成功打印 `"WMT driver has been ready."` | → `wmt_plat_consys_hw_init()` → `mtk_wcn_consys_hw_init()`（`!MTK_WCN_COMBO_CHIP_SUPPORT`）；对 SoC 形态基本是空操作，且 **pwr_on 路径自己也会做** | 否 |
| 3 | `0x4234/0x4240` | `property_get("persist.vendor.connsys.chipid")` → `strtoul` | — | 否（Android） |
| 4 | `0x4390` | `ioctl(COMBO_IOCTL_EXT_CHIP_PWR_ON, …)` | `wmt_detect_ext_chip_pwr_on()` | 否（外挂 combo 才用；SOC 打印 `"SOC chip no need do combo chip power on."`, 0xc15） |
| 5 | `0x43d0/0x443c/0x4454` | `COMBO_IOCTL_GET_SOC_CHIP_ID`(3) / `EXT_CHIP_DETECT`(2) / `GET_CHIP_ID`(0+) | `wmt_plat_get_soc_chipid()` | 否 |
| 6 | `0x449c/0x4a24` | `property_set("persist.vendor.connsys.chipid", "0x%04x")` | — | 否（只有 launcher 读） |
| 7 | `0x48d8/0x4920` | `COMBO_IOCTL_GET_ADIE_CHIP_ID`(9) / `SET_CHIP_ID`(1) / `DO_MODULE_INIT`(4) / `MODULE_CLEANUP`(5) | `mtk_wcn_common_drv_init()` 等 | 否 |
| 8 | `0x4a24` | `property_set("vendor.connsys.adie.chipid", …)` | — | 否（方案 B 别依赖它，见 §1.4 注释） |
| 9 | `0x4ad8/0x4af4` | `chown("/proc/driver/wmt_dbg"\|"/proc/driver/wmt_aee", …)` | — | 否（Android 权限） |
| 10 | `0x4acc-0x4b9c` | `usleep` 重试、`"kernel module init error"` 等 | — | 否 |

**实测佐证**：`WIFI_COLDBOOT_NOTES.md` 的现场是 `loader rc=255`（失败），内核依然完整走到
`mtk_wcn_soc_rom_patch_dwn` 并卡在 `srh_rom_patch` —— 说明 loader 对 CONNSYS 上电链路**不是前置条件**。
另外 `/dev/wmtdetect` 的 `COMBO_IOCTL_CONNSYS_SOC_HW_INIT` 大部分情况下返回 0
（`MTK_WCN_COMBO_CHIP_SUPPORT` 未开时 `wmt_plat_consys_hw_init()` 还是走 `mtk_wcn_consys_hw_init()`，
但那套初始化在 `insmod`/`probe` 阶段已经做过）。

> 唯一要留意的：`wmt_loader` 会把 `persist.vendor.connsys.adie.chipid` 写进属性，
> 而 `wmt_launcher` 的 `launcher_get_patch_pattern()` 依赖它来区分 `1b_1` / `1c_1`。
> 方案 A/B 都不走这条路（直接读文件头 type），所以无所谓。

---

## 3. 方案 A：内核内联（推荐）

### 3.1 现状：WIP 代码已在，但有 1 个致命 bug

`drivers/wmt_drv/common_main/core/wmt_ctrl.c:650-718`（函数体 `673-718`）已经有人写了
`wmt_ctrl_rom_patch_info_local()`（硬编码 3 个文件名 + `request_firmware` + 解析头），
并在 `wmt_ctrl_get_rom_patch_info()` 里优先调用、失败再回退 `wmt_ctrl_ul_cmd()`：

```c
/* 现状（有 bug，别照抄） */
addr    = swab32(hdr.u4PatchAddr) & 0x00FFFFFF;   /* ← 错 */
hdrType = swab32(hdr.u4PatchType);
info.addRess[0] = addr & 0xff;
info.addRess[1] = (addr >> 8) & 0xff;
info.addRess[2] = (addr >> 16) & 0xff;
```

代入 `soc2_2_ram_bt_1b_1_hdr.bin` 的实测字节 `11 00 17 F0`：

| 步骤 | 值 |
|---|---|
| `hdr.u4PatchAddr`（小端读入） | `0xF0170011` |
| `swab32(...)` | `0x110017F0` |
| `& 0x00FFFFFF` | `0x0017F0` |
| 写进 `addRess[0..2]` | `{F0, 17, 00}` |
| 内核算出的 `patchEmiOffset` | `0x00<<16 \| 0x17<<8 \| 0xF0` = **`0x17F0`** |
| **应为** | **`0x170000`** |

三个文件全部错位（`swab32` 把字节序整个倒过来了），实际会写到 EMI 起始附近：

| 文件 | 现状代码算出的 offset | 实际落点 | 正确 offset |
|---|---|---|---|
| `soc2_2_ram_bt_1b_1_hdr.bin` | `0x0017F0` | `0x7E0017F0` | `0x170000` → `0x7E170000` |
| `soc2_2_ram_wifi_1b_1_hdr.bin` | `0x002AF0` | `0x7E002AF0` | `0x2A0000` → `0x7E2A0000` |
| `soc2_2_ram_mcu_1b_1_hdr.bin` | `0x0000F0` | `0x7E0000F0` | `0x000000` → `0x7E000000` |

而且**不会报错**：`0x17F0 + 692416 < 0x500000` 依然通过 `wmt_ic_soc.c:3613` 的边界检查，
于是三块 patch 互相覆盖、也和 EMI 里的 coredump/met 表区域重叠 —— 失败现象会比现在更隐蔽
（可能是 MCU 跑飞、也可能 patch 内容被踩）。必须先把这一处改对再谈验证。

### 3.2 正确实现（关键代码骨架）

```c
/* ---- 1) 文件表：由 chipid/ad... 推导，而不是硬编码 ---- */
/*
 * 名字规则（逆向自 launcher 0x4980 + 0x6ec0）：
 *   "%s_ram_%s_%s_hdr.bin"
 *    %s1 = soc 代号：chipid 0x6833/0x6855/0x6873 → "soc2_2"
 *                    0x6779/0x6853                → "soc2_0"
 *                    （其余 MT6855 系列默认 "soc2_2" 即可）
 *    %s2 = bt / wifi / mcu
 *    %s3 = ADIE 代号：MT6631 → "1b_1"；MT6635 → "1c_1"
 *                    （beryl 是 MT6631，文件已在 /vendor/firmware）
 */
static const struct { ENUM_WMTDRV_TYPE_T type; const char *file; } wmt_rom_patch_files[] = {
    { WMTDRV_TYPE_BT,   "soc2_2_ram_bt_1b_1_hdr.bin"   },
    { WMTDRV_TYPE_WIFI, "soc2_2_ram_wifi_1b_1_hdr.bin" },
    { WMTDRV_TYPE_WMT,  "soc2_2_ram_mcu_1b_1_hdr.bin"  },
};

/* ---- 2) 解析 + 填 pWmtRomPatchInfo ---- */
static INT32 wmt_ctrl_rom_patch_info_local(P_DEV_WMT pDev)
{
    const struct firmware *fw;
    struct wmt_rom_patch hdr;
    struct wmt_rom_patch_info info;
    UINT32 emi_off, hdr_type;
    INT32 i, loaded = 0;

    for (i = 0; i < (INT32)ARRAY_SIZE(wmt_rom_patch_files); i++) {
        if (pDev->pWmtRomPatchInfo[wmt_rom_patch_files[i].type])
            continue;                              /* 每个 type 只设一次 */

        if (request_firmware(&fw, wmt_rom_patch_files[i].file, NULL)) {
            WMT_ERR_FUNC("rom patch: cannot load %s\n", wmt_rom_patch_files[i].file);
            continue;
        }
        if (fw->size < sizeof(struct wmt_rom_patch)) {
            WMT_ERR_FUNC("rom patch: %s too small (%zu)\n", wmt_rom_patch_files[i].file, fw->size);
            release_firmware(fw);
            continue;
        }
        memcpy(&hdr, fw->data, sizeof(hdr));
        release_firmware(fw);

        /*
         * u4PatchAddr = 0xF0<hi8>0011（小端存放）：
         *   bit[31:24]=0xF0  CONNSYS 侧 EMI 固定基址最高字节，内核不用
         *   bit[23:8]       相对 AP EMI 基址的 24-bit offset（& 0x00FFFF00 得到）
         *   bit[7:0]=0x11   patch 标记，内核不用（launcher 也是清零）
         * 实测：bt→0x170000  wifi→0x2A0000  mcu→0x000000
         */
        emi_off  = hdr.u4PatchAddr & 0x00FFFF00;
        hdr_type = hdr.u4PatchType >> 24;           /* 0x03→WIFI 0x04→WMT 0x00→BT */

        if (hdr_type != (UINT32)wmt_rom_patch_files[i].type) {
            WMT_ERR_FUNC("rom patch: %s type mismatch (hdr %u, expect %d)\n",
                         wmt_rom_patch_files[i].file, hdr_type, wmt_rom_patch_files[i].type);
            continue;                               /* 防止 1c/1b 文件混淆时写错位置 */
        }

        memset(&info, 0, sizeof(info));
        info.type      = wmt_rom_patch_files[i].type;
        info.addRess[0] = 0;                        /* 与 launcher 一致：低字节清零 */
        info.addRess[1] = (emi_off >>  8) & 0xff;
        info.addRess[2] = (emi_off >> 16) & 0xff;
        info.addRess[3] = 0;                        /* 内核不用 */
        strscpy(info.patchName, wmt_rom_patch_files[i].file, sizeof(info.patchName));

        WMT_INFO_FUNC("rom patch: %s type=%d emiOff=0x%x crc=%08x/%08x/%08x/%08x\n",
                      wmt_rom_patch_files[i].file,
                      wmt_rom_patch_files[i].type, emi_off,
                      hdr.u4CRC[0], hdr.u4CRC[1], hdr.u4CRC[2], hdr.u4CRC[3]);

        wmt_lib_set_rom_patch_info(&info, wmt_rom_patch_files[i].type);
        loaded++;
    }
    return loaded ? 0 : -1;
}

/* ---- 3) 保留 ul_cmd 兜底（双保险，且便于和用户态方案共存） ---- */
if (!pDev->pWmtRomPatchInfo[WMTDRV_TYPE_WMT]) {
    if (wmt_ctrl_rom_patch_info_local(pDev)) {      /* 先自己解析 */
        osal_snprintf(cmdStr, NAME_MAX, "srh_rom_patch");
        ret = wmt_ctrl_ul_cmd(pDev, cmdStr);        /* 失败才问用户态 */
        if (ret) return -1;
    }
}
```

> 兜底很重要：万一 `firmware_class.path` 没传、或板子换了 ADIE（1c 文件），
> 内核解析会全部失败，此时还能退回 launcher（未来也可以退回方案 B 的 `wmt-bootstrap`，
> 两者协议一致，可以共存 —— 内核优先自解析，用户态当"备用 provider"）。

### 3.3 校验与边界（别漏）

1. **`request_firmware` 的路径来源**：cmdline 里必须有 `firmware_class.path=/vendor/firmware`
   （本机已有，见附录 B）。`patchName` 只能给 **basename**。
2. **EMI 边界**：`patchEmiOffset + patchSize < gConEmiSize` 已由 `wmt_ic_soc.c:3613` 检查；
   `gConEmiSize = 0x500000`（DT `emi-size`），三块都放得下。
3. **`WMTDRV_TYPE_WMT(4)` 必须写成功**：`wmt_ctrl_get_rom_patch_info()` 的"只取一次"判据是
   `pWmtRomPatchInfo[WMTDRV_TYPE_WMT]`（`wmt_ctrl.c:737`，注意是**固定下标 4**，不是当前 type）。
   如果 mcu 那条解析失败，每次循环都会重新遍历 5 个 type，日志会重复刷。
4. **FM(1)/GPS(2) 不填**：`get_rom_patch_info` 返回 `1`，内核打印 "no need to download"，正常。
5. **`ip_ver`/`fw_ver`**：`pDev->ip_ver/fw_ver` 仍由 caller 传入（`wmt_ic_soc.c:3543/3544`），
   我们不做 launcher 那个 `u2SwVer` 匹配（那是为了在 1b/1c 之间选文件；这里文件名已固定）。
6. **顺序**：必须在 `WMT_CTRL_GET_PATCH` 之前完成（同一次 `mtk_wcn_soc_rom_patch_dwn` 循环里天然满足）。
7. **`wmt_ctrl.c:1243` 的 `update_patch_version` 不会被触发**：它的开关
   `wmt_lib_get_need_update_patch_version()` 只由 `wmt_lib_set_active_patch_version()`
   （ioctl `WMT_IOCTL_SET_ACTIVE_PATCH_VERSION`，只有 Android HAL/launcher 会调）置位。方案 A/B 都不调 → 安全。

### 3.4 优缺点

| 优点 | 缺点 / 风险 |
|---|---|
| 零用户态、零 Android 依赖；`insmod` 即可 | 文件名硬编码（换 ADIE 1c / 换 flash 代号要改表） |
| 不额外占进程、不受 SIGABRT/权限影响 | 需要 `CONFIG_FW_LOADER` + cmdline `firmware_class.path` |
| 与现有下载逻辑零耦合（只替换"信息源"） | 解析错一个字节就静默写错 EMI（见 §3.1，务必核对 log 里 `emiOff`） |
| 热替换验证方便（只换 `wmt_drv.ko`） | 内核侧没有 "chipid → 文件名" 的自动推导，建议后续用 `mtk_wcn_consys_soc_chipid()` + adie chipid 动态拼名 |

---

## 4. 方案 B：极简用户态 `wmt-bootstrap`（~150 行 C）

### 4.1 设计原则

* 只依赖 glibc/musl 的 `open/poll/read/write/ioctl/opendir/readdir`，**不需要** Bionic、`linker64`、
  `libfakeprop`、`liblog`、`libcutils`。
* 只实现 `srh_rom_patch`（外加 `srh_patch`/`update_patch_version` 的"回 ok"防御）。
* 不读 Android 属性、不写属性、不上报 fwlog、不做 thermal、不管 stp mode。
* 静态链接也可以（`-static`），丢到 `/usr/local/bin/wmt-bootstrap`，由 systemd/init 拉起。
* ⚠️ 固件代次（`1b_1` vs `1c_1`）**必须过滤**：`/vendor/firmware/unused_1c/` 里可能残留 1c 头文件，
  而 `readdir()` 顺序不确定；一旦抓错代次，EMI 偏移和 patch 内容都会错。
  若懒得判断，也可以只硬编码三个文件名（见方案 A 的 `wmt_rom_patch_files[]`）。

### 4.2 需要实现的每条命令与响应格式

| 内核发来的命令（`read()` 得） | 必需动作 | 应答（`write()`） |
|---|---|---|
| `srh_rom_patch` | ① 打开 `/vendor/firmware/`（或 cmdline 里的路径），扫 `soc2_2_ram_*_hdr.bin`；② 每个文件 `pread(off=24, 8)` 取 `u4PatchAddr`+`u4PatchType` 高字节；③ `ioctl(fd, 0x4008a01f, &info264)` 逐条 `SET_ROM_PATCH_INFO`（type 从文件头取，**不要**从文件名猜）；④ 确保 WMT(4) 那条成功 | `"ok"`（2 字节）⇒ 内核 `cmdResult=0` |
| `srh_patch` | 什么都不做（老流程，本平台不走） | `"ok"` |
| `update_patch_version` | 什么都不做 | `"ok"` |
| 其它任何字符串 | — | `"ok"` 也可以（但更建议 `"cmd not found"`，让内核 ul_cmd 返回 -1，便于发现异常命令） |

顺序要求：**先 `SET_ROM_PATCH_INFO` 全部写完，最后再 `write("ok")`** —— 因为内核收到 "ok" 就立刻
继续 `wmt_ctrl_get_patch`，如果那时信息还没填完会拿到 `NULL`（`get_rom_patch_info` 返回 1 → "no need to download"，
patch 就静默跳过了）。

### 4.3 代码骨架（可直接编译）

```c
// SPDX-License-Identifier: GPL-2.0
// wmt-bootstrap.c —— 只做 srh_rom_patch 的最小用户态代理（CONNAC 1.x / MT6631）
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <sys/ioctl.h>

#define WMT_IOC_MAGIC 0xa0
#define WMT_IOCTL_GET_CHIP_INFO      _IOR(WMT_IOC_MAGIC, 12, int)   /* 0x8004a00c */
#define WMT_IOCTL_SET_ROM_PATCH_INFO _IOW(WMT_IOC_MAGIC, 31, char*) /* 0x4008a01f */

#define WMTDRV_TYPE_BT   0
#define WMTDRV_TYPE_WIFI 3
#define WMTDRV_TYPE_WMT  4
#define EMI_ADDR_MASK    0x00FFFF00u

struct wmt_rom_patch_info {          /* 264 B，必须和内核 wmt_lib.h:175 完全一致 */
    uint32_t type;
    uint8_t  addRess[4];
    uint8_t  patchName[256];
};

struct rom_patch_hdr {               /* 48 B，wmt_core.h:441 */
    uint8_t  ucDateTime[16];
    uint8_t  ucPLat[4];
    uint16_t u2HwVer, u2SwVer;
    uint32_t u4PatchAddr;
    uint32_t u4PatchType;
    uint32_t u4CRC[4];
};

static const char *FW_DIR = "/vendor/firmware";
/* 本机 MT6631 → 代号 1b_1；若换成 MT6635 改成 "1c_1"。
 * 过滤掉其它代次的 *_hdr.bin，避免 readdir 顺序不确定时抓错文件。 */
#define PATCH_GEN "1b_1"
static int g_fd = -1;

/* 扫目录，按文件头里的 type 归类；每个 type 只交一次 */
static int load_patch_infos(void)
{
    DIR *d = opendir(FW_DIR);
    struct dirent *de;
    int got[5] = {0}, n = 0;

    if (!d) { perror("opendir " FW_DIR); return -1; }

    while ((de = readdir(d))) {
        char path[512];
        struct rom_patch_hdr h;
        struct wmt_rom_patch_info info;
        uint32_t type;
        int f;

        /* 只认 soc*_ram_*_hdr.bin 且代次匹配，避免拿到 WIFI_RAM_CODE_*.bin / 1c 固件 */
        if (strncmp(de->d_name, "soc", 3) || !strstr(de->d_name, "_ram_") ||
            !strstr(de->d_name, "_hdr.bin") || !strstr(de->d_name, PATCH_GEN))
            continue;

        snprintf(path, sizeof(path), "%s/%s", FW_DIR, de->d_name);
        f = open(path, O_RDONLY);
        if (f < 0) continue;
        if (pread(f, &h, sizeof(h), 0) != (ssize_t)sizeof(h)) { close(f); continue; }
        close(f);

        type = h.u4PatchType >> 24;
        if (type > WMTDRV_TYPE_WMT || got[type]) continue;      /* 只收 0..4，且每类一次 */

        memset(&info, 0, sizeof(info));
        info.type       = type;
        info.addRess[0] = 0;                                     /* 与 launcher 一致 */
        info.addRess[1] = (h.u4PatchAddr & EMI_ADDR_MASK) >> 8;
        info.addRess[2] = (h.u4PatchAddr & EMI_ADDR_MASK) >> 16;
        info.addRess[3] = 0;
        strncpy((char *)info.patchName, de->d_name, sizeof(info.patchName) - 1);

        if (ioctl(g_fd, WMT_IOCTL_SET_ROM_PATCH_INFO, &info) < 0) {
            fprintf(stderr, "SET_ROM_PATCH_INFO(%s) failed: %s\n", de->d_name, strerror(errno));
            continue;
        }
        fprintf(stderr, "patch: %-36s type=%u emiOff=0x%06x\n",
                de->d_name, type, (h.u4PatchAddr & EMI_ADDR_MASK));
        got[type] = 1; n++;
    }
    closedir(d);

    if (!got[WMTDRV_TYPE_WMT]) {                 /* mcu 那条最关键（"只取一次"的判据） */
        fprintf(stderr, "FATAL: no MCU patch header found in %s\n", FW_DIR);
        return -1;
    }
    return 0;
}

int main(void)
{
    char cmd[257];
    struct pollfd pfd;

    g_fd = open("/dev/stpwmt", O_RDWR);
    if (g_fd < 0) { perror("open /dev/stpwmt"); return 1; }

    /* 可选：确认 chipid，便于日志；不参与决策 */
    int chipid = ioctl(g_fd, WMT_IOCTL_GET_CHIP_INFO, 0);
    fprintf(stderr, "chipid=0x%x\n", chipid);

    pfd.fd = g_fd; pfd.events = POLLIN;

    for (;;) {
        int r = poll(&pfd, 1, -1);
        if (r < 0) { if (errno == EINTR) continue; perror("poll"); return 1; }

        memset(cmd, 0, sizeof(cmd));
        r = read(g_fd, cmd, sizeof(cmd) - 1);     /* 内核给的是不带 NUL 的字符串 */
        if (r <= 0) continue;
        cmd[r] = 0;
        fprintf(stderr, "cmd: %s\n", cmd);

        if (!strcmp(cmd, "srh_rom_patch")) {
            if (load_patch_infos() == 0) write(g_fd, "ok", 2);   /* 全部写完再回 ok！ */
            else                         write(g_fd, "error", 5);
        } else {
            write(g_fd, "ok", 2);                 /* srh_patch / update_patch_version / 其它 */
        }
    }
}
```

编译：`aarch64-linux-gnu-gcc -O2 -static -o wmt-bootstrap wmt-bootstrap.c`
（或原生 gcc）。运行：`wmt-bootstrap &`（在 `insmod wmt_drv` 之后、`echo 1 > /dev/wmtWifi` 之前）。

### 4.4 与方案 A 的关系

* 两者协议**完全一致**（都是 `SET_ROM_PATCH_INFO` + `"ok"`），可以**同时存在**：
  内核内联成功后根本不会发 `srh_rom_patch`，用户态工具只是备用 provider。
* 若只想先验证"用户态不是问题"，方案 B 更快（不动内核、只换一个二进制）。
* 若目标是"零用户态"，最终还是要方案 A；方案 B 可以作为 A 的 A/B 对照实验。

---

## 5. 验证与风险

### 5.1 "CONNSYS 真的起来了"的 5 个硬指标

按顺序全部满足才算成功（前 3 条是**必须**，后 2 条是完整性）：

| # | 检查点 | 期望 | 来源 |
|---|---|---|---|
| 1 | ROM patch 三条信息 | `[Rom Patch]Name=soc2_2_ram_wifi_1b_1_hdr.bin,EmiOffset=0x2a0000,Size=0x3b068`（bt: `0x170000`/`0xa91c0`；mcu: `0x0`/`0x2da6c`）；且 `Well Known: emiInfo: emi_ap_phy_addr=0x7e000000 emi_size=0x500000` | `wmt_ic_soc.c:3614-3622` |
| 2 | MCU 进 idle | `go into idle loop pass, count=[N]!`（`cnt ≤ 40`），且 `consys_polling_goto_idle:0x18002600(0x1d1e)` | `mt6835_pos_gen.c:665-700` |
| 3 | pwr_on 完成 | `CONSYS-HW-PWR-ON, finish(0)`；反面是 `failed!(-7)` | `mtk_wcn_consys_hw.c` |
| 4 | 校准 | `mtk_wcn_soc_do_calibration start` → `mtk_wcn_soc_do_calibration end`，且**没有** `calibration_table fail(%d)` | `wmt_ic_soc.c:4069-4082` |
| 5 | 功能面 | `ip link` 出现 `wlan0`；`WMT turn on WIFI success!`（`wmt_cdev_wifi.c`） | — |

寄存器级复核（如果 `/dev/mem` 可用）：`0x18002600 == 0x1d1e`、`0x18007104` 落在正常 PC（如 `0x229fc`）。
没有 `/dev/mem` 就用 dmesg 的 `consys_polling_goto_idle:0x18002600(...)` 那一行替代。

### 5.2 不重启反复验证：热替换 + 重新触发 pwr_on

模块清单（`prebuilt/modules/`）：`btif_drv.ko`、`mtk_wifi_shim.ko`、`wmt_drv.ko`、
`wmt_chrdev_wifi.ko`、`wlan_drv_gen4m_6855.ko`（`mt6375_beryl.ko` 与 Wi-Fi 无关）。

```
# 0) 先确认当前是关的，避免带状态切换
echo 0 > /dev/wmtWifi 2>/dev/null || true

# 1) 从上层往下拆
rmmod wlan_drv_gen4m_6855
rmmod wmt_chrdev_wifi
rmmod wmt_drv                    # 只换这个（方案 A）；方案 B 不用换内核
#（btif_drv / mtk_wifi_shim 不用动，热替换更快）

# 2) 装新内核模块
insmod /lib/modules/7.4.0-rc6-mainline/wmt_drv.ko
ls -l /dev/stpwmt                # 应立刻出现（devtmpfs）

# 3) 起用户态 provider（仅方案 B 需要）
/usr/local/bin/wmt-bootstrap &   # 或者 /vendor/bin/wmt_launcher（仅作对照）

# 4) 重新触发 pwr_on（关键：不用重启）
insmod /lib/modules/7.4.0-rc6-mainline/wmt_chrdev_wifi.ko
echo 1 > /dev/wmtWifi            # wmt_cdev_wifi.c:487-500 → mtk_wcn_wmt_func_on(WMTDRV_TYPE_WIFI)

# 5) 看结果
dmesg | tail -80
```

`echo 1 > /dev/wmtWifi` 是**唯一的 pwr_on 触发点**（`wmt_cdev_wifi.c:433-500`：`local[0]=='1'` →
`mtk_wcn_wmt_func_on(WMTDRV_TYPE_WIFI)`），比 `insmod wlan_drv_gen4m` 更可控。
`insmod wlan_drv_gen4m_6855` 也可以，但会连带 `wlan0` 注册、失败路径更长。

失败的清理（重要，否则下次必失败）：
1. `echo 0 > /dev/wmtWifi`（走 pwr_off，清 `WMT_STAT_PWR`）；
2. 若已经 `failed!(-7)` 卡住，`rmmod` 可能不返回 —— 参考 `WIFI_COLDBOOT_NOTES.md` §5 的抢窗口脚本；
3. 彻底重来：断电重启（CONNSYS 的 mtcmos/PMIC 状态只有 pwr_off 或断电才复位）。

### 5.3 风险清单

| 风险 | 后果 | 缓解 |
|---|---|---|
| **EMI offset 算错**（当前 WIP 就是） | patch 写到 `0x7E0017F0`，静默破坏 EMI 内容，可能让 MCU 更离谱地失败 | 打完 patch 检查 dmesg 的 `EmiOffset=0x2a0000` 三个值，不对就别继续 |
| `patchName` 用了绝对路径 | `request_firmware` 找 `/vendor/firmware/vendor/firmware/...` 失败 → `WMT_CTRL_GET_PATCH fail` → patch 跳过 | 只用 basename；必要时 `ls /vendor/firmware/soc2_2_ram_wifi_1b_1_hdr.bin` 确认 |
| 没有 `firmware_class.path=/vendor/firmware` | 同上 | 确认 `/proc/cmdline`（附录 B） |
| 只修了 launcher/内联，冷启动仍 fail(-7) | 因为 SPM ACK / vcn33 RC / 时钟三块没修（notes §3） | 先本报告，再按 notes §4 顺序：SPM ACK → vcn33 → 时钟 |
| pwr_on 失败导致内核卡死/看门狗复位 | 机器失联 | 一定**手动**触发（别写进开机脚本）；保留串口/USB 网络；见 notes §5 |
| 热替换时 `wmt_drv` 引用计数不清 | `rmmod` 失败或残留 `psm_lock`（`DISABLE_PSM_MONITOR -EINTR`） | 按 5.2 顺序拆；失败就先 `echo 0 > /dev/wmtWifi` |
| 方案 A 与 launcher 同时在线 | 内核优先自解析，launcher 收不到命令，无害 | 不需要处理；但别让 launcher 又去 `GET_FIRMWARE_VERSION`（那会 SIGABRT 刷日志） |
| `u4PatchType>>24` 与文件表不一致 | 说明拿到的是 1c 固件（MT6635） | 代码里已 `continue` 跳过并报错；beryl 是 MT6631，正常 |

---

## 附录 A：二进制来源与可复现的提取方法

| 项 | 值 |
|---|---|
| `wmt_launcher` | 52264 B，PIE aarch64，stripped，`interpreter /system/bin/linker64`，BuildID `41e27075b6d9ed49f9ee0788cb74f7cd`，sha256 `e3b22d773b4d790c7299708f9a9b7ffd2360f8bf81a12be00de68698dc85f418` |
| `wmt_loader` | 51264 B，同上，BuildID `08047781e5dcf3b7b21efedd51d1b735`，sha256 `e2de1a6f642d9fdc4008fe2da566f7f69d99dc7d0df63f36f03407ad2ee3785e` |
| 与库存镜像一致性 | 与 `unpacked/vendor_wifi/bin/wmt_launcher|wmt_loader` **sha256 完全相同** |
| 固件头 | `unpacked/vendor_wifi/firmware/soc2_2_ram_{bt,wifi,mcu}_1b_1_hdr.bin`，大小 692416 / 241768 / 186988，与手机 `/vendor/firmware/` 一致 |

```bash
# 取二进制（root 免密）
ssh root@172.16.42.1 'cat /vendor/bin/wmt_launcher' > /tmp/wmt-re/wmt_launcher
ssh root@172.16.42.1 'cat /vendor/bin/wmt_loader'   > /tmp/wmt-re/wmt_loader

# 反汇编（docker 里有 aarch64 binutils）
docker run --rm -v /tmp/wmt-re:/w mt6855-kbuild:bookworm bash -c \
  'objdump -d --no-show-raw-insn /w/wmt_launcher > /w/launcher.dis; \
   objdump -d --no-show-raw-insn /w/wmt_loader   > /w/loader.dis; \
   strings -a -t x /w/wmt_launcher > /w/launcher.str'

# ★ 关键：stripped 二进制里仍有 .gnu_debugdata（xz 压缩的 mini symtab），
#   解出来就是完整函数名表（本报告 90% 的定位靠它）
#   readelf -S 显示：.gnu_debugdata offset 0xc3be size 0x1e4（launcher）
dd if=wmt_launcher of=launcher.debug.xz bs=1 skip=$((0xc3be)) count=$((0x1e4))
xz -d -c launcher.debug.xz > launcher.mini.elf
readelf -sW launcher.mini.elf          # → _start / main / cmd_hdr_sch_rom_patch / launcher_set_prop …

# loader: .gnu_debugdata offset 0xc108 size 0x138
dd if=wmt_loader of=loader.debug.xz bs=1 skip=$((0xc108)) count=$((0x138))
```

`.data` 里的命令表（`objdump -s -j .data` + `readelf -r`）：

```
 c230 00000000 00000000 00000000 00000000
 c240 00000000 00000000 00000000 00000000   ; reloc: c238→"srh_patch", c240→0x40e0
 c250 00000000 00000000 ffffffff ffffffff   ; reloc: c248→"srh_rom_patch", c250→0x4980
 c260 ffffffff 2d310000                     ; g_fd = -1,  "-1"
```

## 附录 B：本机关键事实（供复核）

```
# /proc/cmdline（手机，节选）
console=tty0 root=/dev/ram ... firmware_class.path=/vendor/firmware ... wlandrv.oemcountry=common ...

# dmesg 里 EMI 保留区
OF: reserved mem: 0x000000007e000000..0x000000007e4fffff (5120 KiB) nomap non-reusable mblock-40-consys_emi_reserved
→ gConEmiPhyBase = 0x7E000000, gConEmiSize = 0x500000

# /vendor/firmware 里与本问题相关的文件
soc2_2_ram_bt_1b_1_hdr.bin    692416
soc2_2_ram_mcu_1b_1_hdr.bin   186988
soc2_2_ram_wifi_1b_1_hdr.bin  241768
WIFI_RAM_CODE_soc2_2_1b_1.bin 763836   (→ ..._1_1.bin, ...__1.bin 是它的符号链接)
unused_1b/ unused_1c/          (1c 固件被挪走了)
```

内核侧相关行号速查：

| 主题 | 位置 |
|---|---|
| `wmt_ctrl_ul_cmd`（6000 ms 超时） | `core/wmt_ctrl.c:450-492` |
| `wmt_ctrl_get_rom_patch_info` | `core/wmt_ctrl.c:721-780`（WIP 自解析在 `:650-718`，`swab32` 在 `:700`） |
| `wmt_ctrl_get_patch`（request_firmware） | `core/wmt_ctrl.c:913-957` |
| `wmt_ctrl_update_patch_version` | `core/wmt_ctrl.c:695-708`，触发点 `core/wmt_ic_soc.c:1243-1247` |
| `struct wmt_rom_patch_info` | `core/include/wmt_lib.h:175-179` |
| `struct wmt_rom_patch` | `core/include/wmt_core.h:441-449` |
| `wmt_lib_set_rom_patch_info` | `core/wmt_lib.c:2574-2592` |
| `wmt_lib_trigger_cmd_signal` / `wmt_lib_get_cmd` | `core/wmt_lib.c:606-616` / `:692-698` |
| `wmt_lib_get_firmware_version`（128 字节 EMI） | `core/wmt_lib.c:3549-3583` |
| `/dev/stpwmt` read/write/poll/ioctl | `linux/wmt_dev.c:781-805` / `:806-838` / `:840-860` / `:866+` |
| `WMT_IOCTL_SET_ROM_PATCH_INFO` 处理 | `linux/wmt_dev.c:1362-1390` |
| `WMT_IOCTL_GET_FIRMWARE_VERSION` 处理 | `linux/wmt_dev.c:1455-1468` |
| `WMT_IOCTL_GET_CHIP_INFO` 处理 | `linux/wmt_dev.c:1122-1132` |
| `wmt_dev_patch_get`（request_firmware） | `linux/wmt_dev.c:439-467` |
| `stpwmt` 节点创建 | `linux/wmt_dev.c:1666-1673` |
| ROM patch 下载主循环 | `core/wmt_ic_soc.c:3514-3672`（EMI offset 在 `:3598`，写入在 `:3625-3632`） |
| calibration | `core/wmt_ic_soc.c:4056-4089` |
| EMI 相关宏（`FW_VER_OFFSET`/`BT_ENTRY`/`WIFI_ENTRY`） | `platform/include/mt6835.h:75, 83, 84` |
| EMI 基址/大小 | `platform/mt6835.c:2266-2274`，`platform/mtk_wcn_consys_hw.c:289-290` |
| goto idle 轮询 | `platform/mt6835_pos_gen.c:665-700` |
| `echo 1 > /dev/wmtWifi` → func_on | `wmt_chrdev_wifi/wmt_cdev_wifi.c:433-500` |
| `wmt_loader` 的 COMBO ioctl | `common_detect/wmt_detect.c:83-135`，`wmt_detect.h:81-92` |

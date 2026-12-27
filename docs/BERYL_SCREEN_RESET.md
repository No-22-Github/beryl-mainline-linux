# Beryl 长时间熄屏复位排查

2026-12-27，#109 已在 Pulsar EGLFS 上启用完整 DPMS 停流。USB 输入平均功率从仅面板休眠的 0.863 W 降至 0.621 W。以下按排查顺序记录，#108 的限制与临时配置见各小节。

## 复位记录

手机上短按电源键后，logind 报 short，应用发出 Screen OFF，后台任务继续运行，journal 突然中断。首次在线监测的最后一条采样在熄屏 71.9 秒后，电池 4.361 V，watchdog 时间估计剩 13 秒。该值由内核根据上次 keepalive 估算。日志中没有正常的关机流程。pstore 中的 6.12.30-android16 栈和运行中的 7.4.0-rc6-beryl 不匹配，不能归到本次故障。

在仓库根目录运行只读提取器。它只打印复位字段，在设备上读取 expdb 末尾 2 MiB 和 journal，不导出原始分区或完整命令行。

```sh
ssh root@172.16.42.1 'python3 -' < tools/beryl-reset-log.py
```

| Preloader RTC 原始时间，2026-12-26 | 主 PMIC PON / POFF | 副 PMIC POFF | RGU / RAM_CONSOLE WDT |
|---|---|---|---|
| 14:30:36，对照 | 0x14 / 0x20 | 0x4 | 0x800 / 0x800 |
| 19:56:36 | 0 / 0x10 | 0x4 | 0 / 0 |
| 20:01:44 | 0 / 0x10 | 0x4 | 0 / 0 |
| 20:05:25 | 0 / 0x10 | 0x4 | 0 / 0 |
| 20:07:18 | 0 / 0x10 | 0x4 | 0 / 0 |

上述四次熄屏后的内核命令行都含 `bootinfo.poffreason=Warm_reset`、`bootinfo.pureason=usb`、`PMIC_UVLO=NoUVLO`。对应的预加载器日志有 `wdt does not trigger rst`。现有证据不支持 AP 看门狗到期、长按电源或欠压关机。usb 表示后续上电来源。Warm_reset 无法单独定位复位信号来源。RTC 与系统时钟有偏差，按启动顺序核对，不能把相邻 journal 墙钟时间直接相减。

## 对照和下一步

- Pulsar 的 `PULSAR_OLED_BLACKOUT=1` 保持 `bl_power=0`，纯黑超过 600 秒，21 次画面抽样均为黑色，196 次心跳，启动 ID 和进程不变。后续修正 Qt 和 evdev 对同一电源键重复响应，测试 4 次按键和 2 次触摸唤醒。
- #108 用户态熄屏经 `o17_panel_bl_update_status()` 发送 DCS DISPLAY_OFF、等待 20 ms、ENTER_SLEEP_MODE、等待 150 ms。此时 DSC/DSI 继续送帧。DRM 停流路径在 `mtk_output_dsi_disable()`，仅写 bl_power 不会调用。不能从纯黑对照区分面板命令、供电、时序和其它硬件复位源。
- [0045 诊断补丁](../kernel/patches/wip/0045-drm-panel-o17-live-blank-test.patch) 仅供实验，在 KMS 视频流运行时只发 0x28/0x29，真正的 DRM disable 和 LK handover 保留睡眠唤醒。已检查补丁应用并单独编译面板对象，未刷机。需要比较长时间停留、重复唤醒、亮度恢复和 DRM 完整关停后再决定是否采用。

## 单次分离实验，2026-12-27 04:28 CST

保持同一 #108 启动和 Pulsar 进程。输入事件注入短按 POWER，让应用先输出纯黑，核对扫描帧后再通过 SSH 单独写入 `bl_power=1`。面板休眠约 115 秒后主动恢复 0；日志出现 `wake DDIC (0x11/0x29)`，注入触摸后恢复彩色画面。启动 ID 和 PID 均未变化。

| 观测项 | 面板休眠期间 |
|---|---|
| 249 次采样的 bl_power | 均为 1 |
| watchdog timeleft | 8–14 秒 |
| 电池电压 | 4.360–4.361 V |
| soc1 温度 | 有效 237 次，26.39–28.14 °C，其余 12 次无读数 |
| OVL IRQ 计数 | 146480 → 160049 |
| GPU IRQ 计数 | 494794 → 531949 |

这次未复现，不能把故障归因于单条 DCS 命令。该实验保留 Pulsar，改变了按键与硬件关屏的时间关系、全黑输出、轮询频率和 USB 流量。它没有排除应用交互、低负载时序或外部复位。此前的 71.9 秒是最后一次成功采样时间，不是固定超时阈值。后续优先在自然复现后采集复位记录，再对照原路径与分离路径。不能凭一次通过撤销纯黑模式。

## 实体电源键与 MT6363 中断，2026-12-27 下午

补查启动 ID 前缀 `bc91efc9` 的日志，开机后 1648.03 秒出现实体按键，
1648.22 秒 Pulsar 报 `Screen OFF (OLED black frame)`，最后一条 journal
在 1714.01 秒。下一次启动记录仍为 `Warm_reset`。因此纯黑模式也遇到了
复位。软件注入能测试应用，但绕过了 MT6363 的实体按键中断。

在 #108、USB 供电、Pulsar 纯黑模式下，启动 ID 前缀 `8d95bbb8`：

* 按键前 MT6363 SID 4 的 PSC 中断使能 `0x90f=0x09`，状态 `0x91b=0`。
  旧驱动在 126.83 秒报告松开。143.34 秒读到 `TOPSTATUS=0x1e`
  （已松开），但 `0x91b=0x09`。仅向后者写回这两位，回读为零。
  直到 233.84 秒卸载旧模块，手机未重启。
* 热加载新模块，重启 Pulsar 重新打开 evdev。第二次实体短按，
  驱动在 245.79 和 245.92 秒分别确认 `0x01` 和 `0x08`，Pulsar 熄屏一次。
  252.62 秒回读 `0x91b=0`，使能仍为 `0x09`，长按寄存器
  `0xa0e/0xa0f` 仍为 `0x04/0x01`。

寄存器和中断号可对照小米 beryl-u-oss 的
[registers.h](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/beryl-u-oss/include/linux/mfd/mt6363/registers.h)、
[core.h](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/beryl-u-oss/include/linux/mfd/mt6363/core.h)
和 [PMIC 中断处理](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/beryl-u-oss/drivers/mfd/mtk-spmi-pmic.c)。
这里只认领 PWRKEY 和 PWRKEY_R，未接管全局中断控制器。

复查时加 `--keys`。每轮启动显示最近 8 条相关内核日志，时间是该轮开机后的秒数。
同一轮的命令行记录的是进入这一轮的原因，分析按键后的复位应看**下一轮**的原因。
日志受限速和断电落盘影响，缺行不能单独证明未清除。

```sh
ssh root@172.16.42.1 python3 - --keys < tools/beryl-reset-log.py
```

同一进程（PID 3058）从 245.96 秒熄屏到 381.91 秒亮屏，约 136 秒。
第三次实体短按再次确认 `0x01` 和 `0x08`，用户确认亮屏正常。
389.17 秒回读 `0x91b=0`。手机已更新 `extra/mt6363_keys.ko`，
原版备份在手机 `/root/beryl-backups/mt6363_keys-before-psc.ko`。
本次验证使用热加载，保留 Pulsar 纯黑模式。尚未测冷启动后加载和 DCS
长时间休眠。确认了旧驱动遗漏中断确认，尚未追到哪一级硬件发出复位信号。

唤醒后继续观测到开机 514.29 秒，已过 132 秒。启动 ID 和 Pulsar PID 未变，
系统 running，按键轮询 busy/error 均为 0，无中断确认失败日志。

## 原厂面板流程与恢复硬件息屏

从本地 beryl Android 16 OTA `OS3.0.306.0.WOQCNXM` 的 `vendor_boot.img`
重新提取 `lib/modules/dsi_panel_o17_38_0c_0a_fhdp_vdo.ko`，与本地分析副本
逐字节一致，SHA-256 为 `d67b6606c13a616b340946b2a6df9aacd77526604d560fa4dede61c056af55ff`。
用 `llvm-objdump -dr` 和 `llvm-readelf -p .rodata.str1.1` 核对：

* `lcm_disable`（0x924）依次发 `9f a5 a5`、`28`，等 20 ms，再发 `10`，等 150 ms。
* `lcm_unprepare`（0xac4）把 reset 置 0，等 20 ms，再把 vci 置 0。
  上述为模块内的两个回调，无法从中推断 Android 每次短按都会执行完整掉电。

#108 上 Pulsar EGLFS 持有 DRM master。临时开启 DPMS 后，短按模拟输入使
`card0-DSI-1/dpms` 从 On 变 Off，CRTC active 从 1 变 0，OVL 中断在两秒内
保持 72742。唤醒后恢复 On、active=1，面板电源模式回到 `0x9f`。
但停流期间 `mtk_crtc_atomic_disable` 等待 vblank 超时，Qt 在 CRTC
关闭后仍提交 page flip，出现 EINVAL。未保留此配置。

日常使用 Pulsar 默认 `backlight`，取消 `PULSAR_OLED_BLACKOUT=1`。
原覆盖文件备份在手机 `/root/beryl-backups/oled-blackout.conf`。
该路径发送标准 `28`、`10` 和相同等待时间，唤醒发送 `11`、等 120 ms、
`29` 并恢复亮度。保留供电和扫描，不执行原厂完整 unprepare。
调试时可读 `/sys/kernel/debug/o17-panel/dcs_read` 的 `0x0a`，
读取会短暂停流，不应循环轮询。

### 唤醒与 debugfs 并发

同一轮启动 676.97 秒实体键熄屏，面板电源模式 `0x08`，持续约 135 秒
未复位。812.08 秒实体键唤醒时，调试程序看到 `bl_power=0` 立即读取
`dcs_read`，恰好在 `0x11` 与 `0x29` 之间。DSI 暂停时内核报
`START=0`、`sending dcs data 29 failed: -19`，屏幕没有亮。
因此 `bl_power` 是请求状态，不代表面板已完成切换。重新唤醒并重启
Pulsar 后恢复。停止并发读取后，848.65–851.19 和 852.82–855.05 秒
两轮实体按键均正常，用户确认可见画面。

[0045 面板互斥补丁](../kernel/patches/0045-drm-panel-o17-serialize-dcs-debug-reads.patch)
为 debugfs 读取与 backlight 更新增加同一把面板锁，覆盖唤醒等待时间。
已在准备好的内核树检查应用并在隔离目录编译面板对象，未刷入 #108。
它只保护这两条路径，不保证可与整个 DRM modeset 并发。现用内核避免
在息屏、亮屏、调光及模式切换期间读取面板。

最后经 evdev 注入短按，867.51–1003.79 秒连续休眠 136 秒，期间
27 次采样均为 `bl_power=1`，唤醒后为 0，亮度在此轮前后均为 3030。
无新 DCS 发送失败，启动 ID 和 PID 7157 不变。该轮只验证软件路径和
日志，未在唤醒时再读 DCS。多次重启 Pulsar 后初始亮度 3071 变为
3030，符合应用按整数百分比换算的损失。

## #109 完整停流与输入功率，2026-12-27

`0043` 在 DSI bridge disable 时等最后一帧 VM_DONE，随后停止 OVL 和 DSC。
之前的 `mtk_crtc_atomic_disable()` 随后仍让 OVL IRQ 完成 plane disable，
并等待一次 vblank。停流后没有下一次 IRQ。`0046` 跟踪 bridge 确实已经
停流的状态，在无 CMDQ 的直接寄存器路径同步提交 plane disable，再关闭
vblank 和资源。调试用的 DCS 暂停不设置此标志。#109 包括 0045–0047，
只更新 boot_a，沿用 KMS DTB、原 initramfs 和已修复的按键模块。

Pulsar 在 DPMS Off 前隐藏可见窗口，On 完成后再恢复这些窗口。
EGLFS 窗口隐藏时不接收 Qt 触摸，使用 FT3519 的 evdev 设备监听
`ABS_MT_TRACKING_ID`。唤醒触摸结束后释放额外的 fd。旧二进制在 #109
停流期间仍有 page flip EINVAL，更新后重复 8 轮注入测试（按键、
触摸各唤醒 4 次），亮度维持 3071，未再出现该错误或内核 vblank 超时。

测试条件为 USB 供电、Wi-Fi 已连接、Pulsar EGLFS、Docker 和后台采集运行。
暂时关闭充电，所有样本的 IBAT 为 2 mA，结束后回读 charge_enable=1。
每轮切换后静置 4 秒，约每 1.15 秒读取一次 MT6375。按亮屏、DPMS、
面板休眠、面板休眠、DPMS 的顺序测试。

| 状态 | 样本 | 平均 USB 输入 | 中位数 | 各轮平均 |
|---|---:|---:|---:|---|
| 亮屏，3071/4095 | 14 | 1.429 W | 1.267 W | 1.429 W |
| backlight，面板休眠 | 40 | 0.863 W | 0.837 W | 0.855 / 0.871 W |
| DPMS，停流 | 40 | 0.621 W | 0.595 W | 0.606 / 0.637 W |

两轮停流的 OVL 和 GPU IRQ 增量均为 0。CRTC active=0，bl_power=4，
reset、vci、led-en 为低，MIPI TX PLL 的时钟引用归零。面板休眠时
OVL 两轮分别增长 2794 和 2791。停流平均少 0.242 W（约 28%）。

`tools/beryl-screen-power.py` 可只读复测。以上为短时间 USB 输入测量，
未覆盖电池供电、长时间待机或同条件原厂 Android。DISP 和 MM_INFRA
在 genpd 仍为 on，部分时钟是 fixed-clock，引用归零不能证明物理门控。
按键仍靠 PMIF 轮询，未启用整机 suspend。

### 唤醒手势隔离

初版只增加第二个 evdev 读取者，Qt 仍会收到唤醒触摸，导致卡片变化。
最终版在 DPMS 息屏前用 `EVIOCGRAB` 独占 FT3519，首个新触点触发
亮屏。用 `EVIOCGMTSLOTS` 确认所有手指离开后再释放。实体键亮屏且没有
在按的触点时立即释放。独立 evdev 读取者在双指唤醒、移动、依次抬起期间
收到 0 个事件，下次点击收到 6 个事件。用户确认第一次触摸只亮屏。

手机上使用 `/etc/systemd/system/pulsar.service.d/dpms.conf` 和
`/var/lib/pulsar/.config/Pulsar/Display.ini`，后者在 `[display]` 下设
`screenOffMethod=dpms`。Pulsar 仓库的 `packaging/beryl/dpms.conf.example`
提供环境配置。回退时移除 DPMS 覆盖文件，重新加载 systemd 并重启
Pulsar，可恢复面板休眠。旧程序备份在手机 `/root/beryl-backups/pulsar-before-dpms`。

### Wi-Fi 省电联动

在同一次约 139 秒的 DPMS 息屏中，按关闭、开启、开启、关闭的顺序
切换 wlan0 power_save，每段 26 个样本。复用上述 USB 条件，充电暂时关闭。
全程 OVL 和 GPU IRQ 计数保持 49091 和 276725，四段末尾 wlan0 均为 up。
低延迟模式两段均值 0.617 / 0.596 W，合计平均 0.606 W；省电模式两段
均值 0.337 / 0.342 W，合计平均 0.340 W，中位数 0.332 W。
省电时从 Mac 到手机 Wi-Fi 地址的 4 次 ping 均有响应，约 29–94 ms。
样本不足以说明长时间网络稳定性。

`beryl-wifi-screen.service` 已启用，独立于 Pulsar。每秒检查一次
DRM DPMS、面板 bl_power 和 wlan0 链路。DPMS Off 或背光休眠且已连接时通过 iw 开启省电，
息屏期间每 30 秒复查。只恢复自己开启的省电设置。亮屏、断链或服务
停止后释放，保留 NetworkManager 原有的低延迟默认值。如要一直保持
低延迟，可执行 `systemctl disable --now beryl-wifi-screen.service`。

联动服务实测为息屏开启省电、停服务关闭、息屏重启服务后开启、
触摸亮屏后关闭。最终安装版本连续 22 个息屏样本平均 0.327 W，
中位数 0.317 W，OVL 和 GPU IRQ 增量均为 0。已恢复充电。#109 本轮
没有 vblank 等待超时，最终 Pulsar 进程没有 page flip 错误。

#110 复测使用系统 Python 模块 `beryl_display` 统一识别 DPMS、背光休眠、亮屏和未知状态。
软件纯黑帧没有关停面板，继续采用亮屏策略。每秒读取 sysfs 时不再派生 sleep 进程。
USB 连接下向 PMIC 输入设备注入短按，依次观察到 On/0/off、Off/4/on 和 On/0/off
（DPMS、bl_power、Wi-Fi power_save）。充电保持开启，没有重测上述绝对功耗。

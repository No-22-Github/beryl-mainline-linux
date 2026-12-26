# Beryl 长时间熄屏复位排查

2026-12-27，内核 #108，KMS route 2 DSC，Pulsar EGLFS，USB 供电。设备目前保留应用层纯黑模式。不要用长时间写入 `bl_power=1` 作为日常熄屏操作。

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

# mt6685_rtc

Minimal out-of-tree RTC driver for the MT6685 PMIC on beryl (MT6855,
mainline 7.4.0-rc6).  It provides `read_time` / `set_time` only; alarms,
power-off alarms and EOSC calibration are not implemented.

Mainline has no MT6855 SPMI controller, so the MT6685 RTC register block is
reached through the AP PMIF SWINF2 byte channel at `0x1c804000`, via the
shared `beryl_pmif` module (`drivers/beryl_pmif/`).  That module owns the
single ioremap and the single channel spinlock used by all four PMIF users
(`mt6685_rtc`, `mt6363_keys`, `mt6369_vtp`, `wmt_drv`).  This driver no longer
maps the PMIF itself and has no dependency on `wmt_drv`: the rootfs softdep
only orders it against the arbiter:

    softdep mt6685_rtc pre: beryl_pmif

A module-local mutex (`rtc_lock`) still serialises this driver's own multi-step
mclk / BBPU-reload / WRTGR-trigger sequences; it is not a PMIF bus lock.

## Register facts

| Item | Value |
| --- | --- |
| SPMI slave ID | 9 (`MT6685_SID`) |
| RTC block base | `0x580` |
| BBPU | `0x588` (key `0x4300`, `PWREN` bit 0, `RELOAD` bit 5) |
| TC_SEC..TC_YEA | `0x592` .. `0x59e`, 8-bit, 2-byte stride (L/H pairs) |
| WRTGR | `0x5c2` (write trigger, writes `1`) |
| Write-protect | `TOP_DIG_WPK` `0x3a8` = `0x15`, `TOP_DIG_WPK_H` `0x3a9` = `0x63` |
| RTC mclk gate | `SCK_TOP_CKPDN_CON0_L_SET/CLR` `0x515`/`0x516`, bit 4 |
| HW year base | 1968 (downstream `rtc-mt6685.c` convention) |

Register layout and the read/set protocol come from MediaTek's downstream
`drivers/rtc/rtc-mt6685.c`.

## Build and load

`beryl_pmif` must be built first: the script refuses to start without
`prebuilt/modules/beryl_pmif.symvers`.

```sh
scripts/build_beryl_pmif.sh          # once -> prebuilt/modules/beryl_pmif.symvers
scripts/build_rtc_module.sh          # -> prebuilt/modules/mt6685_rtc.ko
modprobe mt6685_rtc                  # honours the beryl_pmif softdep
```

The module registers platform device/driver `mt6685-rtc` itself, so no DTB
change is needed.  It is loaded at boot by
`/etc/modules-load.d/beryl-rtc.conf`.

## Test

```sh
dmesg | grep -i mt6685
cat /sys/class/rtc/rtc0/date /sys/class/rtc/rtc0/time
busybox hwclock -u -r
```

Unload:

```sh
rmmod mt6685_rtc
```

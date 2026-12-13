# mt6369_vtp

Minimal out-of-tree regulator driver for the MT6369 **VTP** LDO on beryl
(MT6855, mainline 7.4.0-rc6).  VTP is the 3.0 V analogue rail of the
FocalTech FT3519T touch controller (`vtouch-supply`).

Mainline has no MT6855 SPMI controller and no MT6369 MFD/regulator driver.
This module therefore drives the PMIC over the AP PMIF SWINF2 byte channel at
`0x1c804000` through the shared `beryl_pmif` module (`drivers/beryl_pmif/`).
That module owns the single ioremap and the single channel spinlock used by
all four PMIF users (`mt6369_vtp`, `mt6363_keys`, `mt6685_rtc`, `wmt_drv`).
No regmap, no SPMI framework, and no dependency on the Wi-Fi stack.

## Register facts

| Item | Value |
| --- | --- |
| SPMI slave ID | 5 (`second_pmic@5 { reg = <5 0>; }` in the live DT) |
| VTP enable | `0x1c15` bit 0 |
| VTP low-power | `0x1c15` bit 1 (not managed by this driver) |
| VTP voltage select | `0x1da5` bits [3:0] |
| VTP calibration | `0x1da4` bits [3:0] (factory, never touched) |
| PMIF | base `0x1c804000`, SWINF2: ACC `0x880`, WDATA `0x884`, RDATA `0x894`, VLD_CLR `0x8a4`, STA `0x8a8` |

Voltage table (selector = index), from the vendor
`drivers/regulator/mt6369-regulator.c`:

```
0 1.2  1 1.3  2 1.5  3 1.7  4 1.8  5 2.0  6 2.5  7 2.6
8 2.7  9 2.8 10 2.9 11 3.0 12 3.1 13 3.3 14 3.4 15 3.5  V
```

## Behaviour

- `enable`: read `0x1da5`; if the rail is not already at 3.0 V (vsel `0x0b`),
  read-modify-write the low nibble (upper bits preserved), then set bit 0 of
  `0x1c15`, then wait 1 ms (vendor ramp delay 680 us).
- `is_enabled`: bit 0 of `0x1c15`.
- `disable`: clear bit 0 of `0x1c15` (low-power bit untouched).
- `get_voltage_sel` / `set_voltage_sel` / `list_voltage`: table above,
  `vsel` = selector, `0x1da5[3:0]`.
- Writes are read back and retried because the PMIF channel is shared with
  the key poller, the RTC and `wmt_drv`; `beryl_pmif` serialises the byte
  transactions, but a transient bus timeout still deserves a retry.

## DT

```dts
&{/} {
	mt6369_vtp_reg: regulator-vtp {
		compatible = "mediatek,mt6369-vtp";
		regulator-name = "vtp";
		regulator-min-microvolt = <3000000>;
		regulator-max-microvolt = <3000000>;
		regulator-always-on;
	};
};

&i2c0 {
	focaltech@38 {
		vtouch-supply = <&mt6369_vtp_reg>;
	};
};
```

`regulator-always-on` matches the vendor DT and keeps the rail enabled even if
the touch driver probes before this module registers (the driver currently
swallows `-EPROBE_DEFER`).

## Build and load

```sh
scripts/build_beryl_pmif.sh          # once -> prebuilt/modules/beryl_pmif.symvers
scripts/build_mt6369_vtp.sh          # -> prebuilt/modules/mt6369_vtp.ko
modprobe mt6369_vtp                  # honours the beryl_pmif softdep
```

## Test

```sh
dmesg | grep -i mt6369_vtp
grep -A4 vtp /sys/kernel/debug/regulator/regulator_summary
i2cdetect -y 0                       # 0x38 = FT3519T, VTP must be on
evtest                               # "FocalTech FT3519 Touchscreen"
```

Debug parameter: `/sys/module/mt6369_vtp/parameters/debug` (log every
enable/disable/voltage change and PMIF failure).

Do not `rmmod` while the touch driver holds the supply.

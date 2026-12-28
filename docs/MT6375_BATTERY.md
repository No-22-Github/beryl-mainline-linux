# MT6375 battery / charger (beryl)

The driver is **in-tree** since 2026-12-11:
`kernel/patches/0025-power-supply-mt6375-beryl-battery.patch` adds
`drivers/power/supply/mt6375_beryl.c`; `CONFIG_BATTERY_MT6375_BERYL=y` builds
it in. `kernel/patches/0040-mt6375-pmu-shared-lock.patch` adds the shared
`mt6375_pmu` layer used by both this driver and the TCPC driver. There is no
module, no `modules-load.d` entry and no separate build step any more.

It provides:

| Interface | Purpose |
| --- | --- |
| `/sys/class/power_supply/battery` | `status`, `capacity`, `charge_counter`, `voltage_now`, `current_now`, `temp`, `online`, `present`, `health`, `technology` |
| `/sys/devices/platform/mt6375-battery/charge_enable` | switch-style charge control: `0` = stop charging, `1` = resume |

## USB input power (patch 0047)

Read `/sys/class/power_supply/battery/device/input_power_uw` for the product of
CHGVIN in mV and IBUS in mA. Both samples come from the same ADC sweep,
cached for one second. A timeout or failed conversion on either channel
returns an error. The measurement includes charging and conversion losses.
Compare modes under the same USB and charging conditions. The helper below
only reads state and reports the change in scanout and GPU interrupt counts.

```sh
ssh root@172.16.42.1 python3 - -n 20 < tools/beryl-screen-power.py
```

## Charging status (patch 0044)

On kernel #107 the reported status alternated between `Charging` and `Full`
as the IBAT ADC crossed 20 mA while VBAT stayed at 4361 mV and both
`online` and `charge_enable` stayed at 1. A single ADC step is 2.5 mA.
Below 4250 mV the same threshold selected `Not charging` instead of `Full`.

Patch 0044 keeps the existing external-power check (VBUS above 4000 mV).
With external power present, it reads `F_IC_STAT` (PMU slave 0x34,
offset 0x34, bits 3:0) and `CHG_EN` under the shared lock, following the
[beryl vendor charger state mapping](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/beryl-u-oss/drivers/power/supply/mt6375-charger.c#L817-L866).

| Hardware state | Battery status |
| --- | --- |
| External power absent or OTG (15) | Discharging |
| 0–6, including EOC and background charging | Charging if enabled, otherwise Not charging. See the 0050 exception for EOC below. |
| DONE (7) | Full |
| FAULT (8) | Not charging |
| Reserved state or failed status/enable read | Unknown |

This change only affects reporting. It leaves charging limits, termination,
the charge switch, OTG controls and the capacity estimator alone.
A displayed capacity of 100% can therefore coexist with `Charging`.
For a read-only check after boot, compare `status`, `online`, `current_now`,
`voltage_now` and `charge_enable` at intervals longer than the one-second
ADC cache. Verify both VBUS removal and reconnection. On 2026-12-26, kernel #108 booted on beryl and the boot image readback matched.
Across 120 samples at 1.1 s intervals, all 113 online readings reported
Charging (including 5 and 17 mA). All seven offline readings reported
Discharging during the cable test. Reconnection restored Charging. A real
DONE or FAULT transition was not observed. Those mappings were tested with
simulated register reads.

## Shared 0x34 arbitration (patch 0040)

The Type-C TCPC driver (`tcpci_mt6375.c`, bound at `0x4e`) also touches the
PMU/charger block at `0x34`: it acks the PMU interrupt bank and toggles the
OTG boost. The I2C core only serialises single transfers, so the two drivers'
read-modify-write sequences could clobber each other. `mt6375_pmu.c`
(`CONFIG_MT6375_PMU=y`, selected by both drivers) owns one global mutex:

- `mt6375_pmu_read/write/update_bits()` for single operations;
- `mt6375_pmu_lock_bus()/unlock_bus()` plus the `*_locked` variants to keep a
  multi-transfer sequence atomic.

Three sequences rely on this:

1. `charge_enable_store()` uses `mt6375_pmu_update_bits(0x20, CHG_TOP1_EN)`, so
   it cannot overwrite the OTG enable bit in the same register.
2. `mt6375_otg_set_boost()` holds the bus lock across the whole
   `TM_PAS_CODE1 = 0x69` unlock window (four bias-register updates) and the
   `0x00` relock; no ADC transaction can be inserted while unlocked.
3. `mt6375_adc_raw()` holds the lock across trigger → poll → result read, so
   another `0x34` access cannot retrigger the one-shot ADC and return the wrong
   channel.

No DT change is involved; both drivers remain built-in. The proper long-term
replacement is still an MT6375 MFD + standard i2c child drivers (see
`docs/TECH_DEBT.md`).

## Hardware background

MT6375 is a multi-die package that shows up as **six different i2c slave
addresses on the same bus**:

| Slave | Die | Used for |
| --- | --- | --- |
| `0x34` | PMU | charger + ADC (this driver) |
| `0x1a` | BM | fuel gauge |
| `0x4e` | TCPC | USB Type-C PD |
| `0x4a` / `0x64` | HK1 / HK2 | housekeeping |
| `0x3f` | TM | temperature |

A "16-bit register address" is really `(bank = addr >> 8)` selecting the slave
plus an 8-bit register offset — that is why the vendor regmap splits the address
byte-wise (`MT6375_REGADDR_SIZE == 2`, `_reg[0]` → i2c client, `_reg[1]` → reg).

The chip hangs off `i2c@11b20000` (aliased `i2c5`) in the stock device tree.

### Why the generic i2c path does not just work

Two mainline gaps had to be filled:

1. **No MT6855 clock driver.** `main`/`dma` clocks referenced by the DT node never
   resolve, so `i2c-mt65xx` deferred forever. Fixed by
   [`kernel/patches/0002-i2c-mt65xx-mt6855-support.patch`](../kernel/patches/0002-i2c-mt65xx-mt6855-support.patch):
   match `mediatek,mt6983-i2c` with the `mt8188` register layout and fall back to
   a fixed 26 MHz source when the clocks are missing.
2. **`fw_devlink` dependency cycle.** The DT node has children (`auxadc`,
   `mtk-gauge`) that reference the parent, and a spurious supplier link to
   `usb-phy@11e40000`; an i2c client ends up parked with `waiting_for_supplier`.
   The driver therefore grabs the adapter of `i2c@11b20000` directly and issues
   transfers itself — no `i2c_client` binding. `fw_devlink=permissive` in the
   vendor_boot cmdline additionally avoids the 10 s deferred-probe stall, so the
   battery appears ~0.5 s after boot.

## Register notes

Charger control lives in the PMU bank (`0x34`):

* `CHG_TOP1` (`0x20`) bit 0 = `CHG_EN` — the charge switch used by this driver.
* `CHG_WDT` (`0x2a`) — the phone's bootloader already leaves the charge watchdog
  **disabled** (`WDT_EN = 0`), so charging is not cut off after a timeout.

ADC (one-shot conversion):

1. write `ADC_CFG3` (`0xa6`) = `channel << 4` to start a conversion,
2. poll until the top nibble clears,
3. read the big-endian 16-bit result at `0x1aa + (channel - 1) * 2`
   (`VBATMON` is the special case at `0x19c`).

| Channel | Signal | LSB |
| --- | --- | --- |
| 1 | `CHGVIN` (VBUS) | 6.25 mV |
| 3 | `VSYS` | 1.25 mV |
| 4 | `VBAT` | 1.25 mV |
| 5 | `IBUS` | 2.5 mA |
| 6 | `IBAT` | 2.5 mA |
| 8 | `TEMPJC` | 1 °C, offset −56 |

## GM30-style tracking (0049, kernel #111)

The built-in driver reads the live DT's battery0_profile_t1 for battery ID 0.
At boot it compensates terminal voltage for signed current and interpolates
the 100-point 25 °C curve (5122 mAh). TEMPJC measures die temperature.
The actual pack temperature and age remain unknown.

BM slave 0x1a requires a snapshot. Set PRE in 0x70, wait for 0x6f bit 7,
read little-endian CAR and current at 0x78 and 0xe7, then clear PRE,
pulse CLEAR and wait for bit 7 to drop. Direct unlocked reads on this
phone returned stale values. The signed charge_counter is cumulative µAh
relative to the hardware origin and may be negative. Use differences
within a boot. The scale is 85 nAh/count times the DT tune factor 1.01.
Positive current_now means net charging, even when online and charger
status alone cannot determine the direction.

The driver samples every 30 seconds and on demand with a one-second cache.
It integrates CAR differences across wrap, rejects implausible steps,
and limits display changes to one point per 20 seconds of elapsed time.
After five minutes below 80 mA unplugged it can correct by 0.1 point.
Charger DONE above 4.3 V anchors full. At or below 3.3 V while discharging,
the low-voltage indication takes priority. Before a valid snapshot the old
voltage table remains available. Later snapshot errors hold capacity and
suppress charge_counter until recovery.

This is an independent subset of the vendor algorithm. No Android daemon,
RTC writes, learned capacity or persistent UI SOC. Boot under load can bias
the initial estimate. See [research notes](BATTERY_SOC_RESEARCH.md).

## Full at the configured limit (0050, kernel #112)

On #111, 491 consecutive minute samples showed Charging. Over the last
hour VBAT stayed at 4360–4362 mV and CAR gained only 1.53 mAh. The
charger remained in EOC (5) when checked. PMU 0x25 read 0x2d (4350 mV
using 3900 + 10 × bits 6:0), 0x28 read 0x20 (TE bit 1 clear, IEOC
150 mA). Waiting exclusively for DONE left the estimator at 90%.

The vendor DT specifies 4530 mV, 300 mA and te_en for the charger.
The Xiaomi normal CV table lists 4480/4470/4460/4440 mV by cycle count.
The actual Android setting depends on the charging mode, thermal policy
and pack data. The verified fast-charge software path also checks UI SOC,
voltage and current for multiple passes before disabling charging. The
stock 25 °C discharge curve's first point is not a charger setting.

* [Charger registers and ranges](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/beryl-u-oss/drivers/power/supply/mt6375-charger.c#L366-L431)
* [Xiaomi full detection](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/beryl-u-oss/drivers/power/supply/mtk_charger.c#L3149-L3267)
* [CV selection](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/beryl-u-oss/drivers/power/supply/mtk_basic_charger.c#L83-L103)

Patch 0050 preserves DONE. Its additional software reference requires
online, charging enabled, EOC, TE clear, a programmed CV of 4300–4530 mV,
VBAT at least 4300 mV within 25 mV of CV, and absolute BM current at
most 80 mA. Over at least 120 seconds the absolute net mean current from
CAR must be at most 40 mA. A gap over 45 seconds, invalid measurement,
CV change or loss of the qualifying state restarts observation. The
thresholds are local reporting heuristics. No charger configuration is
written. Full denotes the operating limit for this session and does not
prove hardware termination, usable mAh or equivalence to Android runtime.

The display advances at most one point per update at least 20 seconds
apart during normal tracking. The low-voltage guard remains independent.

## Automatic full-charge recording

The Debian overlay enables `beryl-battery-log.timer`. It starts a read-only
oneshot 30 seconds after boot, then roughly once per minute while awake.
It requires neither SSH nor a USB data connection. There is no wake alarm.
The timer records the standard power_supply uevent to UTC daily CSV files
in `/var/lib/beryl-battery/` and keeps the most recent 60 daily files.

The logger consumes the kernel Full status with external power, valid
CAR and at least 4.30 V. This covers DONE and qualified EOC on #112.
A displayed 100% alone is insufficient.
The first qualifying sample the timer observes in a full interval writes
`last-full` atomically with UTC time, boot ID, voltage and counter. A brief
DONE between samples can be missed by the logger. Compare the timestamp
with the current session before using it. Only compare CAR values within
one boot and across uninterrupted counter operation.

```bash
systemctl list-timers beryl-battery-log.timer
tail -n 3 /var/lib/beryl-battery/$(date -u +%F).csv
cat /var/lib/beryl-battery/last-full
```

The service never writes charger settings or restores SOC from disk.
A full reference corrects the current boot's estimate. It cannot measure
usable capacity or battery aging on its own.

## Verify

```bash
cat /sys/class/power_supply/battery/{status,capacity,charge_counter,voltage_now,current_now,temp}
lsmod | grep mt6375          # must be empty: the driver is built in
# stop charging
echo 0 > /sys/devices/platform/mt6375-battery/charge_enable
# resume
echo 1 > /sys/devices/platform/mt6375-battery/charge_enable
```

Measured on hardware: `4360 mV / ~30 mA / 23 °C`, `CHG_EN` toggling dropped
`IBAT` from ~25 mA to ~2 mA within 2 s.

## Rebuild / update the driver

Edit the source inside the patch series (not the Docker volume), then:

```bash
scripts/prepare_kernel_tree.sh   # re-applies the current patch series as local commits
scripts/build_kernel.sh          # -> prebuilt/boot-mainline.img
fastboot flash boot_a prebuilt/boot-mainline.img
```

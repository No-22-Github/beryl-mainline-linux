# MT6375 battery / charger (beryl)

The driver is **in-tree** since 2026-12-11:
`kernel/patches/0025-power-supply-mt6375-beryl-battery.patch` adds
`drivers/power/supply/mt6375_beryl.c`; `CONFIG_BATTERY_MT6375_BERYL=y` builds
it in. There is no module, no `modules-load.d` entry and no separate build
step any more.

It provides:

| Interface | Purpose |
| --- | --- |
| `/sys/class/power_supply/battery` | `status`, `capacity`, `voltage_now`, `current_now`, `temp`, `online`, `present`, `health`, `technology` |
| `/sys/devices/platform/mt6375-battery/charge_enable` | switch-style charge control: `0` = stop charging, `1` = resume |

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

## Known limitation: capacity is voltage-derived

`capacity` comes from a single-cell Li-ion open-circuit-voltage table
(3.45 V → 0 %, 4.30 V → 100 %), **not** from the BM fuel gauge. Consequences:

* while the phone sits on USB at the CV voltage it will read ~100 %;
* error is a few percent versus a real coulomb-counting gauge.

Running the real MTK gauge would need the gauge firmware/algorithm
(`mtk_battery_algo` + NVRAM calibration) which is a much larger port; the OCV
estimate was chosen deliberately for a first usable result. See
[`BATTERY_SOC_RESEARCH.md`](BATTERY_SOC_RESEARCH.md) for the full research.

## Verify

```bash
cat /sys/class/power_supply/battery/{status,capacity,voltage_now,current_now,temp}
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
scripts/prepare_kernel_tree.sh   # re-applies 0001–0039 as local commits
scripts/build_kernel.sh          # -> prebuilt/boot-mainline.img
fastboot flash boot_a prebuilt/boot-mainline.img
```

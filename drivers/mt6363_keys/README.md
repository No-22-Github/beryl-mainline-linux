# mt6363_keys

Minimal out-of-tree driver for the two MT6363 PMIC keys on beryl (MT6855,
mainline 7.4.0-rc6):

| Key | MT6363 TOPSTATUS bit (active low) | Linux keycode |
| --- | --- | --- |
| Power | bit 1 (`PWRKEY_DEB`) | 116 `KEY_POWER` |
| Volume-up | bit 3 (`HOMEKEY_DEB`) | 115 `KEY_VOLUMEUP` |

`KEY_VOLUMEDOWN` (114) is reported by the AP keypad block (`mtk-kpd`) and is
intentionally not handled here.

The driver polls `TOPSTATUS` (register `0x1e`, SPMI slave ID 4) over the AP
PMIF SWINF2 channel every 25 ms, debounces over 2 samples and reports through
evdev. Beryl boots with both power interrupts enabled (`0x90f = 0x09`).
Reading the level does not acknowledge them. On each raw power transition
and at the first poll, the driver reads `PSC_TOP_INT_STATUS0` (`0x91b`) and
writes back only the pending power bits (0 for press, 3 for release).
This register is write-one-to-clear. Never use a read-modify-write helper
here. An idle check once per second catches missed taps and retries failed
transfers. The driver leaves interrupt enables and long-press reset settings
alone. See [the physical key tests](../../docs/BERYL_SCREEN_RESET.md).

PMIF access goes through the shared `beryl_pmif` module
(`drivers/beryl_pmif/`), which owns the single ioremap of `0x1c804000` and the
single channel spinlock; all four users (`mt6363_keys`, `mt6369_vtp`,
`mt6685_rtc`, `wmt_drv`) call its exported helpers.  There is therefore no
dependency on the Wi-Fi stack: `wmt_drv` no longer has to be loaded first, and
this driver keeps working even if Wi-Fi is unloaded or never loaded.  The
rootfs softdep expresses the real dependency:

    softdep mt6363_keys pre: beryl_pmif

Why polling: MT6363 does expose PSC key interrupts (hwirq 48/49 press,
51/52 release) through its interrupt controller, but mainline has no MT6363
MFD/SPMI driver yet, so those lines cannot be requested.

Build (arm64 Docker kbuild, same pattern as the other out-of-tree modules).
`beryl_pmif` must be built first: the script refuses to start without
`prebuilt/modules/beryl_pmif.symvers`.

    scripts/build_beryl_pmif.sh
    scripts/build_mt6363_keys.sh

Load:

    modprobe mt6363_keys            # honours the softdep
    # or: insmod /lib/modules/$(uname -r)/extra/mt6363_keys.ko
    evtest /dev/input/eventX        # "mt6363-pmic-keys", codes 115 and 116

Debug parameters (sysfs, `/sys/module/mt6363_keys/parameters/`):

- `poll_ms` (25), `debounce` (2), `debug` (0)
- `pwrkey_bit` (1), `homekey_bit` (3) — set `homekey_bit=4` to test
  `HOMEKEY2_DEB` if volume-up turns out to be wired to the second home pin
- `last_status`, `busy_count`, `error_count` (read-only)

Unload:

    rmmod mt6363_keys

No DTB or rootfs change is required to test it.

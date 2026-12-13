# beryl SCP sensor transport (`beryl_scp_transport.ko`)

Out-of-tree transport that brings up the MediaTek SCP mbox/IPI path on the
Redmi Note 14 5G (MT6855, "beryl") mainline tree, so the sensorhub stack can
attach to the LK-preloaded signed `scp.img`.

Built by `scripts/build_scp_transport.sh` into `prebuilt/modules/` (alongside
`beryl_scp_transport.symvers`, consumed by `scripts/build_sensorhub.sh`) and
auto-loaded at boot via `rootfs/debian13/etc/modules-load.d/beryl-sensors.conf`
and `etc/modprobe.d/beryl-sensors.conf`.

```sh
scripts/build_scp_transport.sh
scripts/build_sensorhub.sh
```

Loading the module does four things:

1. binds the `mediatek,scp` platform device and maps SRAM/CFG/core/mbox regs;
2. parses the DT mbox tables and registers the `scp_ipidev` IPI device;
3. releases core A through the secure SMC `0xc2000528 / op 3`
   (`MTK_TINYSYS_SCP_KERNEL_OP_RESET_RELEASE`) **only if
   `CORE0_SW_RSTN_CLR` bit 0 is clear** — an already manually released core is
   left untouched and only its READY IPI is consumed;
4. registers `platform_device_register_simple("mtk-scp-sensorhub", -1, ...)`.
   The sensorhub driver must match this device name; beryl has no DT child node.

## Source layout

- `include/` — ported public headers (`mtk-mbox.h`, `mtk_tinysys_ipi.h`,
  `scp*.h`, `scp_reg.h`, ...).  Dashes and underscores are both accepted for
  every DT property.
- `transport/` — composite module sources.  `mtk-mbox.c` and
  `mtk_tinysys_ipi.c` come from the public MT6895 tree; the IPI send path calls
  `mtk_mbox_write()` (direct mode, matching vendor `mtk_rpmsg_mbox.ko`) or
  `mtk_mbox_write_hd()` (queue mode), followed by `mb()` and
  `mtk_mbox_trigger_irq()`, because this tree has no vendor rpmsg-over-mbox
  transport.

## DT differences handled

beryl's live DT uses dash names while the public MT6895 port reads
underscore/camel names.  The helper accepts both:

| beryl live DT | public port name |
| --- | --- |
| `scp-sram-size` | `scp_sramSize` |
| `core-0` | `core_0` |
| `scp-hwvoter` | `scp_hwvoter` |
| `core-nums` | `core_nums` |
| `mbox-count` | `mbox_count` |
| `send-table` / `recv-table` | `send_table` / `recv_table` |
| `scp-mem-key` / `scp-mem-tbl` | `scp_mem_key` / `scp_mem_tbl` |
| `secure-dump` / `secure-dump-size` | `secure_dump` / `secure_dump_size` |
| `scp-feature-tbl` | `scp_feature_tbl` |
| `legacy-table` | `legacy_table` |

The live node has `mbox-count = 4`; sensor IPIs are on **mbox3**
(`0x1d`/`0x1e` control, `0x1f`/`0x20` notify) and the ready IPI
(`IPI_IN_SCP_READY_1`, 0x16) is on mbox1.  The IPI channel table is sized to
`max(SCP_IPI_COUNT, largest DT chan id + 1)` because beryl advertises send
chan `0x38`, larger than the public `SCP_IPI_COUNT` (43).

## Trimmed from the public port

- **DVFS / clocks / regulators / PMIC / hwvoter** (`scp_dvfs.c` and
  `scp_hwvoter_dbg.c` not compiled): beryl has no mainline providers for the
  SCP PLL/VCORE; LK's clocks stay as-is.  `SCP_DVFS_INIT_ENABLE=0`.
- **Logger** (`scp_logger.c`), **AEE / coredump / sysfs / proc** paths and
  `scp_scpctl.c`: not needed by the transport; `SCP_LOGGER_ENABLE=0`.
- **Recovery re-loader**: the firmware is signed and LK-owned; the WDT IRQ
  handler only acknowledges and logs.  `SCP_RECOVERY_SUPPORT=0`.
  `scp_wdt_reset()` is still exported (secure SMC `WDT_SET`) for the
  sensorhub rescue path.
- **EMI MPU** (`set_scp_mpu()` is a no-op): no mainline EMI driver.
- `BUG_ON()` calls in the mbox ISR were converted to logged drops so an
  unexpected/stray pin cannot panic the device.

## Reserved memory

`scp_share` (`mediatek,reserve-memory-scp_share`, live at
`0x8f000000`/`0x7a0000`) is looked up with `of_find_compatible_node()` +
`of_reserved_mem_lookup()` (the injected mblock nodes are not visible to a
`RESERVEDMEM_OF_DECLARE` init in a module).  Slices are laid out strictly
from `scp-mem-tbl` order.  The `secure-dump-size` override for slice 0 is
deliberately **not** applied: the sensorhub/firmware ring offsets
(`0xca700` for the trans ring, `0x57d700` for sensor_list) match the table
layout with slice 0 at size 0.  A failed lookup logs loudly but does not fail
probe, so mbox/IPI attach is still possible.

`scp_share` reading all `0xff` before the sensorhub SHARE_MEMORY handshake is
normal and is not treated as an error.

## Integration notes (found while cross-building the sensorhub module)

These are outside the transport's own source and were left untouched:

- `/src/linux/Module.symvers` in the Docker volume was stale (2025-12-09) after
  the IIO-enabled kernel rebuild.  It lacks `devm_iio_triggered_buffer_setup_ext`
  (the symbol is present in `vmlinux`), so the sensorhub module's modpost fails
  until the kernel tree's `Module.symvers` is regenerated.
- Once that symbol is visible, modpost also requires the IIO consumer module to
  declare the symbol namespace: `MODULE_IMPORT_NS("IIO");`.
- With those two fixed, `beryl_sensorhub.ko` links against this transport and
  its `depends:` is `beryl_scp_transport`; all its transport imports resolve
  (`scp_ipidev`, `mtk_ipi_register/send/unregister`,
  `scp_[un]register_notify`, `scp_get_reserve_mem_*`,
  `scp_[de]register_sensor`, `scp_wdt_reset`).

## Verified build

```
scripts/build_scp_transport.sh
license:  GPL v2
depends:
vermagic: 7.4.0-rc6-beryl SMP preempt mod_unload aarch64
```

Zero compiler warnings.  The build script uses a unique scratch directory per
run because recreating the same macOS bind-mount path right after `rm -rf`
made Kbuild fail with `cannot create ...mod: Directory nonexistent`.

## Notes for the sensorhub side

- `scp_A_register_notify()` replays `SCP_EVENT_READY` to a late registrant,
  so a sensorhub module loaded after the transport still gets the event.
- The READY receive handlers are registered before the mbox IRQs are
  requested, so a READY IPI already pending after a manual release is not
  dropped.  The same mbox1 IRQ status also carries a logger channel
  (`chan 0x15`, irq bit 10) with no buffer registered; the mbox ISR drops it
  instead of hitting the vendor `BUG_ON`.
- Do not `rmmod` while a sensorhub module is loaded; exported-symbol
  references keep the transport's module refcount busy anyway.


# beryl_pmif — AP PMIF SWINF2 共享仲裁层

主线 7.4 没有 MT6855 SPMI 控制器，四个树外模块（`wmt_drv`、`mt6363_keys`、
`mt6369_vtp`、`mt6685_rtc`）都要通过 AP PMIF `0x1c804000` 的 SWINF2 字节通道
访问 PMIC。之前每个模块各自 `ioremap` 并各持一把私有锁，存在
“检查 IDLE → 另一个 CPU 也检查 IDLE → 双方都写 ACC”的硬件状态机竞态。

本模块持有 **SWINF2 窗口唯一的 ioremap 和唯一的全局 spinlock**，所有事务串行化；
读/写完成后等待 FSM 回到 IDLE 才释放锁（写后先 `udelay(10)`，采用
`mt6369_vtp` 已验证最稳的时序）。

## API

头文件 `drivers/compat_inc/beryl_pmif.h`：

```c
int beryl_pmif_read8(u8 sid, u16 addr, u8 *val);
int beryl_pmif_write8(u8 sid, u16 addr, u8 val);
int beryl_pmif_update_bits(u8 sid, u16 addr, u8 mask, u8 val);
```

`update_bits` 在同一个锁持有期内完成 read → modify → write。三个接口都用
`spin_lock_irqsave()`，因此既能从进程上下文（RTC/按键轮询）调用，也能从
`wmt_drv` 的非睡眠上下文调用。

## 加载顺序

`beryl_pmif.ko` 必须先构建并安装，因为其他模块的 `Module.symvers` 依赖它：

```sh
scripts/build_beryl_pmif.sh
scripts/build_wifi_modules.sh
scripts/build_rtc_module.sh
scripts/build_mt6363_keys.sh
scripts/build_mt6369_vtp.sh
```

rootfs 里由 `modules-load.d/beryl-pmif.conf` 先加载；`depmod` 也会根据导出符号
生成顺序，三个叶子模块另有 `MODULE_SOFTDEP("pre: beryl_pmif")`。
`/etc/modprobe.d/` 不再有 `pre: wmt_drv`。

## 边界

- `wmt_drv` 仍会短暂 `ioremap` PMIF_SPMI_M 的 `0x000–0x1ff` 窗口来置中断/仲裁
  使能位；该范围与 SWINF2（`0x880–0x8a8`）不重叠，且不是字节事务，所以不在本
  模块锁内。若未来接入真正的 `spmi-mtk-pmif`，这段也应迁走。
- 这是过渡桥，不是上游方案。退出条件：`spmi-mtk-pmif` 增加 MT6855
  compatible，并接通 MT6363 MFD/regulator；之后删除本模块和所有
  `softdep ... pre: beryl_pmif`。详见 `docs/TECH_DEBT.md`。

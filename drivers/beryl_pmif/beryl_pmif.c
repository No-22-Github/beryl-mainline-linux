// SPDX-License-Identifier: GPL-2.0
/*
 * Single owner for the MT6855 AP PMIF SWINF2 byte channel.
 *
 * Mainline 7.4 has no MT6855 SPMI controller, so four independent modules
 * (wmt_drv, mt6363_keys, mt6369_vtp and mt6685_rtc) used to ioremap the same
 * 0x1c804000 page and drive SWINF2 with a private lock each.  A state check
 * followed by an ACC write is not atomic against another module doing the
 * same, so two CPUs could both see IDLE and corrupt the channel FSM.
 *
 * This module owns the only ioremap of the SWINF2 window and the only lock
 * for it.  (wmt_drv still does a short-lived ioremap of the separate
 * PMIF_SPMI_M interrupt/arbitration registers at 0x000..0x1ff; that range is
 * disjoint from SWINF2 and is not part of this byte channel.)  The timing
 * follows the most conservative existing implementation (mt6369_vtp): after a write,
 * wait for the FSM to leave IDLE and come back before releasing the lock, so
 * back-to-back transactions cannot be issued while the previous frame is
 * still on the bus.
 *
 * Lock choice: spin_lock_irqsave, because wmt_drv issues accesses from
 * non-sleeping contexts while the key poller and RTC run in process context.
 * A single byte transaction takes microseconds; the bounded waits below only
 * matter when the FSM is already stuck.
 */
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/lockdep.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/spinlock.h>
#include <linux/types.h>

#include "beryl_pmif.h"

#define MT6855_PMIF_BASE		0x1c804000
#define MT6855_PMIF_SIZE		0x1000
#define PMIF_SWINF2_ACC			0x0880
#define PMIF_SWINF2_WDATA		0x0884
#define PMIF_SWINF2_RDATA		0x0894
#define PMIF_SWINF2_VLD_CLR		0x08a4
#define PMIF_SWINF2_STA			0x08a8
#define PMIF_SWINF_IDLE			0x00
#define PMIF_SWINF_WFVLDCLR			0x06
#define PMIF_GET_SWINF(x)		(((x) >> 1) & 0x7)
#define PMIF_CMD_EXT_REG_LONG		3
#define PMIF_ACC_WRITE			BIT(29)

/* 10 us per FSM poll: 2 ms to acquire the channel, 10 ms for the answer. */
#define PMIF_IDLE_TRIES			200
#define PMIF_XFER_TRIES			1000
#define PMIF_POLL_US			10

static void __iomem *pmif_base;
static DEFINE_SPINLOCK(beryl_pmif_lock);

/*
 * A valid flag left set at the start of a transaction is an orphan: every
 * legitimate read clears it before releasing this lock.  Acknowledge it so
 * the channel can return to IDLE instead of making every later access fail.
 */
static int beryl_pmif_wait_idle(void)
{
	u32 sta;
	int i;

	lockdep_assert_held(&beryl_pmif_lock);

	for (i = 0; i < PMIF_IDLE_TRIES; i++) {
		sta = readl(pmif_base + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_IDLE)
			return 0;
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
			writel(1, pmif_base + PMIF_SWINF2_VLD_CLR);
		udelay(PMIF_POLL_US);
	}

	return -ETIMEDOUT;
}

static int beryl_pmif_read8_locked(u8 sid, u16 addr, u8 *val)
{
	u32 sta;
	int i, ret;

	lockdep_assert_held(&beryl_pmif_lock);

	ret = beryl_pmif_wait_idle();
	if (ret)
		return ret;

	writel((PMIF_CMD_EXT_REG_LONG << 30) | ((u32)sid << 24) | addr,
	       pmif_base + PMIF_SWINF2_ACC);

	for (i = 0; i < PMIF_XFER_TRIES; i++) {
		sta = readl(pmif_base + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
			break;
		udelay(PMIF_POLL_US);
	}
	if (i == PMIF_XFER_TRIES) {
		/*
		 * Our own read timed out: if the answer arrived late and left
		 * the channel waiting for the AP ack, drop it, otherwise every
		 * later transaction would see a non-idle FSM.
		 */
		sta = readl(pmif_base + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
			writel(1, pmif_base + PMIF_SWINF2_VLD_CLR);
		return -ETIMEDOUT;
	}

	*val = readl(pmif_base + PMIF_SWINF2_RDATA) & 0xff;
	/* AP-side acknowledge only; the PMIC register is not written. */
	writel(1, pmif_base + PMIF_SWINF2_VLD_CLR);
	return 0;
}

static int beryl_pmif_write8_locked(u8 sid, u16 addr, u8 val)
{
	u32 sta;
	int i, ret;

	lockdep_assert_held(&beryl_pmif_lock);

	ret = beryl_pmif_wait_idle();
	if (ret)
		return ret;

	writel(val, pmif_base + PMIF_SWINF2_WDATA);
	writel((PMIF_CMD_EXT_REG_LONG << 30) | PMIF_ACC_WRITE |
	       ((u32)sid << 24) | addr, pmif_base + PMIF_SWINF2_ACC);

	/* Let the FSM leave IDLE before sampling it (it starts in IDLE). */
	udelay(PMIF_POLL_US);

	for (i = 0; i < PMIF_XFER_TRIES; i++) {
		sta = readl(pmif_base + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_IDLE)
			return 0;
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
			writel(1, pmif_base + PMIF_SWINF2_VLD_CLR);
		udelay(PMIF_POLL_US);
	}

	sta = readl(pmif_base + PMIF_SWINF2_STA);
	if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
		writel(1, pmif_base + PMIF_SWINF2_VLD_CLR);
	return -ETIMEDOUT;
}

int beryl_pmif_read8(u8 sid, u16 addr, u8 *val)
{
	unsigned long flags;
	int ret;

	if (!pmif_base)
		return -ENODEV;

	spin_lock_irqsave(&beryl_pmif_lock, flags);
	ret = beryl_pmif_read8_locked(sid, addr, val);
	spin_unlock_irqrestore(&beryl_pmif_lock, flags);

	return ret;
}
EXPORT_SYMBOL_GPL(beryl_pmif_read8);

int beryl_pmif_write8(u8 sid, u16 addr, u8 val)
{
	unsigned long flags;
	int ret;

	if (!pmif_base)
		return -ENODEV;

	spin_lock_irqsave(&beryl_pmif_lock, flags);
	ret = beryl_pmif_write8_locked(sid, addr, val);
	spin_unlock_irqrestore(&beryl_pmif_lock, flags);

	return ret;
}
EXPORT_SYMBOL_GPL(beryl_pmif_write8);

int beryl_pmif_update_bits(u8 sid, u16 addr, u8 mask, u8 val)
{
	unsigned long flags;
	u8 old, new;
	int ret;

	if (!pmif_base)
		return -ENODEV;

	spin_lock_irqsave(&beryl_pmif_lock, flags);
	ret = beryl_pmif_read8_locked(sid, addr, &old);
	if (!ret) {
		new = (old & ~mask) | (val & mask);
		if (new != old)
			ret = beryl_pmif_write8_locked(sid, addr, new);
	}
	spin_unlock_irqrestore(&beryl_pmif_lock, flags);

	return ret;
}
EXPORT_SYMBOL_GPL(beryl_pmif_update_bits);

static int __init beryl_pmif_init(void)
{
	pmif_base = ioremap(MT6855_PMIF_BASE, MT6855_PMIF_SIZE);
	if (!pmif_base)
		return -ENOMEM;

	pr_info("beryl_pmif: AP PMIF SWINF2 at 0x%08x, shared lock ready\n",
		MT6855_PMIF_BASE);
	return 0;
}

static void __exit beryl_pmif_exit(void)
{
	iounmap(pmif_base);
	pmif_base = NULL;
}

module_init(beryl_pmif_init);
module_exit(beryl_pmif_exit);

MODULE_DESCRIPTION("MT6855 AP PMIF SWINF2 shared byte-channel arbiter (beryl)");
MODULE_AUTHOR("beryl mainline port");
MODULE_LICENSE("GPL");

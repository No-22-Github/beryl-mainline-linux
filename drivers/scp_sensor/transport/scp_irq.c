// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2020 MediaTek Inc.
 *
 * SCP IPC0/IPC1 (WDT) interrupt handling for beryl (MT6855).
 *
 * The vendor driver kicked a full recovery workqueue from here.  This
 * transport has no recovery re-loader (the firmware is signed and loaded by
 * LK), so the handler only acknowledges the WDT interrupt, dumps the core
 * state and logs.  scp_wdt_reset() remains available to users of the
 * transport (sensorhub uses it as a rescue reset).
 */

#include <linux/kernel.h>
#include <linux/spinlock.h>
#include <linux/slab.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include "scp_ipi_pin.h"
#include "scp_helper.h"
#include "scp_excep.h"

static inline void scp_wdt_clear(uint32_t coreid)
{
	coreid == 0 ? writel(B_WDT_IRQ, R_CORE0_WDT_IRQ) :
		writel(B_WDT_IRQ, R_CORE1_WDT_IRQ);
}

static void wait_scp_ready_to_reboot(void)
{
	int retry = 0;
	unsigned long c0, c1;

	/* clear after SCP side INT trigger, or SCP may lose INT: max 200ms */
	for (retry = SCP_AWAKE_TIMEOUT; retry > 0; retry--) {
		c0 = readl(SCP_GPR_CORE0_REBOOT);
		c1 = scpreg.core_nums == 2 ? readl(SCP_GPR_CORE1_REBOOT) :
			CORE_RDY_TO_REBOOT;

		if ((c0 == CORE_RDY_TO_REBOOT) && (c1 == CORE_RDY_TO_REBOOT))
			break;
		udelay(2);
	}

	if (retry == 0)
		pr_notice("[SCP] don't stay in wfi c0:%lx c1:%lx\n", c0, c1);
	udelay(10);
}

/*
 * handler for wdt irq for scp; dump scp register state
 */
static void scp_A_wdt_handler(struct tasklet_struct *t)
{
	unsigned int reg0 = readl(R_CORE0_WDT_IRQ);
	unsigned int reg1 = scpreg.core_nums == 2 ?
		readl(R_CORE1_WDT_IRQ) : 0;

	pr_notice("[SCP] WDT irq: core0=%#x core1=%#x\n", reg0, reg1);
	scp_dump_last_regs();

	wait_scp_ready_to_reboot();
	if (scpreg.secure_dump) {
		if (reg0)
			scp_do_wdt_clear(0);
		if (reg1)
			scp_do_wdt_clear(1);
	} else {
		if (reg0)
			scp_wdt_clear(0);
		if (reg1)
			scp_wdt_clear(1);
	}

	enable_irq(t->data);
}

DECLARE_TASKLET(scp_A_irq0_tasklet, scp_A_wdt_handler);
DECLARE_TASKLET(scp_A_irq1_tasklet, scp_A_wdt_handler);

/*
 * dispatch scp irq
 * @param irq:      irq id
 * @param dev_id:   should be NULL
 */
irqreturn_t scp_A_irq_handler(int irq, void *dev_id)
{
	disable_irq_nosync(irq);
	if (likely(irq == scpreg.irq0))
		tasklet_schedule(&scp_A_irq0_tasklet);
	else
		tasklet_schedule(&scp_A_irq1_tasklet);
	return IRQ_HANDLED;
}

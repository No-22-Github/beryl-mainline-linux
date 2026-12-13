// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2020 MediaTek Inc.
 *
 * Trimmed SCP exception support for beryl (MT6855).
 *
 * The vendor file implements AEE strings, a 3-minute coredump with secure
 * dump SMCs, L1C/TBUF/register dumps and a /proc scp dump interface.  None of
 * that is needed to bring up the IPI transport (and beryl has no AEE or
 * secure-dump consumers), so only the DT memorydump size probe, a lightweight
 * PC/LR/SP dump and the ramdump hook are kept.
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/io.h>
#include <linux/delay.h>

#include "scp.h"
#include "scp_ipi_pin.h"
#include "scp_helper.h"
#include "scp_excep.h"

#define POLLING_RETRY 200

/* Accumulated dump sizes from DT; kept for parity with the vendor driver. */
static uint32_t scp_dump_prefix[MDUMP_TOTAL];

uint32_t memorydump_size_probe(struct platform_device *pdev)
{
	uint32_t i, ret;

	for (i = MDUMP_L2TCM; i < MDUMP_TOTAL; ++i) {
		ret = of_property_read_u32_index(pdev->dev.of_node,
			"memorydump", i - 1, &scp_dump_prefix[i]);
		if (ret) {
			pr_notice("[SCP] %s: Cannot get memorydump size(%u)\n",
				__func__, i - 1);
			/* Not fatal for the transport. */
			return 0;
		}
		scp_dump_prefix[i] += scp_dump_prefix[i - 1];
	}

	pr_info("[SCP] memorydump L2TCM/L1C/REG/TBUF/DRAM = %u/%u/%u/%u/%u\n",
		scp_dump_prefix[MDUMP_L2TCM] - scp_dump_prefix[MDUMP_DUMMY],
		scp_dump_prefix[MDUMP_L1C] - scp_dump_prefix[MDUMP_L2TCM],
		scp_dump_prefix[MDUMP_REGDUMP] - scp_dump_prefix[MDUMP_L1C],
		scp_dump_prefix[MDUMP_TBUF] - scp_dump_prefix[MDUMP_REGDUMP],
		scp_dump_prefix[MDUMP_DRAM] - scp_dump_prefix[MDUMP_TBUF]);

	return 0;
}

void scp_dump_last_regs(void)
{
	if (!scpreg.cfg_core0) {
		pr_notice("[SCP] no core0 mapping for register dump\n");
		return;
	}

	pr_notice("[SCP] core0: status=%#x pc=%#x lr=%#x sp=%#x\n",
		readl(R_CORE0_STATUS),
		readl(R_CORE0_MON_PC),
		readl(R_CORE0_MON_LR),
		readl(R_CORE0_MON_SP));
	pr_notice("[SCP] core0: pc_latch=%#x lr_latch=%#x sp_latch=%#x\n",
		readl(R_CORE0_MON_PC_LATCH),
		readl(R_CORE0_MON_LR_LATCH),
		readl(R_CORE0_MON_SP_LATCH));

	if (scpreg.core_nums == 2 && scpreg.cfg_core1)
		pr_notice("[SCP] core1: status=%#x pc=%#x lr=%#x sp=%#x\n",
			readl(R_CORE1_STATUS),
			readl(R_CORE1_MON_PC),
			readl(R_CORE1_MON_LR),
			readl(R_CORE1_MON_SP));
}

/*
 * Called from the SCP READY IPI handler: at that point LK's region_info
 * (loader/firmware/DRAM layout) is guaranteed to be valid in TCM.
 */
void scp_ram_dump_init(void)
{
	struct scp_region_info_st info;

	if (!scpreg.sram)
		return;

	memcpy_from_scp(&info, (void __iomem *)(scpreg.sram +
		SCP_REGION_INFO_OFFSET), sizeof(info));
	pr_info("[SCP] region: loader=%#x/%#x firmware=%#x/%#x dram=%#x/%#x\n",
		info.ap_loader_start, info.ap_loader_size,
		info.ap_firmware_start, info.ap_firmware_size,
		info.ap_dram_start, info.ap_dram_size);
}

int scp_excep_init(void)
{
	pr_info("[SCP] exception dump support trimmed to register logging\n");
	return 0;
}

void scp_excep_cleanup(void)
{
}

/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2020 MediaTek Inc.
 *
 * Trimmed exception/ramdump interface: beryl keeps only the memorydump
 * size probe (needed by the DT parsing path) and a minimal register dump on
 * WDT.  The vendor AEE/coredump/sysfs machinery is not ported.
 */

#ifndef __SCP_EXCEP_H__
#define __SCP_EXCEP_H__

#include <linux/sizes.h>
#include "scp_helper.h"
#include "scp_ipi_pin.h"

#define SCP_COREDUMP_TIMEOUT_MS (3 * 60 * 1000)  /* 3min */

struct scp_status_reg {
	uint32_t status;
	uint32_t pc;
	uint32_t lr;
	uint32_t sp;
	uint32_t pc_latch;
	uint32_t lr_latch;
	uint32_t sp_latch;
};

typedef enum MDUMP {
	MDUMP_DUMMY,
	MDUMP_L2TCM,
	MDUMP_L1C,
	MDUMP_REGDUMP,
	MDUMP_TBUF,
	MDUMP_DRAM,
	MDUMP_TOTAL
} MDUMP_t;

extern void scp_dump_last_regs(void);
extern void scp_ram_dump_init(void);
extern int scp_excep_init(void);
extern void scp_excep_cleanup(void);
extern uint32_t memorydump_size_probe(struct platform_device *pdev);

#endif

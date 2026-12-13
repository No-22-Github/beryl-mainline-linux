/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (C) 2020 MediaTek Inc.
 *
 * Trimmed for the beryl (MT6855) mainline SCP sensor transport:
 *   - no DVFS / clock / regulator / PMIC / hwvoter helpers
 *   - no logger, sysfs, /proc or AEE exception dump paths
 *   - recovery is limited to releasing the LK-preloaded core
 */

#ifndef __SCP_HELPER_H__
#define __SCP_HELPER_H__

#include <linux/arm-smccc.h>
#include <linux/notifier.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/platform_device.h>
#include <linux/types.h>
#include <linux/soc/mediatek/mtk_sip_svc.h>

#include "scp_reg.h"
#include "scp_feature_define.h"
#include "scp.h"

#define ROUNDUP(a, b)		        (((a) + ((b)-1)) & ~((b)-1))

/* scp config reg. definition*/
#define SCP_TCM_SIZE		(scpreg.total_tcmsize)
#define SCP_A_TCM_SIZE		(scpreg.scp_tcmsize)
#define SCP_TCM			(scpreg.sram)
#define SCP_REGION_INFO_OFFSET	0x4
#define SCP_RTOS_START		(0x800)

#define SCP_DRAM_MAPSIZE	(0x100000)

#define mt_reg_sync_writel(v, a) \
	do {    \
		__raw_writel((v), (void __force __iomem *)((a)));   \
		mb();  /*make sure register access in order */ \
	} while (0)

/* This structre need to sync with SCP-side */
struct SCP_IRQ_AST_INFO {
	unsigned int scp_irq_ast_time;
	unsigned int scp_irq_ast_pc_s;
	unsigned int scp_irq_ast_pc_e;
	unsigned int scp_irq_ast_lr_s;
	unsigned int scp_irq_ast_lr_e;
	unsigned int scp_irq_ast_irqd;
};

/* reset ID */
#define SCP_ALL_ENABLE	0x00
#define SCP_ALL_REBOOT	0x01

/* scp semaphore definition*/
enum SEMAPHORE_FLAG {
	SEMAPHORE_CLK_CFG_5 = 0,
	SEMAPHORE_PTP,
	SEMAPHORE_I2C0,
	SEMAPHORE_I2C1,
	SEMAPHORE_TOUCH,
	SEMAPHORE_APDMA,
	SEMAPHORE_SENSOR,
	SEMAPHORE_SCP_A_AWAKE,
	SEMAPHORE_SCP_B_AWAKE,
	NR_FLAG = 9,
};

/* scp semaphore 3way definition */
enum SEMAPHORE_3WAY_FLAG {
	SEMA_SCP_3WAY_UART = 0,
	SEMA_SCP_3WAY_C2C_A = 1,
	SEMA_SCP_3WAY_C2C_B = 2,
	SEMA_SCP_3WAY_DVFS = 3,
	SEMA_SCP_3WAY_AUDIO = 4,
	SEMA_SCP_3WAY_AUDIOREG = 5,
	SEMA_SCP_3WAY_NUM = 6,
};

/* scp semaphore status */
enum  SEMAPHORE_STATUS {
	SEMAPHORE_NOT_INIT = -1,
	SEMAPHORE_FAIL = 0,
	SEMAPHORE_SUCCESS = 1,
};

/* scp reset status */
enum SCP_RESET_STATUS {
	RESET_STATUS_STOP = 0,
	RESET_STATUS_START = 1,
	RESET_STATUS_START_KICK = 2,
	RESET_STATUS_START_WDT = 3,
};

/* scp reset status */
enum SCP_RESET_TYPE {
	RESET_TYPE_WDT = 0,
	RESET_TYPE_AWAKE = 1,
	RESET_TYPE_CMD = 2,
	RESET_TYPE_TIMEOUT = 3,
};

struct scp_regs {
	void __iomem *scpsys;
	void __iomem *sram;
	void __iomem *cfg;
	void __iomem *clkctrl;
	void __iomem *l1cctrl;
	void __iomem *cfg_core0;
	void __iomem *cfg_core1;
	void __iomem *cfg_sec;
	void __iomem *bus_tracker;
	int irq0;
	int irq1;
	unsigned int total_tcmsize;
	unsigned int cfgregsize;
	unsigned int scp_tcmsize;
	unsigned int core_nums;
	unsigned int twohart;
	unsigned int secure_dump;
};

/* scp work struct definition*/
struct scp_work_struct {
	struct work_struct work;
	unsigned int flags;
	unsigned int id;
};

struct scp_reserve_mblock {
	enum scp_reserve_mem_id_t num;
	u32 alignment;
	u64 start_phys;
	u64 start_virt;
	u64 size;
};

struct scp_region_info_st {
	uint32_t ap_loader_start;
	uint32_t ap_loader_size;
	uint32_t ap_firmware_start;
	uint32_t ap_firmware_size;
	uint32_t ap_dram_start;
	uint32_t ap_dram_size;
	uint32_t ap_dram_backup_start;
	/*	This is the size of the structure.
	 *	It can act as a version number if entries can only be
	 *	added to (not deleted from) the structure.
	 *	It should be the first entry of the structure, but for
	 *	compatibility reason, it is appended here.
	 */
	uint32_t struct_size;
	uint32_t scp_log_thru_ap_uart;
	uint32_t TaskContext_ptr;
	uint32_t scpctl;
	uint32_t regdump_start;
	uint32_t regdump_size;
	uint32_t ap_params_start;
};

extern struct scp_regs scpreg;

/* scp exception (trimmed) */
extern uint32_t memorydump_size_probe(struct platform_device *pdev);
extern void scp_dump_last_regs(void);
extern void scp_ram_dump_init(void);
extern int scp_excep_init(void);
extern void scp_excep_cleanup(void);

/* scp irq */
extern irqreturn_t scp_A_irq_handler(int irq, void *dev_id);
extern struct tasklet_struct scp_A_irq0_tasklet;
extern struct tasklet_struct scp_A_irq1_tasklet;

/* scp helper */
extern void scp_schedule_work(struct scp_work_struct *scp_ws);
extern void memcpy_to_scp(void __iomem *trg,
		const void *src, int size);
extern void memcpy_from_scp(void *trg, const void __iomem *src,
		int size);
extern int reset_scp(int reset);
extern void scp_reset_wait_timeout(void);
extern void set_scp_mpu(void);
extern phys_addr_t scp_mem_base_phys;
extern phys_addr_t scp_mem_base_virt;
extern phys_addr_t scp_mem_size;
extern atomic_t scp_reset_status;

extern bool mbox_check_send_table(unsigned int id);
extern bool mbox_check_recv_table(unsigned int id);
extern void mbox_setup_pin_table(int mbox);
extern void mt_print_scp_ipi_id(unsigned int irq_no);

/*extern scp notify*/
extern void scp_extern_notify(enum SCP_NOTIFY_EVENT notify_status);

extern void scp_enable_sram(void);
extern void scp_reset_awake_counts(void);
extern void scp_awake_init(void);

/* scp awak/helper shared state */
extern spinlock_t scp_awake_spinlock;
extern int scp_awake_counts[];

/* scp semaphore */
extern int get_scp_semaphore(int flag);
extern int release_scp_semaphore(int flag);
extern int scp_get_semaphore_3way(int flag);
extern int scp_release_semaphore_3way(int flag);

enum MTK_TINYSYS_SCP_KERNEL_OP {
	MTK_TINYSYS_SCP_KERNEL_OP_DUMP_START = 0,
	MTK_TINYSYS_SCP_KERNEL_OP_DUMP_POLLING,
	MTK_TINYSYS_SCP_KERNEL_OP_RESET_SET,
	MTK_TINYSYS_SCP_KERNEL_OP_RESET_RELEASE,
	MTK_TINYSYS_SCP_KERNEL_OP_RESTORE_L2TCM,
	MTK_TINYSYS_SCP_KERNEL_OP_RESTORE_DRAM,
	MTK_TINYSYS_SCP_KERNEL_OP_WDT_SET,
	MTK_TINYSYS_SCP_KERNEL_OP_HALT_SET,
	MTK_TINYSYS_SCP_KERNEL_OP_WDT_CLEAR,
	MTK_TINYSYS_SCP_KERNEL_OP_DUMP_TBUF,
	MTK_TINYSYS_SCP_KERNEL_OP_DUMP_L2TCM,
	MTK_TINYSYS_SCP_KERNEL_OP_DUMP_REG,
	MTK_TINYSYS_SCP_KERNEL_OP_DUMP_RVBUS,
	MTK_TINYSYS_SCP_KERNEL_OP_NUM,
};

/*
 * beryl's kernel header only defines the modem/DVFSRC/IOMMU/AUDIO/CMDQ SMC
 * ids.  The value below is the one the vendor scp.ko uses (and the one that
 * was verified on beryl hardware): SMC64 fast call, SIP owner 4, function
 * 0x528 -> 0xc2000528.
 */
#ifndef MTK_SIP_TINYSYS_SCP_CONTROL
#define MTK_SIP_TINYSYS_SCP_CONTROL	0xc2000528UL
#endif

static inline unsigned long scp_do_dump(void)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			MTK_TINYSYS_SCP_KERNEL_OP_DUMP_START,
			0, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

static inline unsigned long scp_do_polling(void)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			MTK_TINYSYS_SCP_KERNEL_OP_DUMP_POLLING,
			0, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

static inline uint64_t scp_do_rstn_set(uint64_t boot_ok)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			MTK_TINYSYS_SCP_KERNEL_OP_RESET_SET,
			boot_ok, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

static inline uint64_t scp_do_rstn_clr(void)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			MTK_TINYSYS_SCP_KERNEL_OP_RESET_RELEASE,
			0, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

static inline unsigned long scp_restore_l2tcm(void)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			MTK_TINYSYS_SCP_KERNEL_OP_RESTORE_L2TCM,
			0, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

static inline unsigned long scp_restore_dram(void)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			MTK_TINYSYS_SCP_KERNEL_OP_RESTORE_DRAM,
			0, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

static inline uint64_t scp_do_wdt_set(uint64_t coreid)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			MTK_TINYSYS_SCP_KERNEL_OP_WDT_SET,
			coreid, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

static inline uint64_t scp_do_halt_set(void)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			MTK_TINYSYS_SCP_KERNEL_OP_HALT_SET,
			0, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

static inline uint64_t scp_do_wdt_clear(uint64_t coreid)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			MTK_TINYSYS_SCP_KERNEL_OP_WDT_CLEAR,
			coreid, 0, 0, 0, 0, 0, &res);
	return res.a0;
}

#endif

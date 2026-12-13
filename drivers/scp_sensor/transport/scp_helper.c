// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2020 MediaTek Inc.
 *
 * MediaTek SCP platform/helper driver for beryl (MT6855), trimmed for the
 * out-of-tree sensor transport.
 *
 * Kept:
 *   - the "mediatek,scp" platform driver, DT mbox/IPI table parsing
 *   - mbox probe/IRQ, mtk_ipi_device registration
 *   - SCP reserved-memory lookup and mapping
 *   - the secure SMC reset release (0xc2000528 / op 3) used by the vendor
 *     firmware path, with detection of an already-released core
 *   - the READY IPI / notifier chain
 *   - semaphores, feature and sensor registration hooks
 *   - registration of the "mtk-scp-sensorhub" platform device
 *
 * Removed (no corresponding mainline provider on beryl):
 *   - DVFS (scp_dvfs.c), PLL/clock/regulator/hwvoter control
 *   - logger (scp_logger.c), AEE exception dumps, sysfs//proc files
 *   - the recovery re-loader (signed firmware is LK-owned)
 */

#include <linux/module.h>
#include <linux/init.h>
#include <linux/arm-smccc.h>
#include <linux/platform_device.h>
#include <linux/device.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_reserved_mem.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/notifier.h>
#include <linux/timer.h>
#include <linux/workqueue.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/ioport.h>
#include <linux/errno.h>
#include <linux/string.h>

#include "scp_feature_define.h"
#include "scp_err_info.h"
#include "scp_helper.h"
#include "scp_excep.h"
#include "scp.h"
#include "scp_ipi.h"
#include "scp_ipi_table.h"
#include "scp_reservedmem_define.h"
#include "scp_platform.h"
#include "mtk-mbox.h"
#include "mtk_tinysys_ipi.h"

/* scp semaphore timeout count definition */
#define SEMAPHORE_TIMEOUT 5000
#define SEMAPHORE_3WAY_TIMEOUT 5000
/* scp ready timeout definition */
#define SCP_READY_TIMEOUT (3 * HZ)

/* scp ipi message buffer */
uint32_t msg_scp_ready0, msg_scp_ready1;
char msg_scp_err_info0[40], msg_scp_err_info1[40];

/* scp ready status for notify */
unsigned int scp_ready[SCP_CORE_TOTAL];

/* scp enable status */
unsigned int scp_enable[SCP_CORE_TOTAL];

bool system_shutdown;

/* scp awake variable */
int scp_awake_counts[SCP_CORE_TOTAL];
char *core_ids[SCP_CORE_TOTAL] = {"SCP A"};
DEFINE_SPINLOCK(scp_awake_spinlock);

atomic_t scp_reset_status = ATOMIC_INIT(RESET_STATUS_STOP);
struct scp_region_info_st *scp_region_info;
/* shadow it due to sram may not be accessible during sleep */
struct scp_region_info_st scp_region_info_copy;

phys_addr_t scp_mem_base_phys;
phys_addr_t scp_mem_base_virt;
phys_addr_t scp_mem_size;
struct scp_regs scpreg;

static struct workqueue_struct *scp_workqueue;

#if SCP_BOOT_TIME_OUT_MONITOR
static struct timer_list scp_ready_timer;
#endif
static struct scp_work_struct scp_A_notify_work;

static unsigned int scp_timeout_times;
static unsigned int scp_ipi_chan_count;

static DEFINE_MUTEX(scp_A_notify_mutex);
static DEFINE_MUTEX(scp_feature_mutex);
static DEFINE_MUTEX(scp_register_sensor_mutex);

/* set flag after driver initial done */
static bool driver_init_done;

/*
 * Release core A during module init (the normal path).  Set auto_release=0 to
 * keep it in reset until the sensorhub IPI/READY handlers are registered; a
 * diagnostic scp_release.ko then sends the secure RESET_RELEASE SMC.
 */
static bool auto_release = true;
module_param(auto_release, bool, 0444);
MODULE_PARM_DESC(auto_release,
	"Release SCP core A during init (0 = defer until a manual SMC release)");

/*
 * Diagnostic: the vendor scp.ko refreshes the 14 region-info words through
 * the secure SMC (op 0xa) when secure_dump is enabled, while this port
 * copies LK's SRAM copy.  The vendor ABI has exactly 14 region-info words
 * (0x38 bytes); fix_region_info=1 writes the SMC-returned values back.
 */
static bool fix_region_info;
module_param(fix_region_info, bool, 0444);
MODULE_PARM_DESC(fix_region_info,
	"Refresh SCP region info via secure SMC op 0xa before releasing core A");

/* Bitmask of mbox indexes to force to 32-bit (is64d=0) instead of 64D. */
static uint mbox32_mask;
module_param(mbox32_mask, uint, 0444);
MODULE_PARM_DESC(mbox32_mask,
	"Bitmask of mboxes to force 32-bit slot packing (0 = all 64D)");

/* platform device handed to the sensorhub driver */
static struct platform_device *scp_sensorhub_pdev;

/* -------------------------------------------------------------------------
 * DT property helpers: beryl's stock DTS uses dash names, the public MT6895
 * port reads underscore/camel-case names.  Accept both.
 * ---------------------------------------------------------------------- */
static const char *scp_dt_prop_name(struct device_node *np, const char *dash,
		const char *underscore)
{
	if (of_find_property(np, dash, NULL))
		return dash;
	if (underscore && of_find_property(np, underscore, NULL))
		return underscore;
	return NULL;
}

static int scp_dt_read_u32(struct device_node *np, const char *dash,
		const char *underscore, u32 *val)
{
	const char *name = scp_dt_prop_name(np, dash, underscore);

	if (!name)
		return -EINVAL;
	return of_property_read_u32(np, name, val);
}

static int scp_dt_read_string(struct device_node *np, const char *dash,
		const char *underscore, const char **val)
{
	const char *name = scp_dt_prop_name(np, dash, underscore);

	if (!name)
		return -EINVAL;
	return of_property_read_string(np, name, val);
}

static int scp_dt_count_u32(struct device_node *np, const char *dash,
		const char *underscore)
{
	const char *name = scp_dt_prop_name(np, dash, underscore);

	if (!name)
		return -EINVAL;
	return of_property_count_u32_elems(np, name);
}

static int scp_dt_read_u32_index(struct device_node *np, const char *dash,
		const char *underscore, u32 index, u32 *val)
{
	const char *name = scp_dt_prop_name(np, dash, underscore);

	if (!name)
		return -EINVAL;
	return of_property_read_u32_index(np, name, index, val);
}

/* -------------------------------------------------------------------------
 * memory copy helpers
 * ---------------------------------------------------------------------- */
void memcpy_to_scp(void __iomem *trg, const void *src, int size)
{
	int i;
	u32 __iomem *t = trg;
	const u32 *s = src;

	for (i = 0; i < ((size + 3) >> 2); i++)
		writel(*s++, t + i);
}

void memcpy_from_scp(void *trg, const void __iomem *src, int size)
{
	int i;
	u32 *t = trg;
	const u32 __iomem *s = src;

	for (i = 0; i < ((size + 3) >> 2); i++)
		t[i] = readl(s + i);
}

/* -------------------------------------------------------------------------
 * hardware semaphores
 * ---------------------------------------------------------------------- */
int get_scp_semaphore(int flag)
{
	int read_back;
	unsigned int cnt;
	int ret = SEMAPHORE_FAIL;
	unsigned long spin_flags;

	/* return -1 to prevent access when driver not ready */
	if (!driver_init_done)
		return SEMAPHORE_NOT_INIT;

	if (!scpreg.cfg)
		return SEMAPHORE_NOT_INIT;

	spin_lock_irqsave(&scp_awake_spinlock, spin_flags);

	flag = (flag * 2) + 1;

	read_back = (readl(SCP_SEMAPHORE) >> flag) & 0x1;

	if (read_back == 0) {
		cnt = SEMAPHORE_TIMEOUT;
		writel((1 << flag), SCP_SEMAPHORE);

		while (cnt-- > 0) {
			read_back = (readl(SCP_SEMAPHORE) >> flag) & 0x1;
			if (read_back == 1) {
				ret = SEMAPHORE_SUCCESS;
				break;
			}
			writel((1 << flag), SCP_SEMAPHORE);
		}

		if (ret == SEMAPHORE_FAIL)
			pr_notice("[SCP] get scp sema. %d TIMEOUT...!\n", flag);
	} else {
		pr_notice("[SCP] already hold scp sema. %d\n", flag);
	}

	spin_unlock_irqrestore(&scp_awake_spinlock, spin_flags);

	return ret;
}
EXPORT_SYMBOL_GPL(get_scp_semaphore);

int release_scp_semaphore(int flag)
{
	int read_back;
	int ret = SEMAPHORE_FAIL;
	unsigned long spin_flags;

	if (!driver_init_done)
		return SEMAPHORE_NOT_INIT;

	if (!scpreg.cfg)
		return SEMAPHORE_NOT_INIT;

	spin_lock_irqsave(&scp_awake_spinlock, spin_flags);
	flag = (flag * 2) + 1;

	read_back = (readl(SCP_SEMAPHORE) >> flag) & 0x1;

	if (read_back == 1) {
		/* Write 1 clear */
		writel((1 << flag), SCP_SEMAPHORE);
		read_back = (readl(SCP_SEMAPHORE) >> flag) & 0x1;
		if (read_back == 0)
			ret = SEMAPHORE_SUCCESS;
		else
			pr_notice("[SCP] release scp sema. %d failed\n", flag);
	} else {
		pr_notice("[SCP] try to release sema. %d not own by me\n", flag);
	}

	spin_unlock_irqrestore(&scp_awake_spinlock, spin_flags);

	return ret;
}
EXPORT_SYMBOL_GPL(release_scp_semaphore);

int scp_get_semaphore_3way(int flag)
{
	int ret = SEMAPHORE_FAIL;
	unsigned int cnt;
	unsigned long spin_flags;
	unsigned int read_back;

	if (!driver_init_done)
		return SEMAPHORE_NOT_INIT;

	if (!scpreg.cfg)
		return SEMAPHORE_NOT_INIT;

	spin_lock_irqsave(&scp_awake_spinlock, spin_flags);

	flag = flag * 4 + 2;

	read_back = (readl(SCP_3WAY_SEMAPHORE) >> flag) & 0x1;
	if (read_back == 0) {
		cnt = SEMAPHORE_3WAY_TIMEOUT;

		while (cnt-- > 0) {
			writel((1 << flag), SCP_3WAY_SEMAPHORE);

			read_back = (readl(SCP_3WAY_SEMAPHORE) >> flag) & 0x1;
			if (read_back == 1) {
				ret = SEMAPHORE_SUCCESS;
				break;
			}
		}
		if (ret == SEMAPHORE_FAIL)
			pr_notice("[SCP] get scp sema. %d TIMEOUT...!\n", flag);
	} else {
		pr_notice("[SCP] already hold scp sema. %d\n", flag);
	}

	spin_unlock_irqrestore(&scp_awake_spinlock, spin_flags);

	return ret;
}
EXPORT_SYMBOL_GPL(scp_get_semaphore_3way);

int scp_release_semaphore_3way(int flag)
{
	int ret = SEMAPHORE_FAIL;
	unsigned long spin_flags;
	unsigned int read_back;

	if (!driver_init_done)
		return SEMAPHORE_NOT_INIT;

	if (!scpreg.cfg)
		return SEMAPHORE_NOT_INIT;

	spin_lock_irqsave(&scp_awake_spinlock, spin_flags);

	flag = flag * 4 + 2;

	read_back = (readl(SCP_3WAY_SEMAPHORE) >> flag) & 0x1;
	if (read_back == 1) {
		writel((1 << flag), SCP_3WAY_SEMAPHORE);
		read_back = (readl(SCP_3WAY_SEMAPHORE) >> flag) & 0x1;
		if (read_back == 0)
			ret = SEMAPHORE_SUCCESS;
		else
			pr_notice("[SCP] release scp sema. %d failed\n", flag);
	} else {
		pr_notice("[SCP] try to release sema. %d not own by me\n", flag);
	}

	spin_unlock_irqrestore(&scp_awake_spinlock, spin_flags);

	return ret;
}
EXPORT_SYMBOL_GPL(scp_release_semaphore_3way);

/* -------------------------------------------------------------------------
 * notifier chain
 * ---------------------------------------------------------------------- */
static BLOCKING_NOTIFIER_HEAD(scp_A_notifier_list);
static struct notifier_block register_notify_pending;
static struct notifier_block *register_curr = &register_notify_pending;
static struct notifier_block unregister_notify_pending;
static struct notifier_block *unregister_curr = &unregister_notify_pending;
static DEFINE_SPINLOCK(notify_register_spinlock);
static DEFINE_SPINLOCK(notify_unregister_spinlock);
static atomic_t scp_A_notifier_status = ATOMIC_INIT(SCP_EVENT_STOP);

static void scp_A_register_notify_pending(void)
{
	struct notifier_block *node = &register_notify_pending;
	struct notifier_block *nb = NULL;

	spin_lock(&notify_register_spinlock);
	while (node->next) {
		nb = node->next;
		node->next = node->next->next;
		spin_unlock(&notify_register_spinlock);
		/* must not call blocking API in atomic context */
		scp_A_register_notify(nb);
		spin_lock(&notify_register_spinlock);
	}
	register_curr = &register_notify_pending;
	spin_unlock(&notify_register_spinlock);
}

static void scp_A_unregister_notify_pending(void)
{
	struct notifier_block *node = &unregister_notify_pending;
	struct notifier_block *nb = NULL;

	spin_lock(&notify_unregister_spinlock);
	while (node->next) {
		nb = node->next;
		node->next = node->next->next;
		spin_unlock(&notify_unregister_spinlock);
		scp_A_unregister_notify(nb);
		spin_lock(&notify_unregister_spinlock);
	}
	unregister_curr = &unregister_notify_pending;
	spin_unlock(&notify_unregister_spinlock);
}

/*
 * register apps notification
 * NOTE: this function may be blocked and must not be called in IRQ context
 */
void scp_A_register_notify(struct notifier_block *nb)
{
	switch (atomic_read(&scp_A_notifier_status)) {
	case SCP_EVENT_READY:
		/*
		 * If the caller registers after SCP became ready, deliver the
		 * READY event immediately; this is how the sensorhub stack
		 * starts its handshake after a manual release.
		 */
		nb->notifier_call(nb, SCP_EVENT_READY, NULL);
		fallthrough;
	case SCP_EVENT_STOP:
		blocking_notifier_chain_register(&scp_A_notifier_list, nb);
		break;
	case SCP_EVENT_NOTIFYING:
		spin_lock(&notify_register_spinlock);
		register_curr->next = nb;
		register_curr = register_curr->next;
		spin_unlock(&notify_register_spinlock);
		break;
	}
	pr_debug("%s end\n", __func__);
}
EXPORT_SYMBOL_GPL(scp_A_register_notify);

/*
 * unregister apps notification
 */
void scp_A_unregister_notify(struct notifier_block *nb)
{
	switch (atomic_read(&scp_A_notifier_status)) {
	case SCP_EVENT_STOP:
	case SCP_EVENT_READY:
		blocking_notifier_chain_unregister(&scp_A_notifier_list, nb);
		break;
	case SCP_EVENT_NOTIFYING:
		spin_lock(&notify_unregister_spinlock);
		unregister_curr->next = nb;
		unregister_curr = unregister_curr->next;
		spin_unlock(&notify_unregister_spinlock);
		break;
	}
}
EXPORT_SYMBOL_GPL(scp_A_unregister_notify);

void scp_extern_notify(enum SCP_NOTIFY_EVENT notify_status)
{
	/* avoid re-entry */
	mutex_lock(&scp_A_notify_mutex);
	atomic_set(&scp_A_notifier_status, SCP_EVENT_NOTIFYING);
	blocking_notifier_call_chain(&scp_A_notifier_list, notify_status, NULL);
	atomic_set(&scp_A_notifier_status, notify_status);
	/*
	 * if some user (un)registered while notifying, do it now, after the
	 * notify action is finished.
	 */
	if (unlikely(register_curr != &register_notify_pending))
		scp_A_register_notify_pending();
	if (unlikely(unregister_curr != &unregister_notify_pending))
		scp_A_unregister_notify_pending();
	mutex_unlock(&scp_A_notify_mutex);
}

void scp_schedule_work(struct scp_work_struct *scp_ws)
{
	queue_work(scp_workqueue, &scp_ws->work);
}

/* -------------------------------------------------------------------------
 * ready handling
 * ---------------------------------------------------------------------- */
static void scp_A_notify_ws(struct work_struct *ws)
{
	struct scp_work_struct *sws =
		container_of(ws, struct scp_work_struct, work);

	if (!sws->flags)
		return;

	if (scpreg.cfg)
		writel(0xff, SCP_TO_SPM_REG); /* clear SPM interrupt */

	scp_ready[SCP_A_ID] = 1;
	pr_info("[SCP] SCP A is ready\n");
	scp_extern_notify(SCP_EVENT_READY);
}

static void scp_A_set_ready(void)
{
#if SCP_BOOT_TIME_OUT_MONITOR
	timer_delete(&scp_ready_timer);
#endif
	scp_A_notify_work.flags = 1;
	scp_schedule_work(&scp_A_notify_work);
}

#if SCP_BOOT_TIME_OUT_MONITOR
static void scp_wait_ready_timeout(struct timer_list *t)
{
	scp_timeout_times++;
	if (scp_ready[SCP_A_ID])
		return;
	pr_notice("[SCP] SCP ready timeout #%u (mbox ready IPI not seen)\n",
		scp_timeout_times);
}
#endif

/*
 * handle notification from scp; mark scp ready for running tasks
 */
static int scp_A_ready_ipi_handler(unsigned int id, void *prdata, void *data,
				    unsigned int len)
{
	unsigned int scp_image_size = *(unsigned int *)data;

	if (!scp_ready[SCP_A_ID])
		scp_A_set_ready();

	/*
	 * Informational only.  On beryl scp-sram-size describes the whole
	 * 1 MiB TCM, while the signed image payload is smaller; a mismatch is
	 * not fatal and must not produce a WARN.
	 */
	pr_info("[SCP] ready IPI id %u: image size AP=%#x SCP=%#x\n",
		id, SCP_A_TCM_SIZE, scp_image_size);

	scp_ram_dump_init();

	return 0;
}

static void scp_err_info_handler(int id, void *prdata, void *data,
				 unsigned int len)
{
	struct error_info *info = (struct error_info *)data;

	if (sizeof(*info) != len) {
		pr_notice("[SCP] error: incorrect size %d of error_info\n",
				len);
		return;
	}

	info->context[ERR_MAX_CONTEXT_LEN - 1] = '\0';
	pr_notice("[SCP] Error_info: case id: %u\n", info->case_id);
	pr_notice("[SCP] Error_info: sensor id: %u\n", info->sensor_id);
	pr_notice("[SCP] Error_info: context: %s\n", info->context);
}

unsigned int is_scp_ready(enum scp_core_id id)
{
	if (id < SCP_CORE_TOTAL && scp_ready[id])
		return 1;
	return 0;
}
EXPORT_SYMBOL_GPL(is_scp_ready);

/* -------------------------------------------------------------------------
 * reset / release
 * ---------------------------------------------------------------------- */
void scp_reset_wait_timeout(void)
{
	uint32_t core0_halt = 0;
	uint32_t core1_halt = 0;
	int timeout = 50; /* max wait 1s */

	while (timeout--) {
		if (!scpreg.cfg_core0)
			break;
		core0_halt = readl(R_CORE0_STATUS) & B_CORE_HALT;
		core1_halt = scpreg.core_nums == 2 ?
			readl(R_CORE1_STATUS) & B_CORE_HALT : 1;
		if (core0_halt && core1_halt) {
			/* SCP stops any activities and parks at wfi */
			break;
		}
		mdelay(20);
	}

	if (timeout == 0)
		pr_notice("[SCP] reset timeout, still reset scp\n");
}

/*
 * Reset (or first release) the SCP core.
 *
 * beryl's DT sets secure-dump="enable", which selects the vendor secure
 * release path: arm_smccc_smc(0xc2000528, 3 = RESET_RELEASE, ...).  This
 * was verified on hardware: it returns a0=0 and core0 starts executing.
 *
 * If bit0 of CORE0_SW_RSTN_CLR is already set the core is running (for
 * example because scp_release.ko ran first): only log it and skip both the
 * STOP notification and the SMC.
 *
 * @param reset: bit[0-3]=0 for scp enable, =1 for reboot
 */
int reset_scp(int reset)
{
	int ret;
	unsigned long rstn;

	if (!scpreg.cfg_core0)
		return -ENODEV;

	rstn = readl(R_CORE0_SW_RSTN_CLR);
	pr_info("[SCP] reset_scp(%d): SW_RSTN_CLR=%#lx secure_dump=%u\n",
		reset, rstn, scpreg.secure_dump);

	if (reset & 0x0f)
		scp_reset_wait_timeout();

	if (!scp_enable[SCP_A_ID]) {
		pr_notice("[SCP] core A disabled in DT, nothing to reset\n");
		return -ENODEV;
	}

	if (rstn & 0x1) {
		pr_info("[SCP] core A already released, skip secure release\n");
		return 0;
	}

	scp_extern_notify(SCP_EVENT_STOP);

	if (scpreg.secure_dump) {
		ret = (int)scp_do_rstn_clr();
		if (ret) {
			pr_err("[SCP] RESET_RELEASE failed: %d\n", ret);
			return ret < 0 ? ret : -EIO;
		}
	} else {
		writel((unsigned int)scp_mem_base_phys, DRAM_RESV_ADDR_REG);
		writel((unsigned int)scp_mem_size, DRAM_RESV_SIZE_REG);
		writel(1, R_CORE0_SW_RSTN_CLR);  /* release reset */
		mb(); /* may take lot of time */
	}

#if SCP_BOOT_TIME_OUT_MONITOR
	scp_ready_timer.expires = jiffies + SCP_READY_TIMEOUT;
	add_timer(&scp_ready_timer);
#endif

	pr_info("[SCP] core A released\n");
	return 0;
}

void scp_wdt_reset(int cpu_id)
{
	if (scpreg.secure_dump) {
		switch (cpu_id) {
		case 0:
			scp_do_wdt_set(0);
			break;
		case 1:
			scp_do_wdt_set(1);
			break;
		}
	} else {
		switch (cpu_id) {
		case 0:
			if (!scpreg.cfg_core0)
				return;
			writel(V_INSTANT_WDT, R_CORE0_WDT_CFG);
			break;
		case 1:
			if (!scpreg.cfg_core1)
				return;
			writel(V_INSTANT_WDT, R_CORE1_WDT_CFG);
			break;
		}
	}
}
EXPORT_SYMBOL(scp_wdt_reset);

/* -------------------------------------------------------------------------
 * reserved memory
 * ---------------------------------------------------------------------- */
phys_addr_t scp_get_reserve_mem_phys(enum scp_reserve_mem_id_t id)
{
	if (id >= NUMS_MEM_ID) {
		pr_notice("[SCP] no reserve memory for %d\n", id);
		return 0;
	}
	return scp_reserve_mblock[id].start_phys;
}
EXPORT_SYMBOL_GPL(scp_get_reserve_mem_phys);

phys_addr_t scp_get_reserve_mem_virt(enum scp_reserve_mem_id_t id)
{
	if (id >= NUMS_MEM_ID) {
		pr_notice("[SCP] no reserve memory for %d\n", id);
		return 0;
	}
	return scp_reserve_mblock[id].start_virt;
}
EXPORT_SYMBOL_GPL(scp_get_reserve_mem_virt);

phys_addr_t scp_get_reserve_mem_size(enum scp_reserve_mem_id_t id)
{
	if (id >= NUMS_MEM_ID) {
		pr_notice("[SCP] no reserve memory for %d\n", id);
		return 0;
	}
	return scp_reserve_mblock[id].size;
}
EXPORT_SYMBOL_GPL(scp_get_reserve_mem_size);

#if SCP_RESERVED_MEM && IS_ENABLED(CONFIG_OF_RESERVED_MEM)
static int scp_reserve_memory_ioremap(struct platform_device *pdev)
{
#define MEMORY_TBL_ELEM_NUM (3)
	struct device_node *np = pdev->dev.of_node;
	unsigned int num = (unsigned int)ARRAY_SIZE(scp_reserve_mblock);
	enum scp_reserve_mem_id_t id;
	phys_addr_t accumlate_memory_size = 0;
	struct device_node *rmem_node;
	struct reserved_mem *rmem;
	const char *mem_key;
	unsigned int scp_mem_num = 0;
	unsigned int i, m_idx, m_size, m_alignment;
	unsigned int secure_dump_size = 0;
	int ret;

	if (num != NUMS_MEM_ID) {
		pr_notice("[SCP] reserved memory entries %u / %u mismatch\n",
			num, NUMS_MEM_ID);
		return -EINVAL;
	}

	ret = scp_dt_read_string(np, "scp-mem-key", "scp_mem_key", &mem_key);
	if (ret) {
		pr_notice("[SCP] no scp-mem-key property\n");
		return -EINVAL;
	}

	rmem_node = of_find_compatible_node(NULL, NULL, mem_key);
	if (!rmem_node) {
		pr_notice("[SCP] no node for reserved memory '%s'\n", mem_key);
		return -ENOENT;
	}

	rmem = of_reserved_mem_lookup(rmem_node);
	if (!rmem) {
		pr_notice("[SCP] cannot lookup reserved memory '%s'\n", mem_key);
		return -ENOENT;
	}

	scp_mem_base_phys = (phys_addr_t)rmem->base;
	scp_mem_size = (phys_addr_t)rmem->size;

	pr_info("[SCP] scp_share: phys=%pa size=%pa\n",
		&scp_mem_base_phys, &scp_mem_size);

	/* scp_mem_tbl is [id, size, alignment] triples */
	scp_mem_num = scp_dt_count_u32(np, "scp-mem-tbl", "scp_mem_tbl");
	if (scp_mem_num <= 0) {
		pr_notice("[SCP] scp-mem-tbl not found\n");
		scp_mem_num = 0;
	} else {
		scp_mem_num /= MEMORY_TBL_ELEM_NUM;
	}

	/*
	 * secure-dump-size is a separate dump buffer (the beryl 'SCP-reserved'
	 * mblock), NOT the first scp_share slice.  The vendor mem table gives
	 * ID 0 size 0 and the firmware/sensorhub ring offsets (0xca700 for the
	 * sensor trans ring, 0x57d700 for sensor_list) are computed from that
	 * layout, so adding the dump size here would shift every ring.
	 */
	if (scpreg.secure_dump &&
	    !scp_dt_read_u32(np, "secure-dump-size", "secure_dump_size",
			     &secure_dump_size))
		pr_info("[SCP] secure-dump-size=%#x (kept out of scp_share)\n",
			secure_dump_size);

	for (i = 0; i < scp_mem_num; i++) {
		ret = scp_dt_read_u32_index(np, "scp-mem-tbl", "scp_mem_tbl",
				i * MEMORY_TBL_ELEM_NUM, &m_idx);
		if (ret) {
			pr_notice("[SCP] cannot get memory index(%u)\n", i);
			return -EINVAL;
		}
		if (m_idx >= NUMS_MEM_ID) {
			pr_notice("[SCP] skip unexpected index, %u\n", m_idx);
			continue;
		}

		ret = scp_dt_read_u32_index(np, "scp-mem-tbl", "scp_mem_tbl",
				(i * MEMORY_TBL_ELEM_NUM) + 1, &m_size);
		if (ret) {
			pr_notice("[SCP] cannot get memory size(%u)\n", i);
			return -EINVAL;
		}

		ret = scp_dt_read_u32_index(np, "scp-mem-tbl", "scp_mem_tbl",
				(i * MEMORY_TBL_ELEM_NUM) + 2, &m_alignment);
		if (ret) {
			pr_notice("[SCP] cannot get memory alignment(%u)\n", i);
			return -EINVAL;
		}

		scp_reserve_mblock[m_idx].size = m_size;
		scp_reserve_mblock[m_idx].alignment = m_alignment;
		pr_info("[SCP] reserved <%u %#x %#x>\n", m_idx, m_size,
			m_alignment);
	}

	scp_mem_base_virt = (phys_addr_t)(uintptr_t)ioremap_wc(scp_mem_base_phys,
		scp_mem_size);
	if (!scp_mem_base_virt) {
		pr_err("[SCP] ioremap_wc of scp_share failed\n");
		return -ENOMEM;
	}

	for (id = 0; id < NUMS_MEM_ID; id++) {
		if (scp_reserve_mblock[id].alignment) {
			accumlate_memory_size = (accumlate_memory_size +
					scp_reserve_mblock[id].alignment - 1)
				& ~(u64)(scp_reserve_mblock[id].alignment - 1);
		}
		scp_reserve_mblock[id].start_phys = scp_mem_base_phys +
			accumlate_memory_size;
		scp_reserve_mblock[id].start_virt = scp_mem_base_virt +
			accumlate_memory_size;
		accumlate_memory_size += scp_reserve_mblock[id].size;
	}

	if (accumlate_memory_size > scp_mem_size)
		pr_err("[SCP] reserved layout %pa exceeds scp_share %pa\n",
			&accumlate_memory_size, &scp_mem_size);

	pr_info("[SCP] rings: trans=%pa sensor_list=%pa (base %pa)\n",
		&scp_reserve_mblock[SENS_MEM_ID].start_phys,
		&scp_reserve_mblock[SENS_LIST_MEM_ID].start_phys,
		&scp_mem_base_phys);

	return 0;
}
#endif

/* -------------------------------------------------------------------------
 * feature / sensor registration
 * ---------------------------------------------------------------------- */
static void scp_control_feature(enum feature_id id, bool enable)
{
	if (!scp_ready[SCP_A_ID]) {
		pr_notice("[SCP] %s: not ready, scp=%u\n", __func__,
			scp_ready[SCP_A_ID]);
		return;
	}

	if (id < 0 || id >= NUM_FEATURE_ID) {
		pr_notice("[SCP] %s, invalid feature id:%u, max id:%u\n",
			__func__, id, NUM_FEATURE_ID - 1);
		return;
	}

	mutex_lock(&scp_feature_mutex);
	feature_table[id].enable = enable;
	pr_info("[SCP] feature %d %s\n", id, enable ? "enabled" : "disabled");
	mutex_unlock(&scp_feature_mutex);
}

void scp_register_feature(enum feature_id id)
{
	scp_control_feature(id, true);
}
EXPORT_SYMBOL_GPL(scp_register_feature);

void scp_deregister_feature(enum feature_id id)
{
	scp_control_feature(id, false);
}
EXPORT_SYMBOL_GPL(scp_deregister_feature);

void scp_register_sensor(enum feature_id id, int sensor_id)
{
	uint32_t i;

	if (!scp_ready[SCP_A_ID])
		return;

	if (id != SENS_FEATURE_ID) {
		pr_debug("[SCP] register sensor id err\n");
		return;
	}

	if (sensor_id < 0 || sensor_id >= NUM_SENSOR_TYPE) {
		pr_info("[SCP] sensor id not in sensor freq table\n");
		return;
	}

	mutex_lock(&scp_register_sensor_mutex);
	for (i = 0; i < NUM_SENSOR_TYPE; i++) {
		if (sensor_type_table[i].feature == sensor_id)
			sensor_type_table[i].enable = 1;
	}

	scp_control_feature(id, true);
	mutex_unlock(&scp_register_sensor_mutex);
}
EXPORT_SYMBOL_GPL(scp_register_sensor);

void scp_deregister_sensor(enum feature_id id, int sensor_id)
{
	bool feature_enable = false;
	uint32_t i;

	if (!scp_ready[SCP_A_ID])
		return;

	if (id != SENS_FEATURE_ID) {
		pr_debug("[SCP] deregister sensor id err\n");
		return;
	}

	if (sensor_id < 0 || sensor_id >= NUM_SENSOR_TYPE) {
		pr_info("[SCP] sensor id not in sensor freq table\n");
		return;
	}

	mutex_lock(&scp_register_sensor_mutex);
	if (sensor_type_table[sensor_id].feature == sensor_id)
		sensor_type_table[sensor_id].enable = 0;
	for (i = 0; i < NUM_SENSOR_TYPE; i++) {
		if (sensor_type_table[i].enable)
			feature_enable = true;
	}
	scp_control_feature(id, feature_enable);
	mutex_unlock(&scp_register_sensor_mutex);
}
EXPORT_SYMBOL_GPL(scp_deregister_sensor);

/*
 * Single entry point for the sensorhub side to enable/disable the SENS
 * feature.  The public MT6895 tree has no such symbol; it is provided here
 * because the beryl sensor stack references it.  DVFS is compiled out, so
 * this only maintains the feature bookkeeping.
 */
int sensor_control_scp(bool enable)
{
	scp_control_feature(SENS_FEATURE_ID, enable);
	return 0;
}
EXPORT_SYMBOL_GPL(sensor_control_scp);

/* -------------------------------------------------------------------------
 * awake / status helpers used by other files
 * ---------------------------------------------------------------------- */
void scp_reset_awake_counts(void)
{
	int i;

	for (i = 0; i < SCP_CORE_TOTAL; i++)
		scp_awake_counts[i] = 0;
}

void scp_awake_init(void)
{
	scp_reset_awake_counts();
}

void set_scp_mpu(void)
{
	/* no EMI MPU provider on beryl */
}

/* -------------------------------------------------------------------------
 * mbox / IPI tables from DT
 * ---------------------------------------------------------------------- */
static bool scp_ipi_table_init(struct mtk_mbox_device *mbdev,
		struct platform_device *pdev)
{
	enum table_item_num {
		send_item_num = 3,
		recv_item_num = 4
	};
	struct device_node *np = pdev->dev.of_node;
	u32 i, ret, mbox_id, recv_opt;
	u32 max_chan = 0;
	int count;

	ret = scp_dt_read_u32(np, "mbox-count", "mbox_count", &mbdev->count);
	if (ret || !mbdev->count) {
		pr_notice("[SCP] mbox count not found\n");
		return false;
	}

	count = scp_dt_count_u32(np, "send-table", "send_table");
	mbdev->send_count = count > 0 ? count / send_item_num : 0;
	if (!mbdev->send_count) {
		pr_notice("[SCP] scp send table not found\n");
		return false;
	}

	count = scp_dt_count_u32(np, "recv-table", "recv_table");
	mbdev->recv_count = count > 0 ? count / recv_item_num : 0;
	if (!mbdev->recv_count) {
		pr_notice("[SCP] scp recv table not found\n");
		return false;
	}

	/* alloc and init scp_mbox_info */
	mbdev->info_table = kvzalloc(sizeof(struct mtk_mbox_info) * mbdev->count,
		GFP_KERNEL);
	if (!mbdev->info_table) {
		pr_notice("[SCP] alloc info table fail\n");
		return false;
	}
	scp_mbox_info = mbdev->info_table;
	for (i = 0; i < mbdev->count; ++i) {
		scp_mbox_info[i].id = i;
		scp_mbox_info[i].slot = 64;
		scp_mbox_info[i].enable = true;
		scp_mbox_info[i].is64d = !(mbox32_mask & BIT(i));
	}

	/* alloc and init send table */
	mbdev->pin_send_table = kvzalloc(
		sizeof(struct mtk_mbox_pin_send) * mbdev->send_count,
		GFP_KERNEL);
	if (!mbdev->pin_send_table) {
		pr_notice("[SCP] alloc send table fail\n");
		return false;
	}
	scp_mbox_pin_send = mbdev->pin_send_table;
	for (i = 0; i < mbdev->send_count; ++i) {
		ret = scp_dt_read_u32_index(np, "send-table", "send_table",
				i * send_item_num, &scp_mbox_pin_send[i].chan_id);
		if (ret) {
			pr_notice("[SCP] cannot get send ipi id (%u)\n", i);
			return false;
		}
		ret = scp_dt_read_u32_index(np, "send-table", "send_table",
				i * send_item_num + 1, &mbox_id);
		if (ret) {
			pr_notice("[SCP] cannot get send mbox id (%u)\n", i);
			return false;
		}
		/* mbox is a bit-field */
		scp_mbox_pin_send[i].mbox = mbox_id;
		ret = scp_dt_read_u32_index(np, "send-table", "send_table",
				i * send_item_num + 2,
				&scp_mbox_pin_send[i].msg_size);
		if (ret) {
			pr_notice("[SCP] cannot get send pin size (%u)\n", i);
			return false;
		}
		if (scp_mbox_pin_send[i].chan_id > max_chan)
			max_chan = scp_mbox_pin_send[i].chan_id;
	}

	/* alloc and init recv table */
	mbdev->pin_recv_table = kvzalloc(
		sizeof(struct mtk_mbox_pin_recv) * mbdev->recv_count,
		GFP_KERNEL);
	if (!mbdev->pin_recv_table) {
		pr_notice("[SCP] alloc recv table fail\n");
		return false;
	}
	scp_mbox_pin_recv = mbdev->pin_recv_table;
	for (i = 0; i < mbdev->recv_count; ++i) {
		ret = scp_dt_read_u32_index(np, "recv-table", "recv_table",
				i * recv_item_num, &scp_mbox_pin_recv[i].chan_id);
		if (ret) {
			pr_notice("[SCP] cannot get recv ipi id (%u)\n", i);
			return false;
		}
		ret = scp_dt_read_u32_index(np, "recv-table", "recv_table",
				i * recv_item_num + 1, &mbox_id);
		if (ret) {
			pr_notice("[SCP] cannot get recv mbox id (%u)\n", i);
			return false;
		}
		scp_mbox_pin_recv[i].mbox = mbox_id;
		ret = scp_dt_read_u32_index(np, "recv-table", "recv_table",
				i * recv_item_num + 2,
				&scp_mbox_pin_recv[i].msg_size);
		if (ret) {
			pr_notice("[SCP] cannot get recv pin size (%u)\n", i);
			return false;
		}
		ret = scp_dt_read_u32_index(np, "recv-table", "recv_table",
				i * recv_item_num + 3, &recv_opt);
		if (ret) {
			pr_notice("[SCP] cannot get recv opt (%u)\n", i);
			return false;
		}
		scp_mbox_pin_recv[i].recv_opt = recv_opt;
		if (scp_mbox_pin_recv[i].chan_id > max_chan)
			max_chan = scp_mbox_pin_recv[i].chan_id;
	}

	/*
	 * The channel table must cover the largest chan id in either table,
	 * not only SCP_IPI_COUNT: beryl advertises send chan 0x38 (audio),
	 * which is larger than SCP_IPI_COUNT (43).
	 */
	scp_ipi_chan_count = max_t(u32, SCP_IPI_COUNT, max_chan + 1);

	/* legacy ipi wrapper, optional (absent on beryl) */
	if (!scp_dt_prop_name(np, "legacy-table", "legacy_table")) {
		pr_info("[SCP] legacy ipi table not present\n");
		return true;
	}

	ret = scp_dt_read_u32_index(np, "legacy-table", "legacy_table", 0,
			&scp_ipi_legacy_id[0].out_id_0);
	ret |= scp_dt_read_u32_index(np, "legacy-table", "legacy_table", 1,
			&scp_ipi_legacy_id[0].out_id_1);
	ret |= scp_dt_read_u32_index(np, "legacy-table", "legacy_table", 2,
			&scp_ipi_legacy_id[0].in_id_0);
	ret |= scp_dt_read_u32_index(np, "legacy-table", "legacy_table", 3,
			&scp_ipi_legacy_id[0].in_id_1);
	ret |= scp_dt_read_u32_index(np, "legacy-table", "legacy_table", 4,
			&scp_ipi_legacy_id[0].out_size);
	ret |= scp_dt_read_u32_index(np, "legacy-table", "legacy_table", 5,
			&scp_ipi_legacy_id[0].in_size);
	if (ret)
		pr_notice("[SCP] legacy table parse incomplete\n");

	scp_ipi_legacy_id[0].msg_0 = vzalloc(
		scp_ipi_legacy_id[0].in_size * MBOX_SLOT_SIZE);
	scp_ipi_legacy_id[0].msg_1 = vzalloc(
		scp_ipi_legacy_id[0].in_size * MBOX_SLOT_SIZE);
	if (!scp_ipi_legacy_id[0].msg_0 || !scp_ipi_legacy_id[0].msg_1) {
		pr_notice("[SCP] legacy msg buffer alloc fail\n");
		return false;
	}

	return true;
}

static int scp_feature_table_probe(struct platform_device *pdev)
{
	enum {
		feature_tbl_item_size = 3
	};
	struct device_node *np = pdev->dev.of_node;
	int i, ret, feature_num;
	u32 feature_id, frequency, core_id;

	feature_num = scp_dt_count_u32(np, "scp-feature-tbl",
			"scp_feature_tbl");
	if (feature_num <= 0) {
		pr_notice("[SCP] scp-feature-tbl not found\n");
		return -1;
	}

	feature_num /= feature_tbl_item_size;

	for (i = 0; i < feature_num; ++i) {
		ret = scp_dt_read_u32_index(np, "scp-feature-tbl",
				"scp_feature_tbl",
				i * feature_tbl_item_size, &feature_id);
		if (ret) {
			pr_notice("[SCP] %s: can't get feature id(%d)\n",
				__func__, i);
			return -1;
		}

		if (i >= NUM_FEATURE_ID || feature_id != feature_table[i].feature) {
			pr_notice("[SCP] %s: feature id mismatch(%u:%d)\n",
				__func__, feature_id,
				i < NUM_FEATURE_ID ?
					(int)feature_table[i].feature : -1);
			continue;
		}

		ret = scp_dt_read_u32_index(np, "scp-feature-tbl",
				"scp_feature_tbl",
				i * feature_tbl_item_size + 1, &frequency);
		if (ret) {
			pr_notice("[SCP] %s: can't get frequency(%d)\n",
				__func__, i);
			return -1;
		}
		feature_table[i].freq = frequency;

		ret = scp_dt_read_u32_index(np, "scp-feature-tbl",
				"scp_feature_tbl",
				i * feature_tbl_item_size + 2, &core_id);
		if (ret) {
			pr_notice("[SCP] %s: can't get core_id(%d)\n",
				__func__, i);
			return -1;
		}
		feature_table[i].sys_id = core_id;
	}
	return 0;
}

/* -------------------------------------------------------------------------
 * platform driver
 * ---------------------------------------------------------------------- */
static int scp_map_reg(struct platform_device *pdev, int index,
		void __iomem **dst, const char *name, unsigned int *size)
{
	struct resource *res;

	res = platform_get_resource(pdev, IORESOURCE_MEM, index);
	if (!res) {
		pr_notice("[SCP] resource %d (%s) missing\n", index, name);
		*dst = NULL;
		return -ENODEV;
	}
	*dst = scp_devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR((void const *)*dst)) {
		pr_notice("[SCP] cannot map %s\n", name);
		*dst = NULL;
		return -ENOMEM;
	}
	if (size)
		*size = (unsigned int)resource_size(res);
	return 0;
}

static int scp_device_probe(struct platform_device *pdev)
{
	int ret = 0, i = 0;
	struct device_node *np = pdev->dev.of_node;
	const char *core_status = NULL;
	const char *scp_hwvoter = NULL;
	const char *secure_dump = NULL;
	unsigned int size;

	/* SCP SRAM */
	if (scp_map_reg(pdev, 0, &scpreg.sram, "scp_sram_base", &size))
		return -ENODEV;
	scpreg.total_tcmsize = size;

	if (scp_map_reg(pdev, 1, &scpreg.cfg, "scp_cfgreg", NULL))
		return -ENODEV;
	if (scp_map_reg(pdev, 2, &scpreg.clkctrl, "scp_clkreg", NULL))
		return -ENODEV;
	if (scp_map_reg(pdev, 3, &scpreg.cfg_core0, "scp_cfgreg_core0", NULL))
		return -ENODEV;
	/* core1 is optional on a single-core part */
	if (scp_map_reg(pdev, 4, &scpreg.cfg_core1, "scp_cfgreg_core1", NULL))
		pr_notice("[SCP] core1 registers not mapped\n");
	if (scp_map_reg(pdev, 5, &scpreg.bus_tracker, "scp_bus_tracker", NULL))
		pr_notice("[SCP] bus tracker not mapped\n");
	if (scp_map_reg(pdev, 6, &scpreg.l1cctrl, "scp_l1creg", NULL))
		pr_notice("[SCP] L1C registers not mapped\n");
	if (scp_map_reg(pdev, 7, &scpreg.cfg_sec, "scp_cfgreg_sec", NULL))
		pr_notice("[SCP] secure cfg registers not mapped\n");

	ret = scp_dt_read_u32(np, "scp-sram-size", "scp_sramSize",
			&scpreg.scp_tcmsize);
	if (ret || !scpreg.scp_tcmsize) {
		pr_notice("[SCP] scp-sram-size not found\n");
		return -ENODEV;
	}
	pr_info("[SCP] sram=%u tcmsize=%#x\n", scpreg.total_tcmsize,
		scpreg.scp_tcmsize);

	/* scp core 0 */
	ret = scp_dt_read_string(np, "core-0", "core_0", &core_status);
	if (ret) {
		pr_notice("[SCP] core-0 not found\n");
		return -ENODEV;
	}
	if (strcmp(core_status, "enable") != 0) {
		pr_notice("[SCP] core_0 not enabled\n");
	} else {
		pr_info("[SCP] core_0 enabled\n");
		scp_enable[SCP_A_ID] = 1;
	}

	ret = scp_dt_read_string(np, "scp-hwvoter", "scp_hwvoter",
			&scp_hwvoter);
	if (!ret && scp_hwvoter)
		pr_info("[SCP] scp-hwvoter=%s (hwvoter control not ported)\n",
			scp_hwvoter);
	else
		pr_info("[SCP] scp-hwvoter not present\n");

	ret = scp_dt_read_u32(np, "core-nums", "core_nums",
			&scpreg.core_nums);
	if (ret || !scpreg.core_nums) {
		pr_notice("[SCP] core-nums not found\n");
		return -ENODEV;
	}

	ret = scp_dt_read_u32(np, "twohart", NULL, &scpreg.twohart);
	if (!ret)
		pr_info("[SCP] twohart=%u\n", scpreg.twohart);

	/* secure_dump */
	scpreg.secure_dump = 0;
	ret = scp_dt_read_string(np, "secure-dump", "secure_dump",
			&secure_dump);
	if (!ret && secure_dump &&
	    !strncmp(secure_dump, "enable", strlen("enable"))) {
		pr_info("[SCP] secure dump enabled (secure SMC release path)\n");
		scpreg.secure_dump = 1;
	}

	/* scpinfra (INFRA_IRQ_SET/CLEAR for the awake handshake) */
	{
		struct device_node *infra;
		struct resource res;

		infra = of_find_compatible_node(NULL, NULL, "mediatek,scpinfra");
		if (infra && !of_address_to_resource(infra, 0, &res)) {
			scpreg.scpsys = devm_ioremap(&pdev->dev, res.start,
				resource_size(&res));
			if (!scpreg.scpsys)
				pr_notice("[SCP] cannot map scpinfra\n");
		}
		if (!infra)
			pr_notice("[SCP] no scpinfra node, awake handshake skipped\n");
		of_node_put(infra);
	}

	/* IPC0/IPC1 are the per-core WDT interrupts */
	scpreg.irq0 = platform_get_irq_byname(pdev, "ipc0");
	if (scpreg.irq0 < 0) {
		pr_notice("[SCP] get ipc0 irq failed\n");
	} else {
		ret = request_irq(scpreg.irq0, scp_A_irq_handler,
			IRQF_TRIGGER_NONE, "SCP IPC0", NULL);
		if (ret < 0) {
			pr_notice("[SCP] ipc0 request fail %d %d\n",
				scpreg.irq0, ret);
			scpreg.irq0 = -1;
		} else {
			scp_A_irq0_tasklet.data = scpreg.irq0;
			enable_irq_wake(scpreg.irq0);
		}
	}

	scpreg.irq1 = platform_get_irq_byname(pdev, "ipc1");
	if (scpreg.irq1 < 0) {
		pr_notice("[SCP] get ipc1 irq failed\n");
	} else {
		ret = request_irq(scpreg.irq1, scp_A_irq_handler,
			IRQF_TRIGGER_NONE, "SCP IPC1", NULL);
		if (ret < 0) {
			pr_notice("[SCP] ipc1 request fail %d %d\n",
				scpreg.irq1, ret);
			scpreg.irq1 = -1;
		} else {
			scp_A_irq1_tasklet.data = scpreg.irq1;
			enable_irq_wake(scpreg.irq1);
		}
	}

	/* probe mbox info from DT */
	if (!scp_ipi_table_init(&scp_mboxdev, pdev))
		return -ENODEV;

	/* create the IPI device before any mbox IRQ is live */
	ret = mtk_ipi_device_register(&scp_ipidev, pdev, &scp_mboxdev,
				      scp_ipi_chan_count);
	if (ret) {
		pr_notice("[SCP] ipi_dev_register fail, ret %d\n", ret);
		return -ENODEV;
	}
	driver_init_done = true;

	/*
	 * Register the receive handlers before requesting the mbox IRQs.
	 * If the core was released manually (e.g. scp_release.ko) the READY
	 * IPI is already pending in mbox1, and the level IRQ fires as soon as
	 * request_irq() enables it.  Without a registered pin buffer that
	 * notification would be dropped.
	 */
	if (mbox_check_recv_table(IPI_IN_SCP_READY_0))
		mtk_ipi_register(&scp_ipidev, IPI_IN_SCP_READY_0,
			(void *)scp_A_ready_ipi_handler, NULL, &msg_scp_ready0);
	else
		pr_info("[SCP] no IPI_IN_SCP_READY_0 in recv table\n");

	if (mbox_check_recv_table(IPI_IN_SCP_READY_1))
		mtk_ipi_register(&scp_ipidev, IPI_IN_SCP_READY_1,
			(void *)scp_A_ready_ipi_handler, NULL, &msg_scp_ready1);
	else
		pr_info("[SCP] no IPI_IN_SCP_READY_1 in recv table\n");

	if (mbox_check_recv_table(IPI_IN_SCP_ERROR_INFO_1))
		mtk_ipi_register(&scp_ipidev, IPI_IN_SCP_ERROR_INFO_1,
			(void *)scp_err_info_handler, NULL, msg_scp_err_info1);

	/* create mbox devices */
	pr_info("[SCP] mbox probe: count=%u send=%u recv=%u chan=%u\n",
		scp_mboxdev.count, scp_mboxdev.send_count,
		scp_mboxdev.recv_count, scp_ipi_chan_count);
	for (i = 0; i < scp_mboxdev.count; i++) {
		scp_mbox_info[i].mbdev = &scp_mboxdev;
		/*
		 * Assign slot offsets and IRQ status bits before requesting
		 * the IRQ: a pending READY bit (manual release case) makes the
		 * level IRQ fire immediately in request_irq(), and the ISR
		 * needs the pin table to decode it.
		 */
		mbox_setup_pin_table(i);
		ret = mtk_mbox_probe(pdev, scp_mbox_info[i].mbdev, i);
		if (ret < 0 || scp_mboxdev.info_table[i].irq_num < 0) {
			pr_notice("[SCP] mbox%d probe fail (%d)\n", i, ret);
			continue;
		}
		enable_irq_wake(scp_mboxdev.info_table[i].irq_num);
	}

	/* scp reserved memory (scp_share) */
#if SCP_RESERVED_MEM && IS_ENABLED(CONFIG_OF_RESERVED_MEM)
	ret = scp_reserve_memory_ioremap(pdev);
	if (ret)
		pr_err("[SCP] scp_share mapping failed (%d); sensor data path will not work\n",
			ret);
#endif

	/* scp feature table (informational; DVFS compiled out) */
	ret = scp_feature_table_probe(pdev);
	if (ret)
		pr_notice("[SCP] feature_table_probe failed\n");

	/* scp memorydump sizes */
	memorydump_size_probe(pdev);

	pr_info("[SCP] platform probe done\n");
	return 0;
}

static void scp_device_shutdown(struct platform_device *dev)
{
	system_shutdown = true;
}

static void scp_device_remove(struct platform_device *pdev)
{
	int i;

#if SCP_BOOT_TIME_OUT_MONITOR
	timer_delete_sync(&scp_ready_timer);
#endif

	for (i = 0; i < scp_mboxdev.count; i++) {
		if (scp_mboxdev.info_table &&
		    scp_mboxdev.info_table[i].irq_num > 0)
			free_irq(scp_mboxdev.info_table[i].irq_num,
				&scp_mboxdev.info_table[i]);
	}
	if (scpreg.irq0 > 0)
		free_irq(scpreg.irq0, NULL);
	if (scpreg.irq1 > 0)
		free_irq(scpreg.irq1, NULL);

	driver_init_done = false;

	kvfree(scp_mboxdev.info_table);
	scp_mboxdev.info_table = NULL;
	scp_mbox_info = NULL;
	kvfree(scp_mboxdev.pin_recv_table);
	scp_mboxdev.pin_recv_table = NULL;
	scp_mbox_pin_recv = NULL;
	kvfree(scp_mboxdev.pin_send_table);
	scp_mboxdev.pin_send_table = NULL;
	scp_mbox_pin_send = NULL;

	vfree(scp_ipi_legacy_id[0].msg_0);
	vfree(scp_ipi_legacy_id[0].msg_1);
	scp_ipi_legacy_id[0].msg_0 = NULL;
	scp_ipi_legacy_id[0].msg_1 = NULL;

	if (scp_mem_base_virt) {
		iounmap((void __iomem *)(uintptr_t)scp_mem_base_virt);
		scp_mem_base_virt = 0;
	}
}

static const struct of_device_id scp_of_ids[] = {
	{ .compatible = "mediatek,scp", },
	{}
};
MODULE_DEVICE_TABLE(of, scp_of_ids);

/* -------------------------------------------------------------------------
 * module init/exit
 * ---------------------------------------------------------------------- */
static struct platform_driver mtk_scp_driver = {
	.probe = scp_device_probe,
	.shutdown = scp_device_shutdown,
	.remove = scp_device_remove,
	.driver = {
		.name = "scp-transport",
		.owner = THIS_MODULE,
		.of_match_table = scp_of_ids,
	},
};

static void scp_region_info_refresh_smc(void)
{
	struct arm_smccc_res res;
	struct scp_region_info_st info;
	u32 *words = (u32 *)&info;
	unsigned int i;

	for (i = 0; i < sizeof(info) / sizeof(u32); i++) {
		arm_smccc_smc(0xc2000528UL, 10, i, 0, 0, 0, 0, 0, &res);
		words[i] = (u32)res.a0;
	}

	pr_info("[SCP] SMC region: loader=%#x/%#x firmware=%#x/%#x dram=%#x/%#x backup=%#x size=%#x taskctx=%#x scpctl=%#x\n",
		info.ap_loader_start, info.ap_loader_size,
		info.ap_firmware_start, info.ap_firmware_size,
		info.ap_dram_start, info.ap_dram_size,
		info.ap_dram_backup_start, info.struct_size,
		info.TaskContext_ptr, info.scpctl);
	memcpy_to_scp(scp_region_info, &info, sizeof(info));
	scp_region_info_copy = info;
}

static int __init scp_transport_init(void)
{
	int ret;

	scp_awake_init();
	scp_excep_init();

	scp_workqueue = alloc_workqueue("SCP_WQ", WQ_MEM_RECLAIM, 1);
	if (!scp_workqueue) {
		pr_err("[SCP] cannot create workqueue\n");
		return -ENOMEM;
	}
	INIT_WORK(&scp_A_notify_work.work, scp_A_notify_ws);

#if SCP_BOOT_TIME_OUT_MONITOR
	timer_setup(&scp_ready_timer, scp_wait_ready_timeout, 0);
#endif

	ret = platform_driver_register(&mtk_scp_driver);
	if (ret) {
		pr_err("[SCP] platform driver register failed %d\n", ret);
		goto err_wq;
	}

	if (!scp_enable[SCP_A_ID] || !scp_ipidev.ipi_inited) {
		pr_err("[SCP] no usable mediatek,scp node (disabled, absent or probe failed)\n");
		ret = -ENODEV;
		goto err_driver;
	}

	/* capture LK's region info while the SRAM still has it */
	scp_region_info = (struct scp_region_info_st *)(scpreg.sram +
		SCP_REGION_INFO_OFFSET);
	memcpy_from_scp(&scp_region_info_copy, scp_region_info,
		sizeof(scp_region_info_copy));
	pr_info("[SCP] LK region: loader=%#x/%#x firmware=%#x/%#x dram=%#x/%#x\n",
		scp_region_info_copy.ap_loader_start,
		scp_region_info_copy.ap_loader_size,
		scp_region_info_copy.ap_firmware_start,
		scp_region_info_copy.ap_firmware_size,
		scp_region_info_copy.ap_dram_start,
		scp_region_info_copy.ap_dram_size);
	if (fix_region_info)
		scp_region_info_refresh_smc();

	/*
	 * Release the core (or skip if it is already running).  The READY
	 * IPI handlers were registered during probe, so an already-running
	 * SCP can report readiness even before this call returns.
	 */
	if (auto_release) {
		ret = reset_scp(SCP_ALL_ENABLE);
		if (ret) {
			pr_err("[SCP] reset_scp failed %d\n", ret);
			goto err_driver;
		}
	} else {
		pr_info("[SCP] auto_release=0: core A left in reset; "
			"load the sensorhub, then send RESET_RELEASE\n");
	}

	/*
	 * Publish a plain platform device for the sensorhub driver.  beryl has
	 * no DT child node for it, so the sensorhub driver must match on the
	 * device name "mtk-scp-sensorhub".
	 */
	scp_sensorhub_pdev = platform_device_register_simple(
		"mtk-scp-sensorhub", -1, NULL, 0);
	if (IS_ERR(scp_sensorhub_pdev)) {
		ret = PTR_ERR(scp_sensorhub_pdev);
		scp_sensorhub_pdev = NULL;
		pr_err("[SCP] cannot register mtk-scp-sensorhub (%d)\n", ret);
		goto err_driver;
	}
	pr_info("[SCP] registered platform device mtk-scp-sensorhub\n");

	return 0;

err_driver:
	platform_driver_unregister(&mtk_scp_driver);
err_wq:
	destroy_workqueue(scp_workqueue);
	scp_workqueue = NULL;
	return ret;
}

static void __exit scp_transport_exit(void)
{
	if (scp_sensorhub_pdev)
		platform_device_unregister(scp_sensorhub_pdev);

	platform_driver_unregister(&mtk_scp_driver);

	flush_workqueue(scp_workqueue);
	destroy_workqueue(scp_workqueue);
	scp_workqueue = NULL;

	/* never free the SCP: the firmware belongs to LK */
	pr_info("[SCP] transport unloaded (core left running)\n");
}

module_init(scp_transport_init);
module_exit(scp_transport_exit);

MODULE_DESCRIPTION("MediaTek MT6855 SCP sensor transport (beryl)");
MODULE_AUTHOR("beryl mainline port");
MODULE_LICENSE("GPL v2");

// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal mainline shim module for MediaTek CONNAC 1.x Wi-Fi stack
 * (wmt_drv.ko + wmt_chrdev_wifi.ko + wlan_drv_gen4m_6855.ko).
 *
 * Stubs out non-essential Android/vendor telemetry, crash-dump, display
 * notifier, modem-coex, and DVFS hooks so the core hardware drivers can
 * load cleanly on Mainline Linux 7.4.0-rc6.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/notifier.h>
#include <linux/sched/debug.h>
#include <linux/mmc/sdio_func.h>

/* ---- AEE / crash-dump stubs ---- */
void aee_kernel_warning_api_func(const char *file, const int line,
				 const int db_opt, const char *module,
				 const char *msg, ...)
{
	pr_warn("[mtk_wifi_shim] aee_warn %s:%d (%s): %s\n",
		file ? file : "?", line, module ? module : "?",
		msg ? msg : "");
}
EXPORT_SYMBOL(aee_kernel_warning_api_func);

int aee_is_printk_too_much(const char *module)
{
	return 0;
}
EXPORT_SYMBOL(aee_is_printk_too_much);

/* ---- Display notifier stubs ---- */
int mtk_disp_notifier_register(const char *source, struct notifier_block *nb)
{
	return 0;
}
EXPORT_SYMBOL(mtk_disp_notifier_register);

int mtk_disp_notifier_unregister(struct notifier_block *nb)
{
	return 0;
}
EXPORT_SYMBOL(mtk_disp_notifier_unregister);

/* ---- CCCI / MDDP modem coex stubs ---- */
int mtk_ccci_register_md_state_cb(void *cb)
{
	return 0;
}
EXPORT_SYMBOL(mtk_ccci_register_md_state_cb);

int mddp_drv_attach(void *a, void *b)
{
	return -ENODEV;
}
EXPORT_SYMBOL(mddp_drv_attach);

int mddp_drv_detach(void *a)
{
	return 0;
}
EXPORT_SYMBOL(mddp_drv_detach);

bool mddp_check_subfeature(int feature)
{
	return false;
}
EXPORT_SYMBOL(mddp_check_subfeature);

/* ---- DVFSRC / LBAT power-throttling stubs ---- */
unsigned int dvfsrc_get_required_opp_peak_bw(struct device_node *np, int index)
{
	return 0;
}
EXPORT_SYMBOL(dvfsrc_get_required_opp_peak_bw);

void *lbat_user_register(const char *name, unsigned int hv_thd,
			 unsigned int lv1_thd, unsigned int lv2_thd,
			 void (*cb)(unsigned int))
{
	return NULL;
}
EXPORT_SYMBOL(lbat_user_register);

/* ---- connadp (connectivity_build_in_adapter) stubs ---- */
void connectivity_export_show_stack(struct task_struct *tsk, unsigned long *sp)
{
	dump_stack();
}
EXPORT_SYMBOL(connectivity_export_show_stack);

void connectivity_export_dump_thread_state(const char *name)
{
	pr_info("[mtk_wifi_shim] dump_thread_state(%s)\n", name ? name : "?");
}
EXPORT_SYMBOL(connectivity_export_dump_thread_state);

int connectivity_export_mmc_io_rw_direct(struct mmc_card *card, int write,
					 unsigned int fn, unsigned int addr,
					 u8 in, u8 *out)
{
	return -EOPNOTSUPP;
}
EXPORT_SYMBOL(connectivity_export_mmc_io_rw_direct);

void *mtk_wcn_cmb_sdio_pm_cb;
EXPORT_SYMBOL(mtk_wcn_cmb_sdio_pm_cb);

void *mtk_wcn_cmb_sdio_pm_data;
EXPORT_SYMBOL(mtk_wcn_cmb_sdio_pm_data);

int wifi_irq;
EXPORT_SYMBOL(wifi_irq);

void wmt_export_mtk_wcn_cmb_sdio_disable_eirq(void) {}
EXPORT_SYMBOL(wmt_export_mtk_wcn_cmb_sdio_disable_eirq);

void wmt_export_mtk_wcn_sdio_irq_flag_set(int flag) {}
EXPORT_SYMBOL(wmt_export_mtk_wcn_sdio_irq_flag_set);

void wmt_export_platform_bridge_register(void *cb) {}
EXPORT_SYMBOL(wmt_export_platform_bridge_register);

void wmt_export_platform_bridge_unregister(void) {}
EXPORT_SYMBOL(wmt_export_platform_bridge_unregister);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Mainline shim for MediaTek CONNAC 1.x Wi-Fi stack (MT6855)");

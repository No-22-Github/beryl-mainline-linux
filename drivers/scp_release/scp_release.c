// SPDX-License-Identifier: GPL-2.0
/*
 * Release-only SCP experiment for beryl (MT6855).
 *
 * The vendor scp.ko uses the secure MediaTek SIP path when the DT has
 * secure_dump="enable": arm_smccc_smc(0xc2000528, 3, 0, ...) where op 3 is
 * MTK_TINYSYS_SCP_KERNEL_OP_RESET_RELEASE.  This module reproduces exactly
 * that one call.  It writes no SCP register itself.
 *
 * Manual use only, default off:
 *   insmod /root/scp_release.ko release=0   # no-op sanity load
 *   insmod /root/scp_release.ko release=1   # release the core
 *   dmesg | grep scp_release
 *   rmmod scp_release
 *
 * Keep this .ko outside /lib/modules and rootfs.
 */
#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

#define MTK_SIP_TINYSYS_SCP_CONTROL	0xc2000528UL
#define MTK_TINYSYS_SCP_OP_RESET_RELEASE	3
#define MTK_TINYSYS_SCP_OP_WDT_SET	6

static bool release;
module_param(release, bool, 0444);
MODULE_PARM_DESC(release, "Actually send the RESET_RELEASE SMC (default off)");

static bool wdt;
module_param(wdt, bool, 0444);
MODULE_PARM_DESC(wdt, "Send WDT_SET for core0 instead of RESET_RELEASE");

static unsigned long smc_fn = MTK_SIP_TINYSYS_SCP_CONTROL;
module_param(smc_fn, ulong, 0444);
MODULE_PARM_DESC(smc_fn, "Raw SMC function id (default SCP control)");

static uint smc_op;
module_param(smc_op, uint, 0444);
MODULE_PARM_DESC(smc_op, "Send this raw SMC op instead (0 = disabled)");

static uint smc_arg;
module_param(smc_arg, uint, 0444);
MODULE_PARM_DESC(smc_arg, "Raw SMC argument 2 for smc_op");

static uint smc_arg2;
module_param(smc_arg2, uint, 0444);
MODULE_PARM_DESC(smc_arg2, "Raw SMC argument 3 for smc_op");

static uint smc_arg3;
module_param(smc_arg3, uint, 0444);
MODULE_PARM_DESC(smc_arg3, "Raw SMC argument 4 for smc_op");

static uint smc_count = 1;
module_param(smc_count, uint, 0444);
MODULE_PARM_DESC(smc_count, "Number of consecutive arguments to send");

static int __init scp_release_init(void)
{
	struct arm_smccc_res res;
	unsigned int i;

	if (smc_op) {
		for (i = 0; i < smc_count; i++) {
			arm_smccc_smc(smc_fn, smc_op, smc_arg + i, smc_arg2,
				      smc_arg3, 0, 0, 0, &res);
			pr_info("scp_release: smc fn=%#lx op=%u a2=%u a3=%u a4=%u -> a0=%lu a1=%lu a2=%lu a3=%lu\n",
				smc_fn, smc_op, smc_arg + i, smc_arg2,
				smc_arg3, res.a0, res.a1, res.a2, res.a3);
		}
		return 0;
	}

	if (wdt) {
		pr_info("scp_release: sending SMC 0x%lx op %u (WDT_SET core0)\n",
			MTK_SIP_TINYSYS_SCP_CONTROL, MTK_TINYSYS_SCP_OP_WDT_SET);
		arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
			      MTK_TINYSYS_SCP_OP_WDT_SET,
			      0, 0, 0, 0, 0, 0, &res);
		pr_info("scp_release: WDT SMC returned a0=%lu a1=%lu a2=%lu a3=%lu\n",
			res.a0, res.a1, res.a2, res.a3);
		return 0;
	}

	if (!release) {
		pr_info("scp_release: release=0, no SMC sent\n");
		return 0;
	}

	pr_info("scp_release: sending SMC 0x%lx op %u (RESET_RELEASE)\n",
		MTK_SIP_TINYSYS_SCP_CONTROL, MTK_TINYSYS_SCP_OP_RESET_RELEASE);
	arm_smccc_smc(MTK_SIP_TINYSYS_SCP_CONTROL,
		      MTK_TINYSYS_SCP_OP_RESET_RELEASE,
		      0, 0, 0, 0, 0, 0, &res);
	pr_info("scp_release: SMC returned a0=%lu a1=%lu a2=%lu a3=%lu\n",
		res.a0, res.a1, res.a2, res.a3);

	/* Give the SCP a moment to start before the probe runs again. */
	mdelay(100);
	pr_info("scp_release: done\n");
	return 0;
}

static void __exit scp_release_exit(void)
{
	pr_info("scp_release: unloaded\n");
}

module_init(scp_release_init);
module_exit(scp_release_exit);

MODULE_DESCRIPTION("Release-only MT6855 SCP SMC experiment (beryl)");
MODULE_AUTHOR("beryl mainline port");
MODULE_LICENSE("GPL");

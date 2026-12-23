// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal MT6855 GPU platform glue for PowerVR DDK 25.1 (beryl mainline 7.4).
 *
 * Stock MT6855 runs with gpueb-support=1: LK preloads the GPUEB companion MCU
 * at 0x13c00000, which writes its session IPI magic to GPR 0x13c5fd50 and
 * handles the full GPU power-on sequence (VGPU/VSRAM, MFG1/2, MFGPLL, MFG_RPC
 * sleep-protection release, HWAPM, and RGX bus security) on a single
 * CMD_POWER_CONTROL(POWER_ON) mailbox IPI.
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>

#include "rgxdevice.h"
#include "osfunc.h"
#include "pvrsrv.h"
#include "rgxinit.h"
#include "mtk_mfgsys.h"

#define GPUEB_MBOX_MEM_PAGE	0x13C5F000UL
#define GPUEB_GPR_IPI_MAGIC_OFF	(0xD1C + 0x34)	/* 0x13c5fd50 */
#define GPUEB_MBOX0_BASE_OFF	0xD80		/* 0x13c5fd80 */
#define GPUEB_MBOX0_SEND_OFF	(GPUEB_MBOX0_BASE_OFF + 0x10) /* pin 1 */
#define GPUEB_MBOX0_RECV_OFF	(GPUEB_MBOX0_BASE_OFF + 0xD8) /* pin 1 */

#define GPUEB_MBOX_CTRL_PAGE	0x13C62000UL
#define GPUEB_MBOX_SET_OFF	0x04
#define GPUEB_MBOX_CLR_OFF	0x74
#define GPUEB_MBOX_RECV_STA_OFF	0x78
#define GPUEB_PIN_GPUFREQ	BIT(1)

#define GPUEB_CMD_POWER_CONTROL	6U

static DEFINE_MUTEX(g_mfg_lock);
static bool g_mfg_powered;

static int beryl_gpueb_power_control(bool on)
{
	void __iomem *mbox_mem, *mbox_ctrl;
	u32 msg[8] = {}, reply[8] = {};
	u32 ipi_magic;
	int i;

	mbox_mem = ioremap(GPUEB_MBOX_MEM_PAGE, 0x1000);
	mbox_ctrl = ioremap(GPUEB_MBOX_CTRL_PAGE, 0x1000);
	if (!mbox_mem || !mbox_ctrl) {
		if (mbox_mem)
			iounmap(mbox_mem);
		if (mbox_ctrl)
			iounmap(mbox_ctrl);
		return -ENOMEM;
	}

	ipi_magic = readl(mbox_mem + GPUEB_GPR_IPI_MAGIC_OFF);

	if (readl(mbox_ctrl + GPUEB_MBOX_RECV_STA_OFF) & GPUEB_PIN_GPUFREQ)
		writel(GPUEB_PIN_GPUFREQ, mbox_ctrl + GPUEB_MBOX_CLR_OFF);

	/* struct mtk_mfg_ipi_msg layout: magic, cmd, target, reserved, u.power_state */
	msg[0] = ipi_magic;
	msg[1] = GPUEB_CMD_POWER_CONTROL;
	msg[2] = 0;
	msg[3] = 0;
	msg[4] = on ? 1U : 0U;

	for (i = 0; i < 8; i++)
		writel(msg[i], mbox_mem + GPUEB_MBOX0_SEND_OFF + i * 4);
	wmb();

	writel(GPUEB_PIN_GPUFREQ, mbox_ctrl + GPUEB_MBOX_SET_OFF);

	for (i = 0; i < 1000; i++) {
		if (readl(mbox_ctrl + GPUEB_MBOX_RECV_STA_OFF) & GPUEB_PIN_GPUFREQ)
			break;
		udelay(100);
	}
	if (i == 1000) {
		pr_err("pvrsrvkm-mt6855: GPUEB POWER_%s IPI timeout (magic=0x%08x)\n",
		       on ? "ON" : "OFF", ipi_magic);
		iounmap(mbox_mem);
		iounmap(mbox_ctrl);
		return -ETIMEDOUT;
	}

	for (i = 0; i < 8; i++)
		reply[i] = readl(mbox_mem + GPUEB_MBOX0_RECV_OFF + i * 4);
	writel(GPUEB_PIN_GPUFREQ, mbox_ctrl + GPUEB_MBOX_CLR_OFF);

	iounmap(mbox_mem);
	iounmap(mbox_ctrl);

	if ((int)reply[4] < 0) {
		pr_err("pvrsrvkm-mt6855: GPUEB POWER_%s rejected: ret=%d (magic=0x%08x)\n",
		       on ? "ON" : "OFF", (int)reply[4], ipi_magic);
		return -EIO;
	}

	pr_info("pvrsrvkm-mt6855: GPUEB POWER_%s ok (count=%d, magic=0x%08x)\n",
		on ? "ON" : "OFF", (int)reply[4], ipi_magic);
	return 0;
}

static int beryl_mfg_power_on(void)
{
	int ret = 0;

	mutex_lock(&g_mfg_lock);
	if (!g_mfg_powered) {
		ret = beryl_gpueb_power_control(true);
		if (!ret)
			g_mfg_powered = true;
	}
	mutex_unlock(&g_mfg_lock);
	return ret;
}

PVRSRV_ERROR MTKSysPrePowerState(IMG_HANDLE hSysData,
	PVRSRV_SYS_POWER_STATE eNewPowerState,
	PVRSRV_SYS_POWER_STATE eCurrentPowerState,
	PVRSRV_POWER_FLAGS ePwrFlags)
{
	PVR_UNREFERENCED_PARAMETER(hSysData);
	PVR_UNREFERENCED_PARAMETER(ePwrFlags);

	if (eNewPowerState == PVRSRV_SYS_POWER_STATE_ON &&
	    eCurrentPowerState != PVRSRV_SYS_POWER_STATE_ON) {
		if (beryl_mfg_power_on())
			return PVRSRV_ERROR_DEVICE_POWER_CHANGE_FAILURE;
	}
	/* Always-on policy: keep GPU powered once initialized */
	return PVRSRV_OK;
}

PVRSRV_ERROR MTKSysPostPowerState(IMG_HANDLE hSysData,
	PVRSRV_SYS_POWER_STATE eNewPowerState,
	PVRSRV_SYS_POWER_STATE eCurrentPowerState,
	PVRSRV_POWER_FLAGS ePwrFlags)
{
	PVR_UNREFERENCED_PARAMETER(hSysData);
	PVR_UNREFERENCED_PARAMETER(ePwrFlags);

	if (eNewPowerState == PVRSRV_SYS_POWER_STATE_ON &&
	    eCurrentPowerState != PVRSRV_SYS_POWER_STATE_ON) {
		if (beryl_mfg_power_on())
			return PVRSRV_ERROR_DEVICE_POWER_CHANGE_FAILURE;
	}
	return PVRSRV_OK;
}

PVRSRV_ERROR MTKMFGSystemInit(void)
{
	return beryl_mfg_power_on() ? PVRSRV_ERROR_INIT_FAILURE : PVRSRV_OK;
}

void MTKMFGSystemDeInit(void)
{
	mutex_lock(&g_mfg_lock);
	if (g_mfg_powered) {
		beryl_gpueb_power_control(false);
		g_mfg_powered = false;
	}
	mutex_unlock(&g_mfg_lock);
}

PVRSRV_ERROR MTKRGXDeviceInit(PVRSRV_DEVICE_CONFIG *psDevConfig)
{
	PVR_UNREFERENCED_PARAMETER(psDevConfig);
	return beryl_mfg_power_on() ? PVRSRV_ERROR_INIT_FAILURE : PVRSRV_OK;
}

PVRSRV_ERROR MTKRGXDeviceDeInit(PVRSRV_DEVICE_CONFIG *psDevConfig)
{
	PVR_UNREFERENCED_PARAMETER(psDevConfig);
	return PVRSRV_OK;
}

unsigned int (*mtk_get_gpu_memory_usage_fp)(void);
bool (*mtk_dump_gpu_memory_usage_fp)(void);

void MTKFWDump(void)
{
}
EXPORT_SYMBOL(MTKFWDump);
MODULE_DESCRIPTION("PowerVR DDK 25.1 kernel driver for MT6855 (beryl)");

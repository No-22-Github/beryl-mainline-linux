/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __MTK_MFGSYS_H__
#define __MTK_MFGSYS_H__

#include "img_types.h"
#include "img_defs.h"
#include "pvrsrv_error.h"
#include "pvrsrv_device.h"
#include "servicesext.h"

#define SYS_RGX_OF_COMPATIBLE               "mediatek,rgx"
#define RGX_HW_CORE_CLOCK_SPEED             (480000000)
#define SYS_RGX_ACTIVE_POWER_LATENCY_MS     (32)

PVRSRV_ERROR MTKRGXDeviceInit(PVRSRV_DEVICE_CONFIG *psDevConfig);
PVRSRV_ERROR MTKRGXDeviceDeInit(PVRSRV_DEVICE_CONFIG *psDevConfig);
PVRSRV_ERROR MTKSysPrePowerState(IMG_HANDLE hSysData,
	PVRSRV_SYS_POWER_STATE eNewPowerState,
	PVRSRV_SYS_POWER_STATE eCurrentPowerState,
	PVRSRV_POWER_FLAGS ePwrFlags);
PVRSRV_ERROR MTKSysPostPowerState(IMG_HANDLE hSysData,
	PVRSRV_SYS_POWER_STATE eNewPowerState,
	PVRSRV_SYS_POWER_STATE eCurrentPowerState,
	PVRSRV_POWER_FLAGS ePwrFlags);
PVRSRV_ERROR MTKMFGSystemInit(void);
void MTKMFGSystemDeInit(void);
void MTKFWDump(void);

#endif /* __MTK_MFGSYS_H__ */

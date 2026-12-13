/* SPDX-License-Identifier: GPL-2.0 */
/*
 * beryl_pmif - shared access to the MT6855 AP PMIF SWINF2 byte channel.
 *
 * wmt_drv, mt6363_keys, mt6369_vtp and mt6685_rtc all reach the PMIC through
 * the same AP-side channel at 0x1c804000 (SWINF2, 0x0880..0x08a8).  Every
 * access must go through these helpers so that the channel-idle check and the
 * following ACC write can never interleave with another module's transaction.
 */
#ifndef _BERYL_PMIF_H
#define _BERYL_PMIF_H

#include <linux/types.h>

int beryl_pmif_read8(u8 sid, u16 addr, u8 *val);
int beryl_pmif_write8(u8 sid, u16 addr, u8 val);
int beryl_pmif_update_bits(u8 sid, u16 addr, u8 mask, u8 val);

#endif /* _BERYL_PMIF_H */

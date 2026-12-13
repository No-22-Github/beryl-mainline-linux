/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2020 MediaTek Inc.
 *
 * Ported note: the vendor version defined the mbox/IPI device objects and the
 * pin pointers inside this header, which only worked because it was included
 * from one translation unit.  Here the header only declares them; the
 * definitions live in scp_ipi_table.c so that scp_helper.c and
 * scp_wrapper_ipi.c can share the same objects.
 */

#ifndef _SCP_IPI_TABLE_H_
#define _SCP_IPI_TABLE_H_

#include "scp_mbox_layout.h"
#include "scp_ipi_pin.h"

extern struct mtk_mbox_info *scp_mbox_info;
extern struct mtk_mbox_pin_recv *scp_mbox_pin_recv;
extern struct mtk_mbox_pin_send *scp_mbox_pin_send;

extern struct mtk_mbox_device scp_mboxdev;
extern struct mtk_ipi_device scp_ipidev;

#endif

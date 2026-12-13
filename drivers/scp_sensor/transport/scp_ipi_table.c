// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2020 MediaTek Inc.
 *
 * Definitions of the SCP mbox and IPI devices (split out of scp_ipi_table.h
 * so more than one translation unit can include the header).
 */

#include <linux/module.h>
#include "scp_ipi_table.h"
#include "scp_helper.h"

struct mtk_mbox_info *scp_mbox_info;
struct mtk_mbox_pin_recv *scp_mbox_pin_recv;
struct mtk_mbox_pin_send *scp_mbox_pin_send;

struct mtk_mbox_device scp_mboxdev = {
	.name = "scp_mboxdev",
	.pin_recv_table = NULL,
	.pin_send_table = NULL,
	.info_table = NULL,
	.count = 0,
	.recv_count = 0,
	.send_count = 0,
	.post_cb = (mbox_rx_cb_t)scp_clr_spm_reg,
};

struct mtk_ipi_device scp_ipidev = {
	.name = "scp_ipidev",
	.id = IPI_DEV_SCP,
	.mbdev = &scp_mboxdev,
	.pre_cb = (ipi_tx_cb_t)scp_awake_lock,
	.post_cb = (ipi_tx_cb_t)scp_awake_unlock,
	.prdata = 0,
};
EXPORT_SYMBOL(scp_ipidev);

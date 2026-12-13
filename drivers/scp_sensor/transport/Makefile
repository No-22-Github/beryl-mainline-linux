# SPDX-License-Identifier: GPL-2.0
#
# Out-of-tree SCP transport for beryl (MT6855).  Build with
# scripts/build_scp_transport.sh (stages transport/ + include/ into a scratch
# tree and points M= at transport/).
#
# The module is manual-insmod only and is never placed in prebuilt/modules.

obj-m := beryl_scp_transport.o

beryl_scp_transport-y := \
	mtk-mbox.o \
	mtk_tinysys_ipi.o \
	scp_ipi_table.o \
	scp_helper.o \
	scp_wrapper_ipi.o \
	scp_awake.o \
	scp_irq.o \
	scp_feature_table.o \
	scp_excep.o

# Headers are staged next to transport/ (see scripts/build_scp_transport.sh).
ccflags-y += -I$(src)/../include

# Do not depend on any in-tree MTK Kconfig symbol: the vendor options
# (CONFIG_MTK_TINYSYS_SCP_*, CONFIG_MTK_IPI, CONFIG_MTK_MBOX) do not exist on
# this mainline tree.  Feature switches live in scp_feature_define.h.
ccflags-y += -Wno-missing-prototypes

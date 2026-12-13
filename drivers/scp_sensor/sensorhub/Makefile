# SPDX-License-Identifier: GPL-2.0
#
# MT6855 (beryl) SCP sensor-hub transport and IIO frontend.
#
# Ported from the MT6895 mainline port (drivers/misc/mediatek/sensor/2.0/
# sensorhub) to the beryl SCP transport module.  Builds a single composite
# module, beryl_sensorhub.ko, which links against the transport module's
# Module.symvers (the orchestrator passes KBUILD_EXTRA_SYMBOLS).
#
# sensorhub_hf.c is deliberately not ported: it implements the Android
# /dev/hf_manager multiplexer.  sensorhub_hf_stub.c provides the three no-op
# entry points that the rest of this port still calls, so /dev/hf_manager
# stays out of this port.
obj-m += beryl_sensorhub.o

beryl_sensorhub-y := \
	tiny_crc8.o \
	ready.o \
	ipi_comm.o \
	sensor_comm.o \
	sensor_list.o \
	share_memory.o \
	timesync.o \
	sensorhub_main.o \
	sensorhub_iio.o \
	sensorhub_hf_stub.o

# Local sensorhub headers (quoted includes already resolve next to the
# sources) and the transport's public headers (scp.h, scp_ipi.h,
# mtk_tinysys_ipi.h, mtk-mbox.h).
ccflags-y += -I$(src)
ccflags-y += -I$(src)/../include

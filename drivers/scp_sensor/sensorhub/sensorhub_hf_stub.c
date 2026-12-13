// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2024 The Linux Foundation
 *
 * Stubs for the Android /dev/hf_manager multiplexer.
 *
 * The MT6895 reference port ships sensorhub_hf.c, which registers the hub as
 * an hf_device so the Android sensor HAL can read it through /dev/hf_manager.
 * That stack (hf_manager.ko, hf_device, hf_manager_create) is Android-only,
 * depends on vendor KMI and is not part of this mainline port, so it is not
 * built here. sensorhub_main.c and sensorhub_iio.c still call the three
 * sensorhub_hf_* entry points; these no-ops keep those call sites unchanged
 * and make the omission explicit.
 */

#include <linux/errno.h>
#include <linux/kernel.h>

#include "sensorhub.h"

int sensorhub_hf_init(void)
{
	return -ENODEV;
}

void sensorhub_hf_exit(void)
{
}

void sensorhub_hf_report(const struct sensorhub_sample *s)
{
}

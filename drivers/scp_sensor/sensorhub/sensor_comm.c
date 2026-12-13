// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2020 MediaTek Inc.
 *
 * Sensor-hub control protocol. Every control command carries a wrapping
 * 8-bit sequence number, a CRC8 over the first four header bytes and a
 * 4-byte-aligned payload. The SCP answers with an 8-byte ACK that must match
 * sequence, sensor type and command, and must report success.
 */

#define pr_fmt(fmt) "sensor_comm " fmt

#include <linux/err.h>
#include <linux/device.h>
#include <linux/printk.h>
#include <linux/atomic.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/stddef.h>
#include <linux/timekeeping.h>

#include "tiny_crc8.h"
#include "sensor_comm.h"
#include "ready.h"

struct sensor_notify_handle {
	void (*handler)(struct sensor_comm_notify *n, void *private_data);
	void *private_data;
};

static bool scp_status;
static DEFINE_MUTEX(sensor_comm_lock);
static atomic_t sensor_comm_sequence;
static int fail_streak;
static
struct sensor_notify_handle sens_notify_handle[MAX_SENS_COMM_NOTIFY_CMD];

/*
 * Anti-storm guard.  Do not permanently latch scp_status on a run of
 * failures: the SCP may need a few retries while its sensor task starts, and
 * latching would require a ready notification that this same failure prevents.
 */
#define SENSOR_COMM_MAX_FAIL_STREAK 12

static void sensor_comm_note_result(int ret)
{
	if (ret >= 0) {
		fail_streak = 0;
		return;
	}

	if (++fail_streak < SENSOR_COMM_MAX_FAIL_STREAK)
		return;

	pr_err_ratelimited("sensor comms: %d consecutive failures\n",
		fail_streak);
	fail_streak = 0;
}

static void sensor_comm_notify_handler(int id, void *data, unsigned int len)
{
	uint8_t crc = 0;
	struct sensor_comm_notify *notify = data;
	struct sensor_notify_handle *handle = NULL;

	crc = tiny_crc8((uint8_t *)notify, offsetof(typeof(*notify), crc8));
	if (notify->crc8 != crc) {
		pr_err("unrecognized packet %u %u %u %u %u %u\n",
			notify->sequence, notify->sensor_type, notify->command,
			notify->length, notify->crc8, crc);
		return;
	}
	if (sizeof(*notify) != len)
		return;
	if (notify->command >= MAX_SENS_COMM_NOTIFY_CMD)
		return;
	handle = &sens_notify_handle[notify->command];
	if (!handle->handler)
		return;
	handle->handler(notify, handle->private_data);
}

static int sensor_comm_ctrl_seq_send(struct sensor_comm_ctrl *ctrl,
		unsigned int size, u8 sequence)
{
	int ret = 0;
	uint8_t crc = 0;
	struct sensor_comm_ack ack;

	memset(&ack, 0, sizeof(ack));
	ctrl->sequence = sequence;
	ctrl->crc8 = tiny_crc8((uint8_t *)ctrl, offsetof(typeof(*ctrl), crc8));
	ret = ipi_comm_sync(get_ctrl_id(), (unsigned char *)ctrl, size,
		(unsigned char *)&ack, sizeof(ack));
	if (ret < 0)
		return ret;
	crc = tiny_crc8((uint8_t *)&ack, offsetof(typeof(ack), crc8));
	if (ack.crc8 != crc) {
		pr_err("unrecognized packet %u %u %u %u %u %u\n",
			ack.sequence, ack.sensor_type, ack.command,
			ack.ret_val, ack.crc8, crc);
		return -EBADMSG;
	}
	if (ctrl->sequence != ack.sequence)
		return -EILSEQ;
	if (ctrl->sensor_type != ack.sensor_type)
		return -EPROTO;
	if (ctrl->command != ack.command)
		return -EPROTO;
	if (ack.ret_val < 0)
		return -EREMOTEIO;
	return 0;
}

int sensor_comm_ctrl_send(struct sensor_comm_ctrl *ctrl, unsigned int size)
{
	int retry = 0, ret = 0;
	u8 sequence;
	/*
	 * Downstream retries 10 times. Each failed attempt costs the full ACK
	 * timeout, so a firmware/protocol mismatch would stall this workqueue
	 * for a second per command; 3 keeps a bounded worst case while still
	 * absorbing transient SCP busy conditions.
	 */
	const int max_retry = 3;
	const int64_t timeout = 10000000000LL;
	int64_t start_time = 0, duration = 0;

	start_time = ktime_get_boottime_ns();
	mutex_lock(&sensor_comm_lock);
	if (!READ_ONCE(scp_status)) {
		mutex_unlock(&sensor_comm_lock);
		pr_err_ratelimited("dropped comm %u %u\n",
			ctrl->sensor_type, ctrl->command);
		return -ENODEV;
	}

	/*
	 * One logical command uses one sequence number.  The SCP rejects a
	 * retry that changes the sequence, so keep it across all attempts and
	 * only advance the shared counter after an ACK.
	 */
	sequence = (u8)atomic_read(&sensor_comm_sequence);
	do {
		ret = sensor_comm_ctrl_seq_send(ctrl, size, sequence);
		/*
		 * -ENODEV means the receive callbacks are not registered yet;
		 * retrying cannot help and each attempt would stall for the
		 * full ACK timeout.
		 */
		if (ret == -ENODEV)
			break;
	} while (retry++ < max_retry && ret < 0);

	if (ret >= 0)
		atomic_inc(&sensor_comm_sequence);
	mutex_unlock(&sensor_comm_lock);

	duration = ktime_get_boottime_ns() - start_time;
	if (duration > timeout)
		pr_notice("running time %lld, type %u, cmd %u, retries %d\n",
			duration, ctrl->sensor_type, ctrl->command, retry);
	sensor_comm_note_result(ret);
	return ret;
}

int sensor_comm_notify(struct sensor_comm_notify *notify)
{
	int ret;

	mutex_lock(&sensor_comm_lock);
	if (!READ_ONCE(scp_status)) {
		mutex_unlock(&sensor_comm_lock);
		pr_err_ratelimited("dropped comm %u %u\n",
			notify->sensor_type, notify->command);
		return -ENODEV;
	}

	notify->sequence = (u8)atomic_read(&sensor_comm_sequence);
	notify->crc8 =
		tiny_crc8((uint8_t *)notify, offsetof(typeof(*notify), crc8));
	ret = ipi_comm_noack(get_notify_id(), (unsigned char *)notify,
		sizeof(*notify));
	if (ret >= 0)
		atomic_inc(&sensor_comm_sequence);
	mutex_unlock(&sensor_comm_lock);
	return ret;
}

/*
 * no need check scp_status due to send ready to scp.
 */
int sensor_comm_notify_bypass(struct sensor_comm_notify *notify)
{
	int ret;

	mutex_lock(&sensor_comm_lock);
	notify->sequence = (u8)atomic_read(&sensor_comm_sequence);
	notify->crc8 =
		tiny_crc8((uint8_t *)notify, offsetof(typeof(*notify), crc8));
	ret = ipi_comm_noack(get_notify_id(), (unsigned char *)notify,
		sizeof(*notify));
	if (ret >= 0)
		atomic_inc(&sensor_comm_sequence);
	mutex_unlock(&sensor_comm_lock);
	return ret;
}

void sensor_comm_notify_handler_register(uint8_t cmd,
		void (*f)(struct sensor_comm_notify *n, void *private_data),
		void *private_data)
{
	if (cmd >= MAX_SENS_COMM_NOTIFY_CMD)
		return;

	sens_notify_handle[cmd].private_data = private_data;
	sens_notify_handle[cmd].handler = f;
}

void sensor_comm_notify_handler_unregister(uint8_t cmd)
{
	if (cmd >= MAX_SENS_COMM_NOTIFY_CMD)
		return;

	sens_notify_handle[cmd].handler = NULL;
	sens_notify_handle[cmd].private_data = NULL;
}

static int sensor_comm_ready_notifier_call(struct notifier_block *this,
		unsigned long event, void *ptr)
{
	fail_streak = 0;
	WRITE_ONCE(scp_status, !!event);
	return NOTIFY_DONE;
}

static struct notifier_block sensor_comm_ready_notifier = {
	.notifier_call = sensor_comm_ready_notifier_call,
	.priority = READY_HIGHESTPRI,
};

int sensor_comm_init(void)
{
	int ret;

	atomic_set(&sensor_comm_sequence, 0);
	fail_streak = 0;
	/* Fresh state, in case the driver is re-probed after an unload. */
	WRITE_ONCE(scp_status, false);
	ret = ipi_comm_init();
	if (ret < 0)
		return ret;

	/*
	 * Register the receive callbacks as early as possible.  The transport
	 * probe initialises the IPI device before this module can bind, so this
	 * normally succeeds even while SCP core A is still held in reset.  If
	 * it fails (sensorhub loaded before the transport), the SCP_EVENT_READY
	 * path in ready.c retries it.
	 */
	ret = ipi_comm_register_handlers();
	if (ret < 0)
		pr_info("sensor IPI registration deferred until SCP ready: %d\n",
			ret);

	ipi_comm_notify_handler_register(sensor_comm_notify_handler);
	sensor_ready_notifier_chain_register(&sensor_comm_ready_notifier);
	return 0;
}

/*
 * Diagnostic override used by the sensorhub "boot_now" parameter.  It lets
 * the control/list path run before the SCP has reported sensor-hub ready so
 * the protocol can be exercised independently of the READY handshake.
 */
void sensor_comm_force_status(bool status)
{
	fail_streak = 0;
	WRITE_ONCE(scp_status, status);
	pr_info("sensor comm status forced to %d\n", status);
}

void sensor_comm_set_sequence(u8 sequence)
{
	atomic_set(&sensor_comm_sequence, sequence);
	pr_info("sensor comm sequence set to %u\n", sequence);
}

void sensor_comm_exit(void)
{
	sensor_ready_notifier_chain_unregister(&sensor_comm_ready_notifier);
	ipi_comm_notify_handler_unregister();
	ipi_comm_exit();
}

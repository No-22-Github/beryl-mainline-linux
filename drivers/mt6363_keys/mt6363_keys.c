// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal MT6363 PMIC power / volume-up key driver for beryl (MT6855).
 *
 * Mainline 7.4 has no MT6855 SPMI controller and no MT6363 MFD driver, so the
 * PMIC key block cannot be reached through regmap or through the PMIC
 * interrupt domain.  The AP PMIF block at 0x1c804000 is, however, already
 * initialised by wmt_drv (the MT6685 RTC driver uses the very same path), so
 * this module polls the MT6363 TOPSTATUS register over the AP SWINF2 channel
 * and reports only:
 *
 *   KEY_POWER     (116) - MT6363 PWRKEY_DEB
 *   KEY_VOLUMEUP  (115) - MT6363 HOMEKEY_DEB
 *
 * KEY_VOLUMEDOWN (114) is owned by the AP keypad block (mtk-kpd) and is
 * deliberately not reported here, so it is never duplicated.
 *
 * Register facts (all verified):
 *   SPMI slave ID 4                       wmt_drv mt6835.c: MT6363_SID 0x04;
 *                                         mt6363.dtsi: pmic@4 reg <0x4 USID>
 *   TOPSTATUS = 0x1e, active-low key bits  mt6363_keys.c (LK):
 *                                           PWRKEY_DEB   bit 1
 *                                           CHRDET_DEB   bit 2   (unused)
 *                                           HOMEKEY_DEB  bit 3   (volume-up)
 *                                           HOMEKEY2_DEB bit 4   (unused/alt)
 *   PSC_TOP_INT_STATUS0 = 0x91b             bits 0/1/2 = PWRKEY/HOMEKEY/
 *                                           HOMEKEY2 event latches (W1C)
 *   PSC press/release IRQs (vendor)        48/49, 51/52 through the MT6363
 *                                           interrupt controller; unusable
 *                                           until a mainline MT6363 MFD/SPMI
 *                                           exists.  Polling is used instead.
 *
 * The driver never writes a PMIC register.  The only write is the AP-side
 * PMIF SWINF2_VLD_CLR acknowledge after a successful read, exactly like the
 * mt6685_rtc driver.  No W1C clear of the PMIC status is required because
 * TOPSTATUS is a level register and the PSC latches are left untouched.
 *
 * PMIF sharing: wmt_drv, mt6685_rtc and this module all drive the same
 * SWINF2 channel, each with a private lock.  A module-local mutex serialises
 * our own polls; before each transaction the channel FSM is checked and the
 * poll is skipped (retried on the next tick) when another user owns it.
 * A tiny IDLE-check-to-issue race with mt6685_rtc/wmt_drv remains; in
 * practice the RTC is only touched at probe and at shutdown.
 */
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/slab.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#define DRV_NAME			"mt6363_keys"

/* AP PMIF block (same values as drivers/mt6685_rtc/mt6685_rtc.c). */
#define MT6855_PMIF_BASE		0x1c804000
#define PMIF_SWINF2_ACC			0x0880
#define PMIF_SWINF2_WDATA		0x0884
#define PMIF_SWINF2_RDATA		0x0894
#define PMIF_SWINF2_VLD_CLR		0x08a4
#define PMIF_SWINF2_STA			0x08a8
#define PMIF_SWINF_IDLE			0x00
#define PMIF_SWINF_WFVLDCLR		0x06
#define PMIF_GET_SWINF(x)		(((x) >> 1) & 0x7)
#define PMIF_CMD_EXT_REG_LONG		3

/* MT6363 slave ID and key-status register. */
#define MT6363_SID			0x04
#define MT6363_TOPSTATUS		0x1e

/* Active-low status bits in MT6363_TOPSTATUS. */
#define MT6363_TOPSTATUS_PWRKEY_BIT	1
#define MT6363_TOPSTATUS_HOMEKEY_BIT	3
#define MT6363_TOPSTATUS_CHRDET_BIT	2

/* 10 us per FSM poll: 2 ms to acquire the channel, 10 ms for the answer. */
#define PMIF_IDLE_TRIES			200
#define PMIF_XFER_TRIES			1000
#define PMIF_POLL_US			10

struct mt6363_key {
	const char *name;
	unsigned int code;
	bool pressed;
	unsigned int count;		/* consecutive samples != pressed */
};

struct mt6363_keys {
	struct input_dev *input;
	struct delayed_work poll_work;
	struct mutex pmif_lock;		/* serialises our own transactions */
	void __iomem *pmif;
	struct mt6363_key power;
	struct mt6363_key home;
	u8 raw_last;
	bool raw_valid;
	unsigned int busy_polls;
	unsigned int error_polls;
	unsigned int busy_streak;
};

static unsigned int poll_ms = 25;
module_param(poll_ms, uint, 0644);
MODULE_PARM_DESC(poll_ms, "Poll interval in ms (default 25, valid 5..1000)");

static unsigned int debounce = 2;
module_param(debounce, uint, 0644);
MODULE_PARM_DESC(debounce, "Consecutive identical samples before reporting (default 2)");

static unsigned int pwrkey_bit = MT6363_TOPSTATUS_PWRKEY_BIT;
module_param(pwrkey_bit, uint, 0644);
MODULE_PARM_DESC(pwrkey_bit, "TOPSTATUS bit for KEY_POWER, active low (default 1)");

static unsigned int homekey_bit = MT6363_TOPSTATUS_HOMEKEY_BIT;
module_param(homekey_bit, uint, 0644);
MODULE_PARM_DESC(homekey_bit, "TOPSTATUS bit for KEY_VOLUMEUP, active low (default 3; try 4 for HOMEKEY2)");

static bool debug;
module_param(debug, bool, 0644);
MODULE_PARM_DESC(debug, "Log every TOPSTATUS change and PMIF contention");

static unsigned int last_status = 0xffffffff;
module_param(last_status, uint, 0444);
MODULE_PARM_DESC(last_status, "Last raw MT6363 TOPSTATUS byte (read-only debug)");

static unsigned int busy_count;
module_param(busy_count, uint, 0444);
MODULE_PARM_DESC(busy_count, "Polls skipped because SWINF2 was not idle");

static unsigned int error_count;
module_param(error_count, uint, 0444);
MODULE_PARM_DESC(error_count, "Polls that timed out on the PMIF FSM");

static struct mt6363_keys *mt6363_keys_global;

/*
 * One byte read from (sid, addr) over SWINF2, using the same protocol as the
 * mt6685_rtc and wmt_drv helpers.  Returns -EBUSY when another PMIF user owns
 * the channel: the caller must just try again on the next poll tick.
 */
static int mt6363_pmif_rd8(struct mt6363_keys *keys, u8 sid, u16 addr, u8 *val)
{
	unsigned int i;
	u32 sta = 0;
	int ret = -EBUSY;

	mutex_lock(&keys->pmif_lock);

	for (i = 0; i < PMIF_IDLE_TRIES; i++) {
		sta = readl(keys->pmif + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_IDLE)
			break;
		udelay(PMIF_POLL_US);
	}
	if (i == PMIF_IDLE_TRIES)
		goto out;		/* -EBUSY: another master is using it */

	writel(((u32)PMIF_CMD_EXT_REG_LONG << 30) | ((u32)sid << 24) | addr,
	       keys->pmif + PMIF_SWINF2_ACC);

	for (i = 0; i < PMIF_XFER_TRIES; i++) {
		sta = readl(keys->pmif + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
			break;
		udelay(PMIF_POLL_US);
	}
	if (i == PMIF_XFER_TRIES) {
		/*
		 * Our own read timed out: if the answer arrived late and left
		 * the channel waiting for the AP ack, drop it, otherwise every
		 * later poll would see a non-idle FSM and skip forever.
		 */
		sta = readl(keys->pmif + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
			writel(1, keys->pmif + PMIF_SWINF2_VLD_CLR);
		ret = -ETIMEDOUT;
		goto out;
	}

	*val = readl(keys->pmif + PMIF_SWINF2_RDATA) & 0xff;
	/* AP-side acknowledge only; no PMIC register is written. */
	writel(1, keys->pmif + PMIF_SWINF2_VLD_CLR);
	ret = 0;

out:
	mutex_unlock(&keys->pmif_lock);
	return ret;
}

static void mt6363_report(struct mt6363_keys *keys, struct mt6363_key *key,
			  bool pressed)
{
	unsigned int samples = debounce;

	/* Also clamp here: the parameter is writable at run time. */
	if (samples < 1)
		samples = 1;
	if (samples > 100)
		samples = 100;

	if (pressed == key->pressed) {
		key->count = 0;
		return;
	}

	if (++key->count < samples)
		return;

	key->count = 0;
	key->pressed = pressed;
	input_report_key(keys->input, key->code, pressed);
	input_sync(keys->input);
	pr_info(DRV_NAME ": %s %s\n", key->name, pressed ? "pressed" : "released");
}

static void mt6363_pmif_recover(struct mt6363_keys *keys)
{
	u32 sta;

	mutex_lock(&keys->pmif_lock);
	sta = readl(keys->pmif + PMIF_SWINF2_STA);
	if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR) {
		/*
		 * A legitimate transaction on this channel completes in
		 * microseconds.  A valid flag still set after ~125 ms of
		 * consecutive busy polls is an orphan (late answer to a read
		 * whose master gave up); acknowledge it so the channel can go
		 * back to IDLE.
		 */
		pr_warn(DRV_NAME ": clearing orphaned SWINF2 valid flag (STA=0x%08x)\n",
			sta);
		writel(1, keys->pmif + PMIF_SWINF2_VLD_CLR);
	}
	mutex_unlock(&keys->pmif_lock);
}

static void mt6363_poll(struct work_struct *work)
{
	struct mt6363_keys *keys =
		container_of(to_delayed_work(work), struct mt6363_keys, poll_work);
	u8 status = 0;
	unsigned int delay_ms;
	int ret;

	ret = mt6363_pmif_rd8(keys, MT6363_SID, MT6363_TOPSTATUS, &status);
	if (!ret) {
		u8 pwr_mask = BIT(pwrkey_bit & 0x7);
		u8 home_mask = BIT(homekey_bit & 0x7);

		keys->busy_streak = 0;
		last_status = status;

		if (!keys->raw_valid || status != keys->raw_last) {
			keys->raw_last = status;
			keys->raw_valid = true;
			if (debug)
				pr_info(DRV_NAME ": TOPSTATUS=0x%02x pwrkey=%d homekey=%d chrdet=%d\n",
					status,
					!(status & pwr_mask),
					!(status & home_mask),
					!(status & BIT(MT6363_TOPSTATUS_CHRDET_BIT)));
		}

		/* Active low: a zero bit means the key is down. */
		mt6363_report(keys, &keys->power, !(status & pwr_mask));
		mt6363_report(keys, &keys->home, !(status & home_mask));
	} else if (ret == -EBUSY) {
		keys->busy_polls++;
		busy_count = keys->busy_polls;
		if (++keys->busy_streak >= 5) {
			mt6363_pmif_recover(keys);
			keys->busy_streak = 0;
		}
		if (debug)
			pr_info_ratelimited(DRV_NAME ": PMIF busy, poll skipped\n");
	} else {
		keys->error_polls++;
		error_count = keys->error_polls;
		keys->busy_streak = 0;
		pr_warn_ratelimited(DRV_NAME ": PMIF read failed (%d)\n", ret);
	}

	/* Clamp again: poll_ms is writable at run time (0 would spin). */
	delay_ms = poll_ms;
	if (delay_ms < 5)
		delay_ms = 5;
	else if (delay_ms > 1000)
		delay_ms = 1000;
	schedule_delayed_work(&keys->poll_work, msecs_to_jiffies(delay_ms));
}

static void mt6363_keys_free(struct mt6363_keys *keys)
{
	if (keys->input) {
		input_unregister_device(keys->input);
		keys->input = NULL;
	}
	if (keys->pmif) {
		iounmap(keys->pmif);
		keys->pmif = NULL;
	}
	mutex_destroy(&keys->pmif_lock);
	kfree(keys);
}

static int __init mt6363_keys_init(void)
{
	struct mt6363_keys *keys;
	u8 status = 0;
	int ret, i;

	if (poll_ms < 5 || poll_ms > 1000) {
		pr_warn(DRV_NAME ": poll_ms=%u out of range, using 25\n", poll_ms);
		poll_ms = 25;
	}
	if (debounce < 1 || debounce > 100) {
		pr_warn(DRV_NAME ": debounce=%u out of range, using 2\n", debounce);
		debounce = 2;
	}
	if (pwrkey_bit > 7 || homekey_bit > 7) {
		pr_warn(DRV_NAME ": key bit out of range, clamping to defaults\n");
		pwrkey_bit = MT6363_TOPSTATUS_PWRKEY_BIT;
		homekey_bit = MT6363_TOPSTATUS_HOMEKEY_BIT;
	}

	keys = kzalloc(sizeof(*keys), GFP_KERNEL);
	if (!keys)
		return -ENOMEM;

	mutex_init(&keys->pmif_lock);

	keys->pmif = ioremap(MT6855_PMIF_BASE, 0x1000);
	if (!keys->pmif) {
		ret = -ENOMEM;
		goto err_free;
	}

	/*
	 * wmt_drv brings the PMIF/VLP clocks up.  With the intended
	 * "softdep mt6363_keys pre: wmt_drv" this succeeds on the first try;
	 * a few retries absorb a just-finished modprobe of wmt_drv.
	 */
	for (i = 0; i < 5; i++) {
		ret = mt6363_pmif_rd8(keys, MT6363_SID, MT6363_TOPSTATUS,
				      &status);
		if (!ret)
			break;
		msleep(20);
	}
	if (ret) {
		pr_err(DRV_NAME ": cannot read MT6363 TOPSTATUS (%d); is wmt_drv loaded and the PMIF initialised?\n",
		       ret);
		goto err_unmap;
	}

	keys->power.name = "KEY_POWER";
	keys->power.code = KEY_POWER;
	keys->home.name = "KEY_VOLUMEUP";
	keys->home.code = KEY_VOLUMEUP;

	keys->input = input_allocate_device();
	if (!keys->input) {
		ret = -ENOMEM;
		goto err_unmap;
	}
	keys->input->name = "mt6363-pmic-keys";
	keys->input->phys = "mt6363-keys/input0";
	keys->input->id.bustype = BUS_HOST;
	keys->input->id.vendor = 0x0001;
	keys->input->id.product = 0x0001;
	keys->input->id.version = 0x0001;
	__set_bit(EV_KEY, keys->input->evbit);
	input_set_capability(keys->input, EV_KEY, KEY_POWER);
	input_set_capability(keys->input, EV_KEY, KEY_VOLUMEUP);

	ret = input_register_device(keys->input);
	if (ret) {
		pr_err(DRV_NAME ": input_register_device failed (%d)\n", ret);
		input_free_device(keys->input);
		keys->input = NULL;
		goto err_unmap;
	}

	INIT_DELAYED_WORK(&keys->poll_work, mt6363_poll);
	keys->raw_last = status;
	keys->raw_valid = true;
	last_status = status;

	pr_info(DRV_NAME ": MT6363 SID %u TOPSTATUS 0x%02x = 0x%02x "
		"(KEY_POWER bit%u, KEY_VOLUMEUP bit%u), poll %u ms, debounce %u; "
		"KEY_VOLUMEDOWN stays with mtk-kpd\n",
		MT6363_SID, MT6363_TOPSTATUS, status,
		pwrkey_bit, homekey_bit, poll_ms, debounce);

	mt6363_keys_global = keys;
	schedule_delayed_work(&keys->poll_work, msecs_to_jiffies(poll_ms));
	return 0;

err_unmap:
	iounmap(keys->pmif);
err_free:
	mutex_destroy(&keys->pmif_lock);
	kfree(keys);
	return ret;
}

static void __exit mt6363_keys_exit(void)
{
	struct mt6363_keys *keys = mt6363_keys_global;

	if (!keys)
		return;

	mt6363_keys_global = NULL;
	cancel_delayed_work_sync(&keys->poll_work);
	pr_info(DRV_NAME ": unloaded\n");
	mt6363_keys_free(keys);
}

module_init(mt6363_keys_init);
module_exit(mt6363_keys_exit);

MODULE_SOFTDEP("pre: wmt_drv");
MODULE_DESCRIPTION("MT6363 PMIC power/volume-up key poller (MT6855 beryl)");
MODULE_AUTHOR("beryl mainline port");
MODULE_LICENSE("GPL");

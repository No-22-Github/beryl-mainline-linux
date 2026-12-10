// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal MT6375 battery / charger driver for mainline Linux on
 * Xiaomi Redmi Note 14 5G (beryl, MT6855).
 *
 * The DT node is unusable as an i2c_device here: fw_devlink sees a dependency
 * cycle (mt6375 -> auxadc/gauge -> mt6375) and parks the client with
 * "waiting_for_supplier" forever.  So instead of binding an i2c_driver we grab
 * the adapter of i2c@11b20000 and talk to the chip directly; MT6375 splits its
 * 16-bit register address into (bank = addr >> 8) which selects the slave.
 *
 * Exposes a standard power_supply plus switch-style charge control through the
 * charge_enable attribute.
 */
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/power_supply.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/jiffies.h>
#include <linux/workqueue.h>

#define MT6375_PMU_ADDR		0x34
#define MT6375_BM_ADDR		0x1a

#define PMU_DEV_INFO		0x00
#define PMU_CHG_TOP1		0x20
#define PMU_ADC_CFG3		0xa6
#define PMU_ADC_CH1RPTH		0xaa

#define CHG_TOP1_EN		BIT(0)

#define ADC_CH_CHGVIN		1
#define ADC_CH_VBAT		4
#define ADC_CH_IBUS		5
#define ADC_CH_IBAT		6
#define ADC_CH_TEMPJC		8

struct mt6375_batt {
	struct i2c_adapter *adap;
	struct power_supply *psy;
	struct mutex lock;
	int vbat_mv, vbus_mv, ibat_ma, ibus_ma, temp_c;
	unsigned long last_update;
	struct delayed_work work;
	int retries;
	bool registered;
};

static struct mt6375_batt *g_batt;

static int mt6375_read(struct mt6375_batt *b, u8 addr, u8 reg, void *buf, int len)
{
	struct i2c_msg msgs[2] = {
		{ .addr = addr, .flags = 0, .len = 1, .buf = &reg },
		{ .addr = addr, .flags = I2C_M_RD, .len = len, .buf = buf },
	};

	if (i2c_transfer(b->adap, msgs, 2) != 2)
		return -EIO;
	return 0;
}

static int mt6375_write(struct mt6375_batt *b, u8 addr, u8 reg, u8 val)
{
	u8 buf[2] = { reg, val };
	struct i2c_msg msg = { .addr = addr, .flags = 0, .len = 2, .buf = buf };

	if (i2c_transfer(b->adap, &msg, 1) != 1)
		return -EIO;
	return 0;
}

static int mt6375_read8(struct mt6375_batt *b, u8 addr, u8 reg, u8 *val)
{
	return mt6375_read(b, addr, reg, val, 1);
}

static int mt6375_adc_raw(struct mt6375_batt *b, int chan, u8 result_reg, u16 *raw)
{
	u8 v, d[2];
	int i, ret;

	ret = mt6375_write(b, MT6375_PMU_ADDR, PMU_ADC_CFG3, (chan << 4) & 0xf0);
	if (ret)
		return ret;

	for (i = 0; i < 50; i++) {
		ret = mt6375_read8(b, MT6375_PMU_ADDR, PMU_ADC_CFG3, &v);
		if (ret)
			return ret;
		if (!(v & 0xf0))
			break;
		usleep_range(1000, 1500);
	}

	ret = mt6375_read(b, MT6375_PMU_ADDR, result_reg, d, 2);
	if (ret)
		return ret;
	*raw = (d[0] << 8) | d[1];
	return 0;
}

static int adc_mv(struct mt6375_batt *b, int chan, int scale_uv)
{
	u16 raw;

	if (mt6375_adc_raw(b, chan, PMU_ADC_CH1RPTH + (chan - 1) * 2, &raw))
		return -EIO;
	/* scale_uv is the LSB in uV (voltage) or uA (current): keep uV->mV and
	 * uA->mA consistent by dividing by 1000. */
	return (int)((u64)raw * scale_uv / 1000);
}

/* single-cell Li-ion open-circuit voltage table, mV -> percent */
static const struct { int mv; int pct; } ocv_table[] = {
	{ 3450, 0 },  { 3500, 3 },  { 3550, 6 },  { 3600, 10 },
	{ 3650, 15 }, { 3700, 21 }, { 3750, 28 }, { 3800, 36 },
	{ 3850, 45 }, { 3900, 54 }, { 3950, 63 }, { 4000, 71 },
	{ 4050, 78 }, { 4100, 84 }, { 4150, 90 }, { 4200, 95 },
	{ 4250, 98 }, { 4300, 100 },
};

static int ocv_to_capacity(int mv)
{
	int i, n = ARRAY_SIZE(ocv_table);

	if (mv <= ocv_table[0].mv)
		return 0;
	if (mv >= ocv_table[n - 1].mv)
		return 100;
	for (i = 0; i < n - 1; i++) {
		if (mv >= ocv_table[i].mv && mv < ocv_table[i + 1].mv) {
			int dv = ocv_table[i + 1].mv - ocv_table[i].mv;
			int dp = ocv_table[i + 1].pct - ocv_table[i].pct;

			return ocv_table[i].pct + (mv - ocv_table[i].mv) * dp / dv;
		}
	}
	return 0;
}

static int mt6375_charge_enabled(struct mt6375_batt *b)
{
	u8 v;

	if (mt6375_read8(b, MT6375_PMU_ADDR, PMU_CHG_TOP1, &v))
		return -EIO;
	return !!(v & CHG_TOP1_EN);
}

static void mt6375_update(struct mt6375_batt *b)
{
	int v;

	mutex_lock(&b->lock);
	/* the ADC one-shot takes a few ms; sampling once per second keeps a
	 * burst of property reads consistent with each other */
	if (b->last_update && time_before(jiffies, b->last_update + HZ))
		goto out;
	b->last_update = jiffies;
	v = adc_mv(b, ADC_CH_VBAT, 1250);
	if (v >= 0)
		b->vbat_mv = v;
	v = adc_mv(b, ADC_CH_CHGVIN, 6250);
	if (v >= 0)
		b->vbus_mv = v;
	v = adc_mv(b, ADC_CH_IBAT, 2500);
	if (v >= 0)
		b->ibat_ma = v;
	v = adc_mv(b, ADC_CH_IBUS, 2500);
	if (v >= 0)
		b->ibus_ma = v;
	{
		u16 raw;

		if (!mt6375_adc_raw(b, ADC_CH_TEMPJC, PMU_ADC_CH1RPTH + (ADC_CH_TEMPJC - 1) * 2, &raw))
			b->temp_c = (int)raw - 56;
	}
out:
	mutex_unlock(&b->lock);
}

static int mt6375_get_property(struct power_supply *psy,
			       enum power_supply_property psp,
			       union power_supply_propval *val)
{
	struct mt6375_batt *b = power_supply_get_drvdata(psy);
	int chg_en, online;

	mt6375_update(b);
	online = b->vbus_mv > 4000;
	chg_en = mt6375_charge_enabled(b);

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		if (!online)
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		else if (chg_en > 0 && b->ibat_ma > 20)
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else if (b->vbat_mv >= 4250)
			val->intval = POWER_SUPPLY_STATUS_FULL;
		else
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		break;
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = online;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = b->vbat_mv * 1000;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		val->intval = b->ibat_ma * 1000;
		break;
	case POWER_SUPPLY_PROP_TEMP:
		val->intval = b->temp_c * 10;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		val->intval = ocv_to_capacity(b->vbat_mv);
		break;
	case POWER_SUPPLY_PROP_HEALTH:
		val->intval = POWER_SUPPLY_HEALTH_GOOD;
		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static enum power_supply_property mt6375_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_TECHNOLOGY,
};

static struct power_supply_desc mt6375_psy_desc = {
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = mt6375_props,
	.num_properties = ARRAY_SIZE(mt6375_props),
	.get_property = mt6375_get_property,
};

static ssize_t charge_enable_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	int en = mt6375_charge_enabled(g_batt);

	if (en < 0)
		return en;
	return sysfs_emit(buf, "%d\n", en);
}

static ssize_t charge_enable_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct mt6375_batt *b = g_batt;
	u8 v;
	int en, ret;

	if (kstrtoint(buf, 0, &en))
		return -EINVAL;
	ret = mt6375_read8(b, MT6375_PMU_ADDR, PMU_CHG_TOP1, &v);
	if (ret)
		return ret;
	v = en ? (v | CHG_TOP1_EN) : (v & ~CHG_TOP1_EN);
	ret = mt6375_write(b, MT6375_PMU_ADDR, PMU_CHG_TOP1, v);
	if (ret)
		return ret;
	return count;
}
static DEVICE_ATTR_RW(charge_enable);

static struct i2c_adapter *mt6375_find_adapter(void)
{
	struct device_node *np;
	struct i2c_adapter *adap = NULL;
	int i;

	for (i = 0; i < 64; i++) {
		struct i2c_adapter *a = i2c_get_adapter(i);
		const char *full;

		if (!a)
			continue;
		np = a->dev.of_node;
		full = np ? of_node_full_name(np) : NULL;
		if (full && strstr(full, "11b20000")) {
			adap = a;
			break;
		}
		i2c_put_adapter(a);
	}
	return adap;
}

static struct platform_device *mt6375_pdev;

static void mt6375_work(struct work_struct *work);
static struct mt6375_batt *g_batt;

static int mt6375_register(struct mt6375_batt *b)
{
	struct power_supply_config cfg = {};
	u8 dev_info = 0;
	int ret;

	b->adap = mt6375_find_adapter();
	if (!b->adap)
		return -EPROBE_DEFER;

	ret = mt6375_read8(b, MT6375_PMU_ADDR, PMU_DEV_INFO, &dev_info);
	if (ret || (dev_info & 0xf0) != 0x70) {
		pr_err("mt6375: not responding (ret=%d dev_info=%#x)\n", ret, dev_info);
		i2c_put_adapter(b->adap);
		b->adap = NULL;
		return -ENODEV;
	}
	pr_info("mt6375: PMU detected, dev_info=%#x\n", dev_info);

	mt6375_pdev = platform_device_register_simple("mt6375-battery", -1, NULL, 0);
	if (IS_ERR(mt6375_pdev))
		return PTR_ERR(mt6375_pdev);

	cfg.drv_data = b;
	b->psy = power_supply_register(&mt6375_pdev->dev, &mt6375_psy_desc, &cfg);
	if (IS_ERR(b->psy))
		return PTR_ERR(b->psy);

	device_create_file(&mt6375_pdev->dev, &dev_attr_charge_enable);
	b->registered = true;

	mt6375_update(b);
	pr_info("mt6375: battery %d mV %d mA %d C, charge_en=%d\n",
		b->vbat_mv, b->ibat_ma, b->temp_c, mt6375_charge_enabled(b));
	return 0;
}

static void mt6375_work(struct work_struct *work)
{
	struct mt6375_batt *b = container_of(work, struct mt6375_batt, work.work);
	int ret;

	ret = mt6375_register(b);
	if (!ret)
		return;

	if (b->retries-- > 0) {
		schedule_delayed_work(&b->work, msecs_to_jiffies(500));
		return;
	}
	pr_err("mt6375: giving up (%d)\n", ret);
}

static int __init mt6375_init(void)
{
	struct mt6375_batt *b;

	b = kzalloc(sizeof(*b), GFP_KERNEL);
	if (!b)
		return -ENOMEM;
	mutex_init(&b->lock);
	b->retries = 60;              /* up to ~30 s for the i2c controller */
	INIT_DELAYED_WORK(&b->work, mt6375_work);
	schedule_delayed_work(&b->work, msecs_to_jiffies(200));
	g_batt = b;
	return 0;
}

static void __exit mt6375_exit(void)
{
	struct mt6375_batt *b = g_batt;

	if (!b)
		return;
	cancel_delayed_work_sync(&b->work);
	if (b->registered) {
		device_remove_file(&mt6375_pdev->dev, &dev_attr_charge_enable);
		power_supply_unregister(b->psy);
		platform_device_unregister(mt6375_pdev);
	}
	if (b->adap)
		i2c_put_adapter(b->adap);
	kfree(b);
	g_batt = NULL;
}

module_init(mt6375_init);
module_exit(mt6375_exit);

MODULE_DESCRIPTION("MT6375 battery/charger driver for MT6855 beryl");
MODULE_LICENSE("GPL");

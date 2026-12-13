// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal MT6369 VTP LDO regulator for beryl (MT6855).
 *
 * The FocalTech FT3519T touch controller is supplied by the MT6369 VTP rail
 * (3.0 V).  Mainline has no MT6855 SPMI controller, no MT6369 MFD and no
 * MT6369 regulator driver, so this module drives the rail through the AP
 * PMIF block at 0x1c804000, exactly like drivers/mt6363_keys and
 * drivers/mt6685_rtc.  It deliberately does not use regmap/SPMI: the only
 * usable path to the PMIC on mainline today is the PMIF SWINF2 byte channel
 * arbitrated by the shared beryl_pmif module.
 *
 * Register facts (all verified against the vendor drop):
 *   SPMI slave ID 5                  live DT: second_pmic@5 { reg = <5 0>; }
 *   VTP enable   0x1c15, bit 0       vendor include/linux/regulator/
 *                                    mt6369-regulator.h:92-93
 *   VTP low-power 0x1c15, bit 1      same, :94-95 (left untouched here)
 *   VTP VOSEL    0x1da5, bits [3:0]  same, :170-171
 *   VTP VOCAL    0x1da4, bits [3:0]  same, :168-169 (factory calibration,
 *                                    never touched)
 *   Voltage table (vsel == index)    vendor drivers/regulator/
 *                                    mt6369-regulator.c:178-181
 *     0 1.2  1 1.3  2 1.5  3 1.7  4 1.8  5 2.0  6 2.5  7 2.6
 *     8 2.7  9 2.8 10 2.9 11 3.0 12 3.1 13 3.3 14 3.4 15 3.5 V
 *
 * The DT node is a standalone root-level regulator
 * (compatible "mediatek,mt6369-vtp"), so this is a platform driver.  The
 * touch node points vtouch-supply at it.
 *
 * PMIF sharing: all four users (wmt_drv, mt6685_rtc, mt6363_keys and this
 * driver) now go through drivers/beryl_pmif, which owns the only SWINF2
 * ioremap and channel lock.  Register writes are still read back so a bus fault
 * cannot silently leave the rail at the wrong voltage or disabled.
 */
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>
#include <linux/types.h>

#include "beryl_pmif.h"

#define DRV_NAME			"mt6369_vtp"

/* MT6369 VTP registers (byte addresses on SPMI SID 5). */
#define MT6369_SID			0x05
#define MT6369_VTP_EN_REG		0x1c15
#define MT6369_VTP_EN_MASK		BIT(0)
#define MT6369_VTP_LP_MASK		BIT(1)
#define MT6369_VTP_VOSEL_REG		0x1da5
#define MT6369_VTP_VOSEL_MASK		GENMASK(3, 0)
#define MT6369_VTP_VOSEL_3V0		0x0b

/* Vendor DT: regulator-enable-ramp-delay = <680> us. */
#define MT6369_VTP_RAMP_MS		1

/*
 * The PMIF channel can be momentarily owned by another driver; a single
 * transaction takes microseconds, so a couple of millisecond-spaced retries
 * ride that out without failing a regulator operation.
 */
#define MT6369_VTP_PMIF_RETRIES		5
#define MT6369_VTP_UPDATE_TRIES		3
#define MT6369_VTP_RETRY_US		1000

struct mt6369_vtp {
	struct device *dev;
	bool debug;
};

static const unsigned int mt6369_vtp_voltages[] = {
	1200000, 1300000, 1500000, 1700000, 1800000, 2000000, 2500000, 2600000,
	2700000, 2800000, 2900000, 3000000, 3100000, 3300000, 3400000, 3500000,
};

static bool debug;
module_param(debug, bool, 0644);
MODULE_PARM_DESC(debug, "Log VTP register changes and PMIF failures");

static int mt6369_vtp_read(struct mt6369_vtp *vtp, u16 reg, u8 *val)
{
	int ret = -EBUSY;
	int i;

	for (i = 0; i < MT6369_VTP_PMIF_RETRIES; i++) {
		ret = beryl_pmif_read8(MT6369_SID, reg, val);
		if (!ret)
			return 0;
		usleep_range(MT6369_VTP_RETRY_US, MT6369_VTP_RETRY_US * 2);
	}

	return ret;
}

/*
 * Read-modify-write one byte, preserving every bit outside mask, then read
 * it back.  beryl_pmif_update_bits performs the read and write under the
 * shared PMIF lock, so no other module can insert a transaction between them.
 */
static int mt6369_vtp_update_bits(struct mt6369_vtp *vtp, u16 reg,
				  u8 mask, u8 val)
{
	u8 now;
	int ret, i;

	ret = beryl_pmif_update_bits(MT6369_SID, reg, mask, val);
	if (ret)
		return ret;

	for (i = 0; i < MT6369_VTP_UPDATE_TRIES; i++) {
		ret = mt6369_vtp_read(vtp, reg, &now);
		if (!ret && (now & mask) == (val & mask))
			return 0;
		if (!ret)
			ret = -EIO;
	}

	dev_warn(vtp->dev, "register 0x%04x did not take value 0x%02x (mask 0x%02x)\n",
		 reg, val, mask);
	return ret;
}

static int mt6369_vtp_list_voltage(struct regulator_dev *rdev,
				   unsigned int selector)
{
	if (selector >= ARRAY_SIZE(mt6369_vtp_voltages))
		return -EINVAL;

	return mt6369_vtp_voltages[selector];
}

static int mt6369_vtp_get_voltage_sel(struct regulator_dev *rdev)
{
	struct mt6369_vtp *vtp = rdev_get_drvdata(rdev);
	u8 val;
	int ret;

	ret = mt6369_vtp_read(vtp, MT6369_VTP_VOSEL_REG, &val);
	if (ret)
		return ret;

	return val & MT6369_VTP_VOSEL_MASK;
}

static int mt6369_vtp_set_voltage_sel(struct regulator_dev *rdev,
				      unsigned int selector)
{
	struct mt6369_vtp *vtp = rdev_get_drvdata(rdev);
	int ret;

	if (selector >= ARRAY_SIZE(mt6369_vtp_voltages))
		return -EINVAL;

	ret = mt6369_vtp_update_bits(vtp, MT6369_VTP_VOSEL_REG,
				     MT6369_VTP_VOSEL_MASK, selector);
	if (ret)
		return ret;

	if (vtp->debug)
		dev_info(vtp->dev, "VOSEL=0x%02x (%u uV)\n", selector,
			 mt6369_vtp_voltages[selector]);
	return 0;
}

static int mt6369_vtp_is_enabled(struct regulator_dev *rdev)
{
	struct mt6369_vtp *vtp = rdev_get_drvdata(rdev);
	u8 val;
	int ret;

	ret = mt6369_vtp_read(vtp, MT6369_VTP_EN_REG, &val);
	if (ret)
		return ret;

	return !!(val & MT6369_VTP_EN_MASK);
}

static int mt6369_vtp_enable(struct regulator_dev *rdev)
{
	struct mt6369_vtp *vtp = rdev_get_drvdata(rdev);
	u8 val;
	int ret;

	/* Program 3.0 V before raising EN, so the touch rail never sees 1.2 V. */
	ret = mt6369_vtp_read(vtp, MT6369_VTP_VOSEL_REG, &val);
	if (ret)
		return ret;

	if ((val & MT6369_VTP_VOSEL_MASK) != MT6369_VTP_VOSEL_3V0) {
		ret = mt6369_vtp_update_bits(vtp, MT6369_VTP_VOSEL_REG,
					     MT6369_VTP_VOSEL_MASK,
					     MT6369_VTP_VOSEL_3V0);
		if (ret)
			return ret;
	}

	ret = mt6369_vtp_update_bits(vtp, MT6369_VTP_EN_REG,
				     MT6369_VTP_EN_MASK,
				     MT6369_VTP_EN_MASK);
	if (ret)
		return ret;

	mdelay(MT6369_VTP_RAMP_MS);

	if (vtp->debug)
		dev_info(vtp->dev, "enabled at 3.0 V\n");
	return 0;
}

static int mt6369_vtp_disable(struct regulator_dev *rdev)
{
	struct mt6369_vtp *vtp = rdev_get_drvdata(rdev);
	int ret;

	ret = mt6369_vtp_update_bits(vtp, MT6369_VTP_EN_REG,
				     MT6369_VTP_EN_MASK, 0);
	if (!ret && vtp->debug)
		dev_info(vtp->dev, "disabled\n");
	return ret;
}

static const struct regulator_ops mt6369_vtp_ops = {
	.list_voltage		= mt6369_vtp_list_voltage,
	.map_voltage		= regulator_map_voltage_iterate,
	.get_voltage_sel	= mt6369_vtp_get_voltage_sel,
	.set_voltage_sel	= mt6369_vtp_set_voltage_sel,
	.enable			= mt6369_vtp_enable,
	.disable		= mt6369_vtp_disable,
	.is_enabled		= mt6369_vtp_is_enabled,
};

static const struct regulator_desc mt6369_vtp_desc = {
	.name			= "vtp",
	.type			= REGULATOR_VOLTAGE,
	.owner			= THIS_MODULE,
	.ops			= &mt6369_vtp_ops,
	.n_voltages		= ARRAY_SIZE(mt6369_vtp_voltages),
	.volt_table		= mt6369_vtp_voltages,
};

static int mt6369_vtp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct regulator_init_data *init_data;
	struct regulator_config config = { };
	struct mt6369_vtp *vtp;
	struct regulator_dev *rdev;
	u8 en = 0, vsel = 0;
	int ret, i;

	vtp = devm_kzalloc(dev, sizeof(*vtp), GFP_KERNEL);
	if (!vtp)
		return -ENOMEM;

	vtp->dev = dev;
	vtp->debug = debug;

	platform_set_drvdata(pdev, vtp);

	/*
	 * beryl_pmif is pulled in by the symbol dependency (and the explicit
	 * softdep); a few retries just absorb a concurrent module load.
	 */
	for (i = 0; i < 5; i++) {
		ret = mt6369_vtp_read(vtp, MT6369_VTP_EN_REG, &en);
		if (!ret)
			break;
		msleep(20);
	}
	if (ret)
		return dev_err_probe(dev, ret,
				     "cannot read MT6369 VTP EN over PMIF (%d); is beryl_pmif loaded?\n",
				     ret);

	init_data = of_get_regulator_init_data(dev, dev->of_node,
					       &mt6369_vtp_desc);
	if (!init_data)
		return dev_err_probe(dev, -ENOMEM,
				     "cannot parse regulator DT node\n");

	config.dev = dev;
	config.of_node = dev->of_node;
	config.init_data = init_data;
	config.driver_data = vtp;

	rdev = devm_regulator_register(dev, &mt6369_vtp_desc, &config);
	if (IS_ERR(rdev))
		return dev_err_probe(dev, PTR_ERR(rdev),
				     "cannot register VTP regulator\n");

	/* debug: report the post-registration state (always-on may have run) */
	mt6369_vtp_read(vtp, MT6369_VTP_EN_REG, &en);
	mt6369_vtp_read(vtp, MT6369_VTP_VOSEL_REG, &vsel);

	dev_info(dev, "MT6369 VTP on SID %u: EN 0x%02x (bit0=%u, LP=%u), VOSEL 0x%02x (%u uV)\n",
		 MT6369_SID, en, !!(en & MT6369_VTP_EN_MASK),
		 !!(en & MT6369_VTP_LP_MASK),
		 (unsigned int)(vsel & MT6369_VTP_VOSEL_MASK),
		 (unsigned int)mt6369_vtp_voltages[vsel & MT6369_VTP_VOSEL_MASK]);

	return 0;
}

static const struct of_device_id mt6369_vtp_of_match[] = {
	{ .compatible = "mediatek,mt6369-vtp" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6369_vtp_of_match);

static struct platform_driver mt6369_vtp_driver = {
	.probe = mt6369_vtp_probe,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = mt6369_vtp_of_match,
	},
};
module_platform_driver(mt6369_vtp_driver);

MODULE_SOFTDEP("pre: beryl_pmif");
MODULE_DESCRIPTION("MT6369 VTP (touch 3.0 V LDO) regulator over AP PMIF for MT6855 beryl");
MODULE_AUTHOR("beryl mainline port");
MODULE_LICENSE("GPL");

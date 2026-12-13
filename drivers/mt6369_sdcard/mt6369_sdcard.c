// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal MT6369 VMCH + VMC LDO regulator driver for the beryl (MT6855)
 * microSD (TF) card slot.
 *
 * The SD card slot (MSDC1 at 0x11240000) is powered by two MT6369 LDOs on
 * SPMI slave ID 5:
 *   - VMCH (vmmc-supply):  card VDD (2.9–3.3 V)
 *       EN    0x1c95 bit 0, LP 0x1c95 bit 1
 *       VOSEL 0x1da9 bits [3:0] (VOCAL 0x1da8 untouched)
 *       EINT  0x1ca3 bit 0 (cleared so mmc_core controls VMCH directly via
 *             0x1c95 bit 0 and cd-gpios)
 *   - VMC  (vqmmc-supply): card IO signaling rail (3.3/3.0 V <-> 1.8 V UHS-I)
 *       EN    0x1ca4 bit 0, LP 0x1ca4 bit 1
 *       VOSEL 0x1dad bits [3:0] (VOCAL 0x1dac untouched)
 *
 * Register addresses and ldo_volt_table2 are verified against the Xiaomi
 * beryl-u-oss vendor drop (include/linux/regulator/mt6369-regulator.h and
 * drivers/regulator/mt6369-regulator.c).
 *
 * All PMIC accesses go through the shared beryl_pmif SWINF2 arbiter.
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

#define DRV_NAME			"mt6369_sdcard"

#define MT6369_SID			0x05

/* MT6369 VMCH (vmmc) */
#define MT6369_VMCH_EN_REG		0x1c95
#define MT6369_VMCH_VOSEL_REG		0x1da9
#define MT6369_VMCH_EINT_REG		0x1ca3
#define MT6369_VMCH_EINT_EN_MASK	BIT(0)

/* MT6369 VMC (vqmmc) */
#define MT6369_VMC_EN_REG		0x1ca4
#define MT6369_VMC_VOSEL_REG		0x1dad

#define MT6369_LDO_EN_MASK		BIT(0)
#define MT6369_LDO_LP_MASK		BIT(1)
#define MT6369_LDO_VOSEL_MASK		GENMASK(3, 0)

#define MT6369_PMIF_RETRIES		5
#define MT6369_UPDATE_TRIES		3
#define MT6369_RETRY_US			1000

/* ldo_volt_table2 from vendor drivers/regulator/mt6369-regulator.c */
static const unsigned int mt6369_ldo_volt_table2[] = {
	1200000, 1300000, 1500000, 1700000, 1800000, 2000000, 2500000, 2600000,
	2700000, 2800000, 2900000, 3000000, 3100000, 3300000, 3400000, 3500000,
};

struct mt6369_ldo_hw {
	const char *name;
	u16 en_reg;
	u16 vosel_reg;
	u16 eint_reg;		/* non-zero for VMCH */
	unsigned int disable_delay_us;
};

static const struct mt6369_ldo_hw mt6369_vmch_hw = {
	.name = "vmch",
	.en_reg = MT6369_VMCH_EN_REG,
	.vosel_reg = MT6369_VMCH_VOSEL_REG,
	.eint_reg = MT6369_VMCH_EINT_REG,
	.disable_delay_us = 1500,
};

static const struct mt6369_ldo_hw mt6369_vmc_hw = {
	.name = "vmc",
	.en_reg = MT6369_VMC_EN_REG,
	.vosel_reg = MT6369_VMC_VOSEL_REG,
	.eint_reg = 0,
	.disable_delay_us = 0,
};

struct mt6369_sdcard_reg {
	struct device *dev;
	const struct mt6369_ldo_hw *hw;
	struct regulator_desc desc;
};

static bool debug;
module_param(debug, bool, 0644);
MODULE_PARM_DESC(debug, "Log MT6369 VMCH/VMC register changes");

static int pmif_read_retry(u16 reg, u8 *val)
{
	int ret = -EBUSY;
	int i;

	for (i = 0; i < MT6369_PMIF_RETRIES; i++) {
		ret = beryl_pmif_read8(MT6369_SID, reg, val);
		if (!ret)
			return 0;
		usleep_range(MT6369_RETRY_US, MT6369_RETRY_US * 2);
	}
	return ret;
}

static int pmif_update_verified(u16 reg, u8 mask, u8 val)
{
	u8 now;
	int ret, i;

	ret = beryl_pmif_update_bits(MT6369_SID, reg, mask, val);
	if (ret)
		return ret;

	for (i = 0; i < MT6369_UPDATE_TRIES; i++) {
		ret = pmif_read_retry(reg, &now);
		if (ret)
			return ret;
		if ((now & mask) == (val & mask))
			return 0;
		ret = beryl_pmif_update_bits(MT6369_SID, reg, mask, val);
		if (ret)
			return ret;
	}
	return -EIO;
}

static int mt6369_sd_list_voltage(struct regulator_dev *rdev,
				  unsigned int selector)
{
	if (selector >= ARRAY_SIZE(mt6369_ldo_volt_table2))
		return -EINVAL;
	return mt6369_ldo_volt_table2[selector];
}

static int mt6369_sd_get_voltage_sel(struct regulator_dev *rdev)
{
	struct mt6369_sdcard_reg *sd = rdev_get_drvdata(rdev);
	u8 val;
	int ret;

	ret = pmif_read_retry(sd->hw->vosel_reg, &val);
	if (ret)
		return ret;
	return val & MT6369_LDO_VOSEL_MASK;
}

static int mt6369_sd_set_voltage_sel(struct regulator_dev *rdev,
				     unsigned int selector)
{
	struct mt6369_sdcard_reg *sd = rdev_get_drvdata(rdev);
	int ret;

	if (selector >= ARRAY_SIZE(mt6369_ldo_volt_table2))
		return -EINVAL;

	ret = pmif_update_verified(sd->hw->vosel_reg, MT6369_LDO_VOSEL_MASK,
				   selector);
	if (!ret && debug)
		dev_info(sd->dev, "%s: VOSEL=0x%02x (%u uV)\n", sd->hw->name,
			 selector, mt6369_ldo_volt_table2[selector]);
	return ret;
}

static int mt6369_sd_is_enabled(struct regulator_dev *rdev)
{
	struct mt6369_sdcard_reg *sd = rdev_get_drvdata(rdev);
	u8 val;
	int ret;

	ret = pmif_read_retry(sd->hw->en_reg, &val);
	if (ret)
		return ret;
	return !!(val & MT6369_LDO_EN_MASK);
}

static int mt6369_sd_enable(struct regulator_dev *rdev)
{
	struct mt6369_sdcard_reg *sd = rdev_get_drvdata(rdev);
	int ret;

	/*
	 * Ensure hardware EINT gating on VMCH is disabled so software EN
	 * (0x1c95 bit 0) directly controls the rail; mmc_core handles card
	 * removal power-off via cd-gpios.
	 */
	if (sd->hw->eint_reg) {
		ret = pmif_update_verified(sd->hw->eint_reg,
					   MT6369_VMCH_EINT_EN_MASK, 0);
		if (ret)
			return ret;
	}

	ret = pmif_update_verified(sd->hw->en_reg, MT6369_LDO_EN_MASK,
				   MT6369_LDO_EN_MASK);
	if (ret)
		return ret;

	usleep_range(1000, 1500);
	if (debug)
		dev_info(sd->dev, "%s: enabled\n", sd->hw->name);
	return 0;
}

static int mt6369_sd_disable(struct regulator_dev *rdev)
{
	struct mt6369_sdcard_reg *sd = rdev_get_drvdata(rdev);
	int ret;

	ret = pmif_update_verified(sd->hw->en_reg, MT6369_LDO_EN_MASK, 0);
	if (ret)
		return ret;

	if (sd->hw->disable_delay_us)
		usleep_range(sd->hw->disable_delay_us,
			     sd->hw->disable_delay_us + 500);

	if (debug)
		dev_info(sd->dev, "%s: disabled\n", sd->hw->name);
	return 0;
}

static const struct regulator_ops mt6369_sd_ops = {
	.list_voltage		= mt6369_sd_list_voltage,
	.map_voltage		= regulator_map_voltage_iterate,
	.get_voltage_sel	= mt6369_sd_get_voltage_sel,
	.set_voltage_sel	= mt6369_sd_set_voltage_sel,
	.enable			= mt6369_sd_enable,
	.disable		= mt6369_sd_disable,
	.is_enabled		= mt6369_sd_is_enabled,
};

static int mt6369_sdcard_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	const struct mt6369_ldo_hw *hw = of_device_get_match_data(dev);
	struct regulator_init_data *init_data;
	struct regulator_config config = { };
	struct mt6369_sdcard_reg *sd;
	struct regulator_dev *rdev;
	u8 en = 0, vsel = 0, eint = 0;
	int ret, i;

	if (!hw)
		return -EINVAL;

	sd = devm_kzalloc(dev, sizeof(*sd), GFP_KERNEL);
	if (!sd)
		return -ENOMEM;

	sd->dev = dev;
	sd->hw = hw;
	sd->desc.name = hw->name;
	sd->desc.type = REGULATOR_VOLTAGE;
	sd->desc.owner = THIS_MODULE;
	sd->desc.ops = &mt6369_sd_ops;
	sd->desc.n_voltages = ARRAY_SIZE(mt6369_ldo_volt_table2);
	sd->desc.volt_table = mt6369_ldo_volt_table2;
	sd->desc.enable_time = 680;

	platform_set_drvdata(pdev, sd);

	for (i = 0; i < 5; i++) {
		ret = pmif_read_retry(hw->en_reg, &en);
		if (!ret)
			break;
		msleep(20);
	}
	if (ret)
		return dev_err_probe(dev, ret,
				     "cannot read MT6369 %s EN over PMIF (%d)\n",
				     hw->name, ret);

	init_data = of_get_regulator_init_data(dev, dev->of_node, &sd->desc);
	if (!init_data)
		return dev_err_probe(dev, -ENOMEM,
				     "cannot parse %s regulator DT node\n",
				     hw->name);

	config.dev = dev;
	config.of_node = dev->of_node;
	config.init_data = init_data;
	config.driver_data = sd;

	rdev = devm_regulator_register(dev, &sd->desc, &config);
	if (IS_ERR(rdev))
		return dev_err_probe(dev, PTR_ERR(rdev),
				     "cannot register %s regulator\n",
				     hw->name);

	pmif_read_retry(hw->en_reg, &en);
	pmif_read_retry(hw->vosel_reg, &vsel);
	if (hw->eint_reg) {
		pmif_read_retry(hw->eint_reg, &eint);
		dev_info(dev, "MT6369 %s on SID %u: EN 0x%02x (en=%u, lp=%u), VOSEL 0x%02x (%u uV), EINT 0x%02x\n",
			 hw->name, MT6369_SID, en, !!(en & MT6369_LDO_EN_MASK),
			 !!(en & MT6369_LDO_LP_MASK),
			 (unsigned int)(vsel & MT6369_LDO_VOSEL_MASK),
			 mt6369_ldo_volt_table2[vsel & MT6369_LDO_VOSEL_MASK],
			 eint);
	} else {
		dev_info(dev, "MT6369 %s on SID %u: EN 0x%02x (en=%u, lp=%u), VOSEL 0x%02x (%u uV)\n",
			 hw->name, MT6369_SID, en, !!(en & MT6369_LDO_EN_MASK),
			 !!(en & MT6369_LDO_LP_MASK),
			 (unsigned int)(vsel & MT6369_LDO_VOSEL_MASK),
			 mt6369_ldo_volt_table2[vsel & MT6369_LDO_VOSEL_MASK]);
	}

	return 0;
}

static const struct of_device_id mt6369_sdcard_of_match[] = {
	{ .compatible = "mediatek,mt6369-vmch", .data = &mt6369_vmch_hw },
	{ .compatible = "mediatek,mt6369-vmc",  .data = &mt6369_vmc_hw  },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6369_sdcard_of_match);

static struct platform_driver mt6369_sdcard_driver = {
	.probe = mt6369_sdcard_probe,
	.driver = {
		.name = DRV_NAME,
		.of_match_table = mt6369_sdcard_of_match,
	},
};
module_platform_driver(mt6369_sdcard_driver);

MODULE_SOFTDEP("pre: beryl_pmif");
MODULE_DESCRIPTION("MT6369 VMCH/VMC SD-card LDO regulators over AP PMIF for MT6855 beryl");
MODULE_AUTHOR("beryl mainline port");
MODULE_LICENSE("GPL");

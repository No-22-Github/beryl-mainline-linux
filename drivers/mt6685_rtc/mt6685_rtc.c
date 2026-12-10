// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal MT6685 RTC driver for beryl (MT6855).
 *
 * The MT6685 sits on SPMI (SID 9) behind the AP PMIF block.  Mainline has no
 * SPMI controller for MT6855 yet, so this driver talks to the PMIF registers
 * directly, using the same byte-level transaction sequence that the ported
 * wmt_drv uses (and that has been proven on this board for MT6363/MT6369/
 * MT6685 accesses).
 *
 * Register layout and the read/set protocol come from MediaTek's downstream
 * drivers/rtc/rtc-mt6685.c.  Only read_time/set_time are implemented; alarms,
 * power-off alarms and EOSC calibration are left for later.
 */
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/rtc.h>
#include <linux/spinlock.h>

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

#define MT6685_SID			0x09

/* RTC register block (DT: base = <0x580>) */
#define RTC_BASE			0x580
#define RTC_BBPU			(RTC_BASE + 0x08)
#define RTC_TC_SEC			(RTC_BASE + 0x12)
#define RTC_TC_MIN			(RTC_BASE + 0x14)
#define RTC_TC_HOU			(RTC_BASE + 0x16)
#define RTC_TC_DOM			(RTC_BASE + 0x18)
#define RTC_TC_DOW			(RTC_BASE + 0x1a)
#define RTC_TC_MTH			(RTC_BASE + 0x1c)
#define RTC_TC_YEA			(RTC_BASE + 0x1e)
#define RTC_WRTGR			(RTC_BASE + 0x42)

/* PMIC top clock / write-protect registers */
#define TOP_DIG_WPK			0x03a8
#define TOP_DIG_WPK_H			0x03a9
#define SCK_TOP_CKPDN_CON0_L_SET	0x0515
#define SCK_TOP_CKPDN_CON0_L_CLR	0x0516
#define RG_RTC_MCLK_PDN_MASK		BIT(4)

#define RTC_BBPU_KEY			0x4300
#define RTC_BBPU_RELOAD			BIT(5)
#define RTC_BBPU_PWREN			BIT(0)

#define RTC_TC_SEC_MASK			0x3f
#define RTC_TC_MIN_MASK			0x3f
#define RTC_TC_HOU_MASK			0x1f
#define RTC_TC_DOM_MASK			0x1f
#define RTC_TC_MTH_MASK			0x0f
#define RTC_TC_YEA_MASK			0x7f

/* HW year 0 == 1968 (see downstream rtc-mt6685.c) */
#define RTC_MIN_YEAR_OFFSET		68

static void __iomem *pmif_base;
static DEFINE_SPINLOCK(pmif_lock);
static DEFINE_MUTEX(rtc_lock);

static int pmif_rd8(u16 addr, u8 *val)
{
	unsigned long flags;
	u32 sta;
	int i;

	if (!pmif_base)
		return -ENOMEM;

	spin_lock_irqsave(&pmif_lock, flags);
	for (i = 0; i < 1000; i++) {
		sta = readl(pmif_base + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_IDLE)
			break;
		udelay(10);
	}
	if (i >= 1000) {
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
			writel(1, pmif_base + PMIF_SWINF2_VLD_CLR);
		spin_unlock_irqrestore(&pmif_lock, flags);
		return -ETIMEDOUT;
	}

	writel((PMIF_CMD_EXT_REG_LONG << 30) | ((u32)MT6685_SID << 24) | addr,
	       pmif_base + PMIF_SWINF2_ACC);

	for (i = 0; i < 1000; i++) {
		sta = readl(pmif_base + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
			break;
		udelay(10);
	}
	if (i >= 1000) {
		spin_unlock_irqrestore(&pmif_lock, flags);
		return -ETIMEDOUT;
	}

	*val = readl(pmif_base + PMIF_SWINF2_RDATA) & 0xff;
	writel(1, pmif_base + PMIF_SWINF2_VLD_CLR);
	spin_unlock_irqrestore(&pmif_lock, flags);
	return 0;
}

static int pmif_wr8(u16 addr, u8 val)
{
	unsigned long flags;
	u32 sta;
	int i;

	if (!pmif_base)
		return -ENOMEM;

	spin_lock_irqsave(&pmif_lock, flags);
	for (i = 0; i < 1000; i++) {
		sta = readl(pmif_base + PMIF_SWINF2_STA);
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_IDLE)
			break;
		udelay(10);
	}
	if (i >= 1000) {
		if (PMIF_GET_SWINF(sta) == PMIF_SWINF_WFVLDCLR)
			writel(1, pmif_base + PMIF_SWINF2_VLD_CLR);
		spin_unlock_irqrestore(&pmif_lock, flags);
		return -ETIMEDOUT;
	}

	writel(val, pmif_base + PMIF_SWINF2_WDATA);
	writel((PMIF_CMD_EXT_REG_LONG << 30) | BIT(29) |
	       ((u32)MT6685_SID << 24) | addr, pmif_base + PMIF_SWINF2_ACC);
	spin_unlock_irqrestore(&pmif_lock, flags);
	return 0;
}

static int pmif_rd16(u16 addr, u16 *val)
{
	u8 lo, hi;
	int ret;

	ret = pmif_rd8(addr, &lo);
	if (ret)
		return ret;
	ret = pmif_rd8(addr + 1, &hi);
	if (ret)
		return ret;
	*val = lo | (hi << 8);
	return 0;
}

static int pmif_wr16(u16 addr, u16 val)
{
	int ret;

	ret = pmif_wr8(addr, val & 0xff);
	if (ret)
		return ret;
	return pmif_wr8(addr + 1, val >> 8);
}

static void rtc_mclk_on(void)
{
	pmif_wr8(TOP_DIG_WPK, 0x15);
	pmif_wr8(TOP_DIG_WPK_H, 0x63);
	pmif_wr8(SCK_TOP_CKPDN_CON0_L_CLR, RG_RTC_MCLK_PDN_MASK);
	mdelay(1);
}

static void rtc_mclk_off(void)
{
	pmif_wr8(TOP_DIG_WPK, 0x15);
	pmif_wr8(TOP_DIG_WPK_H, 0x63);
	pmif_wr8(SCK_TOP_CKPDN_CON0_L_SET, RG_RTC_MCLK_PDN_MASK);
	mdelay(1);
}

static int rtc_trigger(void)
{
	return pmif_wr8(RTC_WRTGR, 1);
}

static int mt6685_rtc_read_time(struct device *dev, struct rtc_time *tm)
{
	u16 data[7], bbpu = 0;
	int ret, i;

	mutex_lock(&rtc_lock);

	rtc_mclk_on();

	ret = pmif_rd16(RTC_BBPU, &bbpu);
	if (ret)
		goto out;

	if (!(bbpu & RTC_BBPU_PWREN)) {
		ret = pmif_wr16(RTC_BBPU, RTC_BBPU_KEY | RTC_BBPU_PWREN);
		if (ret)
			goto out;
		ret = rtc_trigger();
		if (ret)
			goto out;
	}

	ret = pmif_wr16(RTC_BBPU, bbpu | RTC_BBPU_KEY | RTC_BBPU_RELOAD);
	if (ret)
		goto out;
	ret = rtc_trigger();
	if (ret)
		goto out;

	rtc_mclk_off();

	for (i = 0; i < 7; i++) {
		ret = pmif_rd16(RTC_TC_SEC + i * 2, &data[i]);
		if (ret)
			goto out;
	}

	memset(tm, 0, sizeof(*tm));
	tm->tm_sec = data[0] & RTC_TC_SEC_MASK;
	tm->tm_min = data[1] & RTC_TC_MIN_MASK;
	tm->tm_hour = data[2] & RTC_TC_HOU_MASK;
	tm->tm_mday = data[3] & RTC_TC_DOM_MASK;
	tm->tm_mon = (data[5] & RTC_TC_MTH_MASK) - 1;
	tm->tm_year = (data[6] & RTC_TC_YEA_MASK) + RTC_MIN_YEAR_OFFSET;

out:
	mutex_unlock(&rtc_lock);
	return ret;
}

static int mt6685_rtc_set_time(struct device *dev, struct rtc_time *tm)
{
	u16 data[7], bbpu = 0;
	int ret, i;

	if (tm->tm_year < RTC_MIN_YEAR_OFFSET || tm->tm_year > 127)
		return -EINVAL;

	data[0] = tm->tm_sec;
	data[1] = tm->tm_min;
	data[2] = tm->tm_hour;
	data[3] = tm->tm_mday;
	data[4] = tm->tm_wday & 0x7;
	data[5] = tm->tm_mon + 1;
	data[6] = tm->tm_year - RTC_MIN_YEAR_OFFSET;

	mutex_lock(&rtc_lock);

	rtc_mclk_on();

	ret = pmif_rd16(RTC_BBPU, &bbpu);
	if (ret)
		goto out;
	if (!(bbpu & RTC_BBPU_PWREN)) {
		ret = pmif_wr16(RTC_BBPU, RTC_BBPU_KEY | RTC_BBPU_PWREN);
		if (ret)
			goto out;
		ret = rtc_trigger();
		if (ret)
			goto out;
	}

	for (i = 0; i < 7; i++) {
		ret = pmif_wr16(RTC_TC_SEC + i * 2, data[i]);
		if (ret)
			goto out;
	}

	ret = rtc_trigger();

out:
	rtc_mclk_off();
	mutex_unlock(&rtc_lock);
	return ret;
}

static const struct rtc_class_ops mt6685_rtc_ops = {
	.read_time = mt6685_rtc_read_time,
	.set_time = mt6685_rtc_set_time,
};

static int mt6685_rtc_probe(struct platform_device *pdev)
{
	struct rtc_device *rtc;
	struct rtc_time tm = { 0 };
	int ret;

	pmif_base = ioremap(MT6855_PMIF_BASE, 0x1000);
	if (!pmif_base)
		return -ENOMEM;

	ret = mt6685_rtc_read_time(&pdev->dev, &tm);
	if (ret) {
		dev_err(&pdev->dev, "cannot read MT6685 RTC: %d\n", ret);
		return ret;
	}
	dev_info(&pdev->dev, "RTC time %04d-%02d-%02d %02d:%02d:%02d\n",
		 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		 tm.tm_hour, tm.tm_min, tm.tm_sec);

	rtc = devm_rtc_allocate_device(&pdev->dev);
	if (IS_ERR(rtc))
		return PTR_ERR(rtc);

	rtc->ops = &mt6685_rtc_ops;
	rtc->range_min = RTC_TIMESTAMP_BEGIN_2000;
	rtc->range_max = RTC_TIMESTAMP_END_2099;

	return devm_rtc_register_device(rtc);
}

static void mt6685_rtc_remove(struct platform_device *pdev)
{
	iounmap(pmif_base);
	pmif_base = NULL;
}

static struct platform_driver mt6685_rtc_driver = {
	.probe = mt6685_rtc_probe,
	.remove = mt6685_rtc_remove,
	.driver = {
		.name = "mt6685-rtc",
	},
};

static struct platform_device *mt6685_rtc_pdev;

static int __init mt6685_rtc_init(void)
{
	int ret;

	mt6685_rtc_pdev = platform_device_register_simple("mt6685-rtc", -1,
							  NULL, 0);
	if (IS_ERR(mt6685_rtc_pdev))
		return PTR_ERR(mt6685_rtc_pdev);

	ret = platform_driver_register(&mt6685_rtc_driver);
	if (ret)
		platform_device_unregister(mt6685_rtc_pdev);
	return ret;
}

static void __exit mt6685_rtc_exit(void)
{
	platform_driver_unregister(&mt6685_rtc_driver);
	platform_device_unregister(mt6685_rtc_pdev);
}

module_init(mt6685_rtc_init);
module_exit(mt6685_rtc_exit);

MODULE_DESCRIPTION("MT6685 RTC (MT6855 beryl, minimal SPMI driver)");
MODULE_LICENSE("GPL");

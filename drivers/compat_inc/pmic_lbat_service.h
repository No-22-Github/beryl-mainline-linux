/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _COMPAT_PMIC_LBAT_SERVICE_H
#define _COMPAT_PMIC_LBAT_SERVICE_H

#include <linux/err.h>

struct lbat_user {
	int dummy;
};

static inline struct lbat_user *lbat_user_register(const char *name,
						   unsigned int hv_thd,
						   unsigned int lv1_thd,
						   unsigned int lv2_thd,
						   void (*cb)(unsigned int))
{
	return ERR_PTR(-ENODEV);
}

static inline int lbat_user_set_debounce(struct lbat_user *user,
					 unsigned int hv_deb_prd,
					 unsigned int hv_deb_times,
					 unsigned int lv_deb_prd,
					 unsigned int lv_deb_times)
{
	return 0;
}

static inline int lbat_user_modify_thd_locked(struct lbat_user *user,
					      unsigned int hv_thd,
					      unsigned int lv1_thd,
					      unsigned int lv2_thd)
{
	return 0;
}

static inline unsigned int lbat_read_volt(void)
{
	return 4000;
}

#endif /* _COMPAT_PMIC_LBAT_SERVICE_H */

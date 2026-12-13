/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Small helpers shared by the beryl SCP transport sources.
 */

#ifndef __SCP_PLATFORM_H__
#define __SCP_PLATFORM_H__

#include <linux/device.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/ioport.h>

/*
 * The vendor driver uses devm_ioremap_resource(), which also calls
 * devm_request_mem_region() and therefore fails with -EBUSY if any other
 * driver (or a previous probe attempt) claimed the range.  All SCP/mbox
 * ranges are mapped non-exclusively here: we only need the mapping, and
 * several tiny 4-byte "mboxN_init" windows live back to back.
 */
static inline void __iomem *scp_devm_ioremap_resource(struct device *dev,
		const struct resource *res)
{
	if (!res)
		return IOMEM_ERR_PTR(-EINVAL);

	return devm_ioremap(dev, res->start, resource_size(res));
}

#endif

/* SPDX-License-Identifier: GPL-2.0 */
/* Minimal linux/pfn_t.h shim for Linux 7.x where pfn_t was removed. */
#ifndef _BERYL_LINUX_PFN_T_H
#define _BERYL_LINUX_PFN_T_H

#include <linux/mm.h>
#include <linux/pfn.h>

typedef struct {
	u64 val;
} pfn_t;

static inline pfn_t phys_to_pfn_t(phys_addr_t addr, u64 flags)
{
	pfn_t p = { .val = (addr >> PAGE_SHIFT) | flags };
	return p;
}

static inline unsigned long pfn_t_to_pfn(pfn_t pfn)
{
	return (unsigned long)(pfn.val & ~((u64)0xFULL << 60));
}

static inline struct page *pfn_t_to_page(pfn_t pfn)
{
	return pfn_to_page(pfn_t_to_pfn(pfn));
}

static inline bool pfn_t_valid(pfn_t pfn)
{
	return pfn_valid(pfn_t_to_pfn(pfn));
}

#endif /* _BERYL_LINUX_PFN_T_H */

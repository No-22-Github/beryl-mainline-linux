#ifndef _COMPAT_SDIO_OPS_H
#define _COMPAT_SDIO_OPS_H
#include <linux/mmc/card.h>
static inline int mmc_io_rw_direct(struct mmc_card *card, int write, unsigned fn, unsigned addr, u8 in, u8 *out) { return -EOPNOTSUPP; }
#endif

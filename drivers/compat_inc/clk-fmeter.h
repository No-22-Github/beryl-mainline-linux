#ifndef _COMPAT_CLK_FMETER_H
#define _COMPAT_CLK_FMETER_H
static inline unsigned int mt_get_fmeter_freq(unsigned int id, int type) { return 0; }
#define ABIST 0
#define CKGEN 1
#endif

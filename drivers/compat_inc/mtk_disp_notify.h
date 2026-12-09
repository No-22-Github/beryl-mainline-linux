#ifndef _COMPAT_MTK_DISP_NOTIFY_H
#define _COMPAT_MTK_DISP_NOTIFY_H
#include <linux/notifier.h>
#define MTK_DISP_EVENT_BLANK 0
#define MTK_DISP_EARLY_EVENT_BLANK 1
#define MTK_DISP_BLANK_UNBLANK 0
#define MTK_DISP_BLANK_POWERDOWN 1
extern int mtk_disp_notifier_register(const char *source, struct notifier_block *nb);
extern int mtk_disp_notifier_unregister(struct notifier_block *nb);
#endif

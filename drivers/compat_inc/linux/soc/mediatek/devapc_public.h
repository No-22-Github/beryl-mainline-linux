#ifndef _COMPAT_DEVAPC_PUBLIC_H
#define _COMPAT_DEVAPC_PUBLIC_H
#include <linux/list.h>
enum infra_subsys_id { INFRA_SUBSYS_CONN = 0 };
struct devapc_vio_callbacks {
	struct list_head list;
	enum infra_subsys_id id;
	void (*debug_dump)(void);
};
static inline void register_devapc_vio_callback(struct devapc_vio_callbacks *viocb) {}
#endif

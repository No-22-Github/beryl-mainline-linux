#ifndef _COMPAT_OF_GPIO_H
#define _COMPAT_OF_GPIO_H
#include <linux/gpio.h>
#include <linux/of.h>
static inline int of_get_named_gpio(struct device_node *np, const char *propname, int index) { return -ENOENT; }
static inline int of_get_named_gpio_flags(struct device_node *np, const char *propname, int index, unsigned int *flags) { return -ENOENT; }
#endif

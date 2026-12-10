# Out-of-tree MT6375 battery/charger driver for mainline Linux on MT6855 (beryl).
#
# KDIR must point at a kernel tree that was built with mt6855_beryl_defconfig
# plus kernel/patches/0002-i2c-mt65xx-mt6855-support.patch (otherwise the
# i2c5 controller never probes and this driver has nothing to talk to).
obj-m += mt6375_beryl.o

# Out-of-tree MT6369 VTP (touch 3.0 V LDO) regulator for mainline Linux on
# MT6855 (beryl).
#
# Talks to the PMIC through the AP PMIF registers that wmt_drv initialises
# (same primitives as mt6363_keys and mt6685_rtc), so it does not need a
# mainline MT6855 SPMI controller or an MT6369 MFD/regulator driver.
obj-m += mt6369_vtp.o

# Out-of-tree MT6369 VTP (touch 3.0 V LDO) regulator for mainline Linux on
# MT6855 (beryl).
#
# Talks to the PMIC through the shared beryl_pmif SWINF2 arbiter (used by
# wmt_drv, mt6363_keys and mt6685_rtc as well), so it does not need a
# mainline MT6855 SPMI controller or an MT6369 MFD/regulator driver.
obj-m += mt6369_vtp.o

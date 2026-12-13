# SOEM on the E907, built inside the Lume SDK's rtos tree as projects/t153_e907/ehmi/src/soem/
# (install_sdk.sh copies it there): the unmodified upstream core of firmware/components/soem/SOEM,
# the shared port files (nicdrv.c, the patched ec_config.c, pdo_layout.c) and the E907 OSAL and
# hardware layer of luckfox/e907/soem. Include paths: ../../Makefile (subdir-ccflags-y).
obj-y += SOEM/src/ec_base.o
obj-y += SOEM/src/ec_coe.o
obj-y += SOEM/src/ec_dc.o
obj-y += SOEM/src/ec_eoe.o
obj-y += SOEM/src/ec_foe.o
obj-y += SOEM/src/ec_main.o
obj-y += SOEM/src/ec_print.o
obj-y += SOEM/src/ec_soe.o
obj-y += port/ec_config.o
obj-y += port/pdo_layout.o
obj-y += port/nicdrv.o
obj-y += port/osal_e907.o
obj-y += port/oshw_e907.o

# upstream code is compiled as-is (as in firmware/components/soem/CMakeLists.txt)
ccflags-y += -Wno-unused-parameter -Wno-format -Wno-address-of-packed-member

#!/bin/bash
# Adds the E907 project "t153_e907_ehmi" to the Lume SDK's rtos tree and builds it.
# Runs inside the SDK container (lume-build) as user build:
#   install_sdk.sh <dir with luckfox/e907> <firmware/components/soem> [build]
# The project is a copy of t153_e907/demo (which the SDK ships) plus our sources:
# src/ehmi_e907.c, src/ehmi_soem.c and src/soem/ (SOEM's upstream core, the shared port files of
# firmware/components/soem/port and the E907 layer of luckfox/e907/soem);
# the demo itself is not changed. Three SDK files get one entry each (idempotent):
#   lichee/rtos/projects/Kconfig, lichee/rtos/projects/t153_e907/Makefile,
#   and the new project's own copies (defconfig, Makefile, src/main.c).
set -e
SRC=${1:?luckfox/e907 dir}
SOEM=${2:?firmware/components/soem dir}
SDK=${LUME_SDK:-/work/Lume-sdk}
R=$SDK/rtos/lichee/rtos
P=$R/projects/t153_e907/ehmi
B=$SDK/rtos/board/t153_e907/ehmi

if [ ! -d "$P" ]; then
    cp -a $R/projects/t153_e907/demo "$P"
    sed -i 's/^CONFIG_PROJECT_T153_E907_DEMO=y/CONFIG_PROJECT_T153_E907_EHMI=y/' "$P/defconfig"
    echo 'obj-y += src/ehmi_e907.o' >> "$P/Makefile"
    # start our task from cpu0_app_entry, just before it deletes itself
    sed -i '/^void cpu0_app_entry/,/^}/ s/^\tvTaskDelete(NULL);/\textern void ehmi_e907_start(void);\n\tehmi_e907_start();\n&/' "$P/src/main.c"
    grep -q ehmi_e907_start "$P/src/main.c" || { echo "main.c patch failed"; exit 1; }
fi
[ -d "$B" ] || cp -a $SDK/rtos/board/t153_e907/demo "$B"
# The SDK's ethernet examples put about 98 KB of buffers in the 100 KB non-cache
# region; ours need 38 KB, so leave the examples out.
sed -i 's/^CONFIG_HAL_TEST_ETHERNET=y/# CONFIG_HAL_TEST_ETHERNET is not set/' "$P/defconfig"

grep -q PROJECT_T153_E907_EHMI $R/projects/Kconfig || \
    sed -i '/^config PROJECT_T153_E907_BGA_DEMO/i config PROJECT_T153_E907_EHMI\n\tbool "t153 e907 EthercatHMI EtherCAT core"\n\tselect PROJECT_T153_E907\n\t---help---\n\t\tEthercatHMI: EtherCAT on the E907 of the Luckfox Lume\n' \
    $R/projects/Kconfig
grep -q 'T153_E907_EHMI' $R/projects/t153_e907/Makefile || \
    echo 'obj-$(CONFIG_PROJECT_T153_E907_EHMI) += ehmi/' >> $R/projects/t153_e907/Makefile

cp "$SRC/src/"*.c "$SRC/src/"*.h "$P/src/"
grep -q 'src/ehmi_soem.o' "$P/Makefile" || echo 'obj-y += src/ehmi_soem.o' >> "$P/Makefile"

# SOEM: rebuilt from the repo on every run
S=$P/src/soem
rm -rf "$S"
mkdir -p "$S/SOEM/src" "$S/port/include/soem"
cp -a "$SOEM/SOEM/include" "$SOEM/SOEM/osal" "$S/SOEM/"
for f in ec_base ec_coe ec_dc ec_eoe ec_foe ec_main ec_print ec_soe; do cp "$SOEM/SOEM/src/$f.c" "$S/SOEM/src/"; done
for f in ec_config.c pdo_layout.c nicdrv.c nicdrv.h oshw.h soem_port_hooks.h; do cp "$SOEM/port/$f" "$S/port/"; done
cp "$SOEM/port/include/soem/ec_options.h" "$S/port/include/soem/"
cp "$SOEM/port/include/soem_esp.h" "$S/port/include/"
cp "$SRC/soem/"*.c "$SRC/soem/"*.h "$S/port/"
cp "$SRC/soem/Makefile" "$S/Makefile"
grep -q 'src/soem/' "$P/Makefile" || cat >> "$P/Makefile" <<'MK'
obj-y += src/soem/
# SOEM headers, for src/soem and ehmi_e907.c (paths from the rtos root)
subdir-ccflags-y += -I projects/t153_e907/ehmi/src/soem/port -I projects/t153_e907/ehmi/src/soem/port/include
subdir-ccflags-y += -I projects/t153_e907/ehmi/src/soem/SOEM/include -I projects/t153_e907/ehmi/src/soem/SOEM/osal
MK

if [ "$3" = build ]; then
    cd $SDK/rtos
    source envsetup.sh >/dev/null
    lunch_rtos t153_e907_ehmi >/dev/null
    mrtos 2>&1 | tail -30
    ls -l $R/build/t153_e907_ehmi/img/rt_system.elf
fi

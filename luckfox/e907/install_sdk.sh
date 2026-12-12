#!/bin/bash
# Adds the E907 project "t153_e907_ehmi" to the Lume SDK's rtos tree and builds it.
# Runs inside the SDK container (lume-build) as user build:
#   install_sdk.sh <dir with ehmi_e907.c> [build]
# The project is a copy of t153_e907/demo (which the SDK ships) plus our sources;
# the demo itself is not changed. Three SDK files get one entry each (idempotent):
#   lichee/rtos/projects/Kconfig, lichee/rtos/projects/t153_e907/Makefile,
#   and the new project's own copies (defconfig, Makefile, src/main.c).
set -e
SRC=${1:?source dir}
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

cp "$SRC/ehmi_e907.c" "$P/src/ehmi_e907.c"

if [ "$2" = build ]; then
    cd $SDK/rtos
    source envsetup.sh >/dev/null
    lunch_rtos t153_e907_ehmi >/dev/null
    mrtos 2>&1 | tail -30
    ls -l $R/build/t153_e907_ehmi/img/rt_system.elf
fi

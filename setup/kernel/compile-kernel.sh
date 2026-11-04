#!/bin/bash

# must run in the same shell, hence source instead of ./
source "$HOME/code/cloudlab-lab-prep/setup/load-envs.sh"

cd ~/code/linux
# write .config from kernel's default settings + merge config from KERNEL_CONFIG_FILE
make x86_64_defconfig
scripts/kconfig/merge_config.sh -m .config $KERNEL_CONFIG_FILE

# sets CONFIG_LOCALVERSION to $LOCALVERSION
scripts/config --set-str LOCALVERSION $LOCALVERSION
# takes the merged .config (defconfig + kernel.config + LOCALVERSION) and fills in the rest
make olddefconfig
echo "✅ merged .config with $KERNEL_CONFIG_FILE and set LOCALVERSION to $LOCALVERSION"

make -j"$(nproc)"
echo "✅ compiled kernel"
# write down the release
make -s kernelrelease
echo "✅ wrote down the release"
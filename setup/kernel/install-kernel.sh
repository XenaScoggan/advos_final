#!/bin/bash
set -euo pipefail

cd "$HOME/code/linux"
release=$(make -s kernelrelease)

sudo make modules_install
sudo make install
# modules_install must come first. The initramfs is what loads this node's
# NVMe and NIC drivers, which stay modular in the running Ubuntu config.
sudo update-initramfs -c -k "$release"
sudo update-grub

if [[ ! -f "/boot/vmlinuz-$release" ]]; then
	echo "missing /boot/vmlinuz-$release" >&2
	exit 1
fi
if [[ ! -f "/boot/initrd.img-$release" ]]; then
	echo "missing /boot/initrd.img-$release" >&2
	exit 1
fi
if ! grep -q "$release" /boot/grub/grub.cfg; then
	echo "grub has no menu entry for $release" >&2
	exit 1
fi

sync
echo "✅ installed $release with its initramfs, rebooting..."
sudo reboot

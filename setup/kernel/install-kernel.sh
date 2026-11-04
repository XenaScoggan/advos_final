#!/bin/bash

# install a new kernel and its matching modules onto this VM’s disk
cd ~/code/linux
sudo make modules_install # installs modules under /lib/modules/RELEASE/ (copies .ko files into /lib/modules/7.1.0-lab1-01/)
sudo make install # puts the kernel and its configuration in /boot/

# rewrites the GRUB menu so the new kernel is a boot entry. The stock Ubuntu kernel stays installed as a fallback.
sudo update-grub

echo "✅ installed kernel and modules, rebooting..."
sudo reboot
#!/bin/bash


# cd ~/code
# git clone https://github.com/qemu/qemu.git
# cd qemu
# mkdir build
# cd build
# # Tells QEMU to only build qemu-system-x86_64 (saves ~80% of compile time).
# # Enables Linux kernel-level hardware acceleration (essential for speed on Linux hosts).
# # Keeps debugging symbols intact so you can trace execution with gdb when hacking device models.
# ../configure --target-list=x86_64-softmmu --enable-kvm --enable-debug
# # Builds QEMU using all available CPU cores for maximum parallelization.
# make -j$(nproc)

# # verify
# ./qemu-system-x86_64 --version


sudo apt update
sudo apt install -y qemu-system-x86 qemu-utils libvirt-daemon-system
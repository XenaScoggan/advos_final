#!/bin/bash

# create seed.iso
xorriso -as mkisofs -output "$HOME/code/seed.iso" -volid CIDATA -joliet -rock ~/code/cloudlab-lab-prep/setup/vm/user-data ~/code/cloudlab-lab-prep/setup/vm/meta-data

# port 2222 on remote server directly linked to port 22 inside your VM.
# vm gets 3/4 of host cpu and ram, keep host SMT topology
CPUS=$(( $(nproc) * 3 / 4 ))
THREADS=$(lscpu | awk -F: '/Thread\(s\) per core/ {gsub(/ /,"",$2); print $2}')
CORES=$(( CPUS / THREADS ))
MEM_GB=$(( $(awk '/MemTotal/ {print $2}' /proc/meminfo) * 3 / 4 / 1024 / 1024 ))

# skip the GRUB edit
#   -append is ignored when the ISO boots through GRUB
#   point QEMU at the live kernel instead:
ISO="$HOME/code/ubuntu-26.04-live-server-amd64.iso"
MNT=/tmp/ubuntu-iso
mkdir -p "$MNT"
sudo mount -o loop,ro "$ISO" "$MNT"

qemu-system-x86_64 \
    -accel kvm \
    -machine q35 \
    -cpu host,+topoext \
    -smp ${CPUS},sockets=1,cores=${CORES},threads=${THREADS} \
    -m ${MEM_GB}G \
    -drive file="$HOME/code/ubuntu-disk.qcow2",format=qcow2,if=virtio \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22 \
    -device virtio-net-pci,netdev=net0 \
    -cdrom "$HOME/code/ubuntu-26.04-live-server-amd64.iso" \
    -bios /usr/share/ovmf/OVMF.fd \
    -nographic \
    -serial mon:stdio \
    -kernel "$MNT/casper/vmlinuz" \
    -initrd "$MNT/casper/initrd" \
    -append "console=ttyS0,115200n8 ---" \
    -boot d
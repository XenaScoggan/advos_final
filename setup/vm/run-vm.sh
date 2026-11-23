#!/bin/bash
set -euo pipefail

# port 2222 on remote server directly linked to port 22 inside your VM.
# vm gets 3/4 of host cpu and ram, keep host SMT topology
CPUS=$(( $(nproc) * 3 / 4 ))
THREADS=$(lscpu | awk -F: '/Thread\(s\) per core/ {gsub(/ /,"",$2); print $2}')
CORES=$(( CPUS / THREADS ))
MEM_GB=$(( $(awk '/MemTotal/ {print $2}' /proc/meminfo) * 3 / 4 / 1024 / 1024 ))

# user netdev stays the SSH path (laptop -> host:2222 -> guest, guest -> 10.0.2.2).
# It has one queue. Memcached traffic uses the tap below, which has four.
# Guest address on that tap is 192.168.100.2 (setup/vm/99-queues.yaml).
TAP=qtap0
BR=br0
sudo ip link del "$TAP" 2>/dev/null || true
sudo ip tuntap add dev "$TAP" mode tap user "$USER" multi_queue
sudo ip link add "$BR" type bridge 2>/dev/null || true
sudo ip link set "$TAP" master "$BR"
sudo ip addr replace 192.168.100.1/24 dev "$BR"
sudo ip link set "$TAP" up
sudo ip link set "$BR" up
# Without this, QEMU cannot open /dev/vhost-net and copies every packet itself.
sudo modprobe vhost_net
sudo chmod a+rw /dev/vhost-net

# QEMU opens the four tap queues. The default fq_codel on the first queue
# holds packets for 5ms, past the 1ms SLO. Switch to pfifo_fast once tx-3 exists.
(
    for _ in $(seq 1 50); do
        if [[ -d /sys/class/net/$TAP/queues/tx-3 ]]; then
            sudo sysctl -w net.core.default_qdisc=pfifo_fast
            sudo tc qdisc replace dev "$TAP" root handle 1: mq
            exit 0
        fi
        sleep 0.1
    done
    echo "qtap0 did not get 4 transmit queues" >&2
    exit 1
) &

# free port 11211 on the host so that QEMU can bind to it
sudo systemctl stop memcached.service 2>/dev/null || true
sudo fuser -k 11211/tcp >/dev/null 2>&1 || true

qemu-system-x86_64 \
    -accel kvm \
    -machine q35 \
    -cpu host,+topoext \
    -smp ${CPUS},sockets=1,cores=${CORES},threads=${THREADS} \
    -m ${MEM_GB}G \
    -drive file="$HOME/code/ubuntu-disk.qcow2",format=qcow2,if=virtio \
    -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22,hostfwd=tcp:127.0.0.1:11211-:11211 \
    -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:56 \
    -netdev tap,id=net1,ifname="$TAP",script=no,downscript=no,queues=4,vhost=on \
    -device virtio-net-pci,netdev=net1,mac=52:54:00:12:34:57,mq=on,rss=on,hash=on,vectors=10 \
    -bios /usr/share/ovmf/OVMF.fd \
    -nographic \
    -serial mon:stdio

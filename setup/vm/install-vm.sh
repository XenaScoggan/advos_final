#!/bin/bash

cd ~/code/cloudlab-lab-prep/setup/vm

./install-iso.sh &
iso_pid=$!

./install-qemu.sh &
qemu_pid=$!

wait "$iso_pid" || exit 1
wait "$qemu_pid" || exit 1
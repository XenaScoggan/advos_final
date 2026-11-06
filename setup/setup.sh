#!/bin/bash

root=$(cd "$(dirname "$0")/.." && pwd)

# disable SMT: 1 logical CPU per core; lasts until reboot
echo off | sudo tee /sys/devices/system/cpu/smt/control >/dev/null

sudo apt update

sudo apt install -y \
  stress-ng linux-tools-common linux-tools-generic \
  bpftrace bpftop build-essential autoconf automake \
  git clang llvm libelf-dev libbpf-dev libpcre2-dev libevent-dev pkg-config zlib1g-dev \
  pkg-config linux-headers-$(uname -r) sysstat time python3-venv \
  cmake libgoogle-perftools-dev libnuma-dev

# workload
sudo apt install -y memcached libmemcached-tools

if [[ ! -d "$root/.venv" ]]; then
	python3 -m venv "$root/.venv"
	"$root/.venv/bin/pip" install matplotlib
fi

if [[ ! -d "$root/schbench" ]]; then
  cd "$root/.."
  git clone https://github.com/masoncl/schbench.git
	cd schbench
	make -j$(nproc)
fi

if [[ ! -d "$root/gapbs" ]]; then
  cd "$root/.."
  git clone https://github.com/sbeamer/gapbs.git
  cd gapbs
  make -j$(nproc)
  ls -lh | grep -E '^(.* )?(pr|bfs|bc|cc|sssp|tc)$'
fi

if [[ ! -d "$root/memtier_benchmark" ]]; then
  cd "$root/.."
  git clone https://github.com/RedisLabs/memtier_benchmark.git
  cd memtier_benchmark
  autoreconf -ivf
  ./configure
  make -j$(nproc)
fi
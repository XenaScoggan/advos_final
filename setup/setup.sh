#!/bin/bash

root=$(cd "$(dirname "$0")/.." && pwd)

sudo apt update

sudo apt install -y \
  linux-tools-common linux-tools-generic \
  bpftrace build-essential autoconf automake \
  git clang llvm libelf-dev libbpf-dev libpcre2-dev libevent-dev pkg-config zlib1g-dev \
  pkg-config linux-headers-$(uname -r) sysstat time python3-venv \
  cmake libgoogle-perftools-dev libnuma-dev libgmp-dev sshpass autoconf automake

# workload
sudo apt install -y memcached libmemcached-tools

# Ubuntu 24.04 ships stress-ng 0.17.06, which has no --prime stressor.
if ! stress-ng --prime 1 --timeout 1 --metrics-brief 2>&1 | grep -q 'skipped: 0'; then
	sudo apt-get remove -y stress-ng
	cd "$root/.."
	if [[ ! -d stress-ng ]]; then
		git clone --depth 1 --branch V0.18.04 https://github.com/ColinIanKing/stress-ng.git
	fi
	make -C stress-ng clean
	make -C stress-ng -j"$(nproc)"
	sudo make -C stress-ng install
fi

if [[ ! -d "$root/.venv" ]]; then
	python3 -m venv "$root/.venv"
	"$root/.venv/bin/pip" install matplotlib pyyaml ruff
fi

install -m 755 "$root/setup/hooks/pre-commit" "$root/.git/hooks/pre-commit"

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
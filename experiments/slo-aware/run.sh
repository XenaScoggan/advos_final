#!/bin/bash

# disable SMT: 1 logical CPU per core; lasts until reboot
echo off | sudo tee /sys/devices/system/cpu/smt/control >/dev/null

cores=$1
sched=$2
if [[ ! "$cores" =~ ^[1-9][0-9]*$ ]]; then
	echo "cores must be a positive integer" >&2
	exit 1
fi

online=$(nproc)
if (( cores >= online )); then
	echo "cores must be less than $online so mpstat and perf have a CPU left" >&2
	exit 1
fi

test_cpus="0-$((cores - 1))"
mon_cpus="${cores}-$((online - 1))"

start_memcached() {
	sudo taskset -c "$test_cpus" memcached \
		-u memcache \
		-p 11211 \
		-m 1024 \
		-t 4
}

start_memtier() {
	taskset -c "$mon_cpus" ~/code/memtier_benchmark/memtier_benchmark \
		--server=127.0.0.1 \
		--port=11211 \
		--protocol=memcache_text \
		--threads=2 \
		--clients=50 \
		--test-time=60 \
		--ratio=1:10
}

run_gapbs() {
	sudo taskset -c "$test_cpus" ~/code/gapbs/pr -g 20 -n 10
}

# run memcached server
sudo systemctl enable --now memcached
sudo systemctl stop memcached
echo "🛑 stopped old memcached server"

start_memcached &
memcached_pid=$!
trap 'sudo kill "$memcached_pid" 2>/dev/null || true' EXIT
echo "✅ Memcached server is running on cores $test_cpus"

start_memtier &
memtier_pid=$!
echo "✅ Memcached client is running on cores $mon_cpus"

# echo "🚀 running GAPBS on cores $test_cpus..."
# run_gapbs &
# gapbs_pid=$!

wait "$memtier_pid"
# wait "$gapbs_pid"

echo "🏁 Experiment completed"
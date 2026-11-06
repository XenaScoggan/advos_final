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

config="$(cd "$(dirname "$0")" && pwd)/config.yaml"
memtier_threads=$(awk '/^[[:space:]]*thread:/ {print $2; exit}' "$config")
memtier_clients=$(awk '/^[[:space:]]*clients:/ {print $2; exit}' "$config")
memtier_time=$(awk '/^[[:space:]]*time:/ {print $2; exit}' "$config")
memtier_ratio=$(awk '/^[[:space:]]*ratio:/ {print $2; exit}' "$config")

out="$(dirname "$0")/results/$(date +%Hh%M-%d-%m-%Y)-${sched}"
mkdir -p "$out"

stop_memcached() {
	sudo systemctl stop memcached 2>/dev/null || true
	sudo pkill -x memcached 2>/dev/null || true
	for _ in $(seq 1 50); do
		ss -ltn | grep -q ':11211 ' || return 0
		sleep 0.1
	done
}

start_memcached() {
	stop_memcached
	echo "stopped old memcached server"
	sudo taskset -c "$test_cpus" memcached \
		-u memcache \
		-p 11211 \
		-m 1024 \
		-t 4
}

start_memtier() {
	ssh -i ~/.ssh/vm_to_host idhibhat@10.0.2.2 \
		"~/code/advos_final/experiments/slo-aware/run_memtier.sh $memtier_threads $memtier_clients $memtier_time $memtier_ratio" \
		> "$out/memtier.txt" 2>&1
}

run_gapbs() {
	sudo taskset -c "$test_cpus" ~/code/gapbs/pr -g 20 -n 10
}

start_memcached &
memcached_pid=$!
# polls until something is listening on port 11211, then starts the client
trap 'sudo pkill -x memcached 2>/dev/null || true' EXIT
for _ in $(seq 1 50); do
	ss -ltn | grep -q ':11211 ' && break
	sleep 0.1
done
if ! ss -ltn | grep -q ':11211 '; then
	echo "memcached did not start listening on port 11211" >&2
	exit 1
fi
echo "✅ Memcached server is running on cores $test_cpus"

start_memtier &
memtier_pid=$!
echo "✅ Memcached client is running on HOST machine (outside this VM)"

# echo "🚀 running GAPBS on cores $test_cpus..."
# run_gapbs &
# gapbs_pid=$!

wait "$memtier_pid"
# wait "$gapbs_pid"

echo "🏁 Experiment completed"
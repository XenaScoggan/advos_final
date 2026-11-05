#!/bin/bash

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

# run memcached server
sudo systemctl enable --now memcached
sudo systemctl stop memcached

sudo taskset -c $test_cpus memcached \
    -u memcache \
    -p 11211 \
    -m 1024 \
    -t 4

taskset -c $test_cpus ./pr -g 20 -n 10
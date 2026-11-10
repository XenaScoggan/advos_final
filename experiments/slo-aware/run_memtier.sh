#!/bin/bash

THREADS=$1
CLIENTS=$2
TIME=$3
RATIO=$4
if [[ -z "$THREADS" || -z "$CLIENTS" || -z "$TIME" || -z "$RATIO" ]]; then
	echo "usage: $0 <threads> <clients> <test-time> <ratio>" >&2
	exit 1
fi


# must run this workload generator on the HOST machine, not the VM.
# to prevent prevent sharing network stack + starving VM OS
# (running this on CPUs outside the workload's CPUs but still inside VM is not sufficient)
start_memtier() {
	 ~/code/memtier_benchmark/memtier_benchmark \
		--server=127.0.0.1 \
		--port=11211 \
		--protocol=memcache_text \
		--threads="$THREADS" \
		--clients="$CLIENTS" \
		--test-time="$TIME" \
		--ratio="$RATIO" 
}

start_memtier &
memtier_pid=$!
echo "✅ Memcached client is running on cores $mon_cpus"

wait "$memtier_pid"

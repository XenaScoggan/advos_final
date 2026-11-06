#!/bin/bash

# must run this workload generator on the HOST machine, not the VM.
# to prevent prevent sharing network stack + starving VM OS
# (running this on CPUs outside the workload's CPUs but still inside VM is not sufficient)
start_memtier() {
	 ~/code/memtier_benchmark/memtier_benchmark \
		--server=127.0.0.1 \
		--port=11211 \
		--protocol=memcache_text \
		--threads=2 \
		--clients=50 \
		--test-time=60 \
		--ratio=1:10
}

start_memtier &
memtier_pid=$!
echo "✅ Memcached client is running on cores $mon_cpus"

wait "$memtier_pid"

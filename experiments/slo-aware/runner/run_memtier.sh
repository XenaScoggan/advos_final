#!/bin/bash

# must run this workload generator on the HOST machine, not the VM,
# so the client does not share the VM network stack or starve the VM OS.
if [[ $# -eq 0 ]]; then
	echo "usage: $0 --option=value ..." >&2
	exit 1
fi

# Line-buffer so each realtime p99 reaches the scheduler within the second.
exec stdbuf -oL ~/code/memtier_benchmark/memtier_benchmark "$@"

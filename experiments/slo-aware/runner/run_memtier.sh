#!/bin/bash

# Manual wrapper. The experiment runner starts memtier_benchmark itself and
# pins it with taskset plus the advos-memtier cpuset.
if [[ $# -eq 0 ]]; then
	echo "usage: $0 --option=value ..." >&2
	exit 1
fi

# Line-buffer so each realtime p99 reaches the scheduler within the second.
exec stdbuf -oL ~/code/memtier_benchmark/memtier_benchmark "$@"

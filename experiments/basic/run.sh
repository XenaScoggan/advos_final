#!/bin/bash
# usage: ./test/run.sh <cores> linux|simple
# The benchmark is pinned to CPUs 0..cores-1. mpstat, perf, and the
# scx_simple loader run on the remaining CPUs.

set -euo pipefail

if [[ $# -ne 2 || ( "$2" != linux && "$2" != simple && "$2" != custom_static && "$2" != heracles && "$2" != cpuset ) ]]; then
	echo "usage: $0 <cores> linux|simple|custom_static|heracles|cpuset" >&2
	exit 1
fi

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
work_cpus="0-$((cores - 1))"
mon_cpus="${cores}-$((online - 1))"
all_cpus="0-$((online - 1))"
work_list=$(seq -s, 0 $((cores - 1)))

root=$(cd "$(dirname "$0")/../.." && pwd)
schbench=$(cd "$root/.." && pwd)/schbench/schbench
out="$root/experiments/basic/results/$(date +%Hh%M-%d-%m-%Y)-${sched}"

scx=
[[ "$sched" == simple ]] && scx="$root/scheduler/simple/build/scx_simple"
[[ "$sched" == custom_static ]] && scx="$root/scheduler/custom_static/build/scx_custom_static"
[[ "$sched" == heracles ]] && scx="$root/scheduler/heracles/build/scx_heracles"


if [[ ! -x "$schbench" ]]; then
	echo "missing schbench at $schbench" >&2
	exit 1
fi

state=$(cat /sys/kernel/sched_ext/state 2>/dev/null || echo missing)
if [[ "$state" != disabled ]]; then
	echo "sched_ext state is '$state'; stop the current scheduler first" >&2
	exit 1
fi

mkdir -p "$out"
scx_pid=
mpstat_pid=
cg=


cleanup() {
	if [[ -n "$mpstat_pid" ]]; then
		kill "$mpstat_pid" 2>/dev/null || true
		wait "$mpstat_pid" 2>/dev/null || true
		mpstat_pid=
	fi
	if [[ -n "$scx_pid" ]]; then
		sudo kill -INT "$scx_pid" 2>/dev/null || true
		wait "$scx_pid" 2>/dev/null || true
		scx_pid=
	fi
	if [[ -n "$cg" && -d "$cg" ]]; then
		sudo rmdir "$cg" 2>/dev/null || true
		cg=
	fi
	
	if [[ "$sched" == custom_static && -d "$be_cg" ]]; then
		sudo rmdir "$be_cg" 2>/dev/null || true
	fi
}
trap cleanup EXIT

be_cg=/sys/fs/cgroup/be
if [[ "$sched" == custom_static ]]; then
	sudo mkdir -p "$be_cg"
fi
if [[ -n "$scx" ]]; then
	if [[ ! -x "$scx" ]]; then
		echo "missing $scx (build it first)" >&2
		exit 1
	fi
	sudo taskset -c "$mon_cpus" "$scx" >"$out/scx_${sched}.txt" 2>&1 &
	scx_pid=$!
	attached=
	for _ in $(seq 1 50); do
		if [[ "$(cat /sys/kernel/sched_ext/state)" == enabled ]]; then
			attached=1
			break
		fi
		sleep 0.1
	done
	if [[ -z "$attached" ]]; then
		echo "$sched did not attach; see $out/scx_${sched}.txt" >&2
		exit 1
	fi
fi

# How the benchmark is confined: cgroup v2 cpuset for "cpuset", taskset otherwise.
if [[ "$sched" == cpuset ]]; then
	cg=/sys/fs/cgroup/run_cpuset_$$
	sudo sh -c "echo +cpuset > /sys/fs/cgroup/cgroup.subtree_control"
	sudo mkdir "$cg"
	sudo sh -c "echo $work_cpus > $cg/cpuset.cpus"
	pin=(sudo sh -c 'echo $$ > "$1/cgroup.procs"; shift; exec taskset -c "'"$all_cpus"'" "$@"' _ "$cg")
	stress_pin=()
else
	pin=(taskset -c "$work_cpus")
	stress_pin=(--taskset "$work_cpus")
fi


python="$root/.venv/bin/python"
if [[ ! -x "$python" ]]; then
    python=python3
fi

run_bench() {
	local name=$1
	shift # drops $1 and slides the rest down ($@)
    echo "⏰ running $name on CPUs ${work_cpus} (mpstat/perf on ${mon_cpus})..."
	LC_NUMERIC=C taskset -c "$mon_cpus" mpstat -P "$work_cpus" 1 >"$out/mpstat-${name}.txt" &
	mpstat_pid=$!
	LC_NUMERIC=C sudo taskset -c "$mon_cpus" perf stat -o "$out/perf-stat-${name}.txt" \
		-e task-clock,context-switches,cpu-migrations,page-faults \
		-- "$@" >"$out/${name}.txt" 2>&1
	kill "$mpstat_pid" 2>/dev/null || true
	wait "$mpstat_pid" 2>/dev/null || true
	mpstat_pid=
    echo "✅ done $name, plotting mpstat..."
	
	"$python" "$root/experiments/basic/plot_mpstat.py" \
		"$out/mpstat-${name}.txt" \
		"$out/mpstat-${name}.png" \
		"$work_list"
}

# $1 is 1st arg, $@ is all args
run_bench stress-ng "${pin[@]}" \
	stress-ng --cpu "$cores" "${stress_pin[@]}" --timeout 10s --metrics-brief
run_bench schbench "${pin[@]}" \
	"$schbench" -m 1 -t "$cores" -r 10

"$python" "$root/experiments/basic/summarize.py" "$out"

echo "👌 done, results in $out"

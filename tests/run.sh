#!/usr/bin/env bash
# Usage: tests/run.sh <scheduler> [unit|integration|all]
#        tests/run.sh --list
# <scheduler> is a directory name under scheduler/ (a path like scheduler/lab3-idhibhat works too).
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

list() {
  for d in "$root"/scheduler/*/; do
    n="$(basename "$d")"
    if [[ -f "$d/include/scheduler_policy.h" ]]; then echo "$n  (testable)"
    else echo "$n  (no include/scheduler_policy.h: not host-testable yet)"; fi
  done
}
if [[ "${1:-}" == "--list" || -z "${1:-}" ]]; then
  echo "usage: tests/run.sh <scheduler> [unit|integration|all]"; list
  [[ "${1:-}" == "--list" ]] && exit 0 || exit 2
fi

sched="$(basename "${1%/}")"; kind="${2:-all}"
build="$root/build/tests-$sched"
cmake -S "$root/tests" -B "$build" -DSCHEDULER="$sched" >/dev/null || { echo; list; exit 1; }
# Stable path for the editor: tests/compile_commands.json -> last scheduler configured.
ln -sf "$build/compile_commands.json" "$root/tests/compile_commands.json"
cmake --build "$build" -j"$(nproc)"
args=(--test-dir "$build" --output-on-failure)
[[ "$kind" != "all" ]] && args+=(-L "$kind")
ctest "${args[@]}"
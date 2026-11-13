#!/usr/bin/env bash
# Usage: tests/run.sh <scheduler> [unit|integration|live|all]   (all = unit+integration; live needs root + sched_ext)
#        tests/run.sh --list
# Env: GTEST_SRC=/usr/src/googletest to use a local GoogleTest instead of downloading it.
# <scheduler> is a directory name under scheduler/ (a path like scheduler/lab3-idhibhat works too).
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

list() {
  for d in "$root"/scheduler/*/; do
    n="$(basename "$d")"
    own=$(compgen -G "$d/tests/*.cc" || true)
    if [[ -f "$d/include/scheduler_policy.h" ]]; then echo "$n  (common + own tests)"
    elif [[ -n "$own" ]]; then echo "$n  (own tests only)"
    else echo "$n  (nothing to test yet: no scheduler_policy.h, no tests/*.cc)"; fi
  done
}
if [[ "${1:-}" == "--list" || -z "${1:-}" ]]; then
  echo "usage: tests/run.sh <scheduler> [unit|integration|live|all]"; list
  [[ "${1:-}" == "--list" ]] && exit 0 || exit 2
fi

sched="$(basename "${1%/}")"; kind="${2:-all}"
build="$root/build/tests-$sched"
cmake -S "$root/tests" -B "$build" -DSCHEDULER="$sched" ${GTEST_SRC:+-DGTEST_SRC="$GTEST_SRC"} >/dev/null || { echo; list; exit 1; }
# Stable path for the editor: tests/compile_commands.json -> last scheduler configured.
ln -sf "$build/compile_commands.json" "$root/tests/compile_commands.json"
cmake --build "$build" -j"$(nproc)"
args=(--test-dir "$build" --output-on-failure)
if [[ "$kind" == "all" ]]; then args+=(-LE live); else args+=(-L "$kind"); fi
ctest "${args[@]}"
#!/usr/bin/env bash
# Usage: tests/run.sh <scheduler> [unit|integration|build|live|all|full]
#        tests/run.sh --list
#        tests/run.sh --selftest          (self-test of the live harness; no scheduler needed)
#   unit, integration  host tests (all = unit + integration, the default)
#   build              does `make` in scheduler/<name>/ succeed? (skipped without clang / kernel tree)
#   live               real scheduler attached in the VM (needs root + sched_ext; skipped otherwise)
#   full               unit + integration + build + live
# Env: GTEST_SRC=/usr/src/googletest to use a local GoogleTest instead of downloading it.
#      LINUX_SRC=~/code/linux (kernel tree for the build check), SCHEDULER_BIN / SCHEDULER_OPS for live tests.
# <scheduler> is a directory name under scheduler/ (a path like scheduler/lab3-idhibhat works too).
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

list() {
  for d in "$root"/scheduler/*/; do
    n="$(basename "$d")"
    parts=()
    [[ -f "$d/include/scheduler_policy.h" ]] && parts+=("common contract tests")
    compgen -G "$d/tests/*.cc" >/dev/null && parts+=("own tests")
    compgen -G "$d/tests/live_*.cc" >/dev/null && parts+=("own live tests")
    [[ -f "$d/Makefile" ]] && parts+=("build check" "generic live tests")
    [[ -f "$d/include/slo_policy.h" ]] && parts+=("SLO host contract")
    [[ -f "$d/tests/slo_traits.h" ]] && parts+=("SLO live contract")
    if ((${#parts[@]})); then echo "$n  ($(IFS=,; echo "${parts[*]}" | sed 's/,/, /g'))"
    else echo "$n  (nothing to test yet)"; fi
  done
}
usage() { sed -n '2,11p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

if [[ "${1:-}" == "--list" ]]; then usage; echo; list; exit 0; fi
if [[ -z "${1:-}" || "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then usage; echo; list; exit 2; fi

gt=(${GTEST_SRC:+-DGTEST_SRC="$GTEST_SRC"})
if [[ "$1" == "--selftest" ]]; then
  build="$root/build/tests-selftest"
  cmake -S "$root/tests" -B "$build" -DSELFTEST_ONLY=ON "${gt[@]}" >/dev/null
  cmake --build "$build" -j"$(nproc)"
  ctest --test-dir "$build" --output-on-failure -L selftest
  exit
fi

sched="$(basename "${1%/}")"; kind="${2:-all}"
build="$root/build/tests-$sched"
cmake -S "$root/tests" -B "$build" -DSCHEDULER="$sched" "${gt[@]}" >/dev/null || { echo; list; exit 1; }
# Stable path for the editor: tests/compile_commands.json -> last scheduler configured.
ln -sf "$build/compile_commands.json" "$root/tests/compile_commands.json"
cmake --build "$build" -j"$(nproc)"
args=(--test-dir "$build" --output-on-failure)
case "$kind" in
  all)  args+=(-L '^(unit|integration)$') ;;
  full) args+=(-LE '^selftest$') ;;
  unit|integration|build|live) args+=(-L "^$kind$") ;;
  *) echo "unknown kind '$kind'"; usage; exit 2 ;;
esac
ctest "${args[@]}"
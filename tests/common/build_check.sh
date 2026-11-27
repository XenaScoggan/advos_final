#!/usr/bin/env bash
# Build check for a sched_ext scheduler: does its Makefile build the BPF object, the skeleton and
# the loader? Usage: build_check.sh <scheduler_dir>
# Exit 77 = SKIPPED (ctest convention): toolchain or kernel tree not available here.
set -uo pipefail
dir="${1:?usage: build_check.sh <scheduler_dir>}"
skip() { echo "SKIP: $*"; exit 77; }
[[ -f "$dir/Makefile" ]] || skip "no Makefile in $dir"
command -v "${CLANG:-clang}" >/dev/null || skip "clang not found"
command -v make >/dev/null || skip "make not found"
linux_src="${LINUX_SRC:-$HOME/code/linux}"
[[ -d "$linux_src/tools/sched_ext" ]] || skip "kernel tree with tools/sched_ext not found (set LINUX_SRC; looked in $linux_src)"
echo "building $dir (LINUX_SRC=$linux_src)"
LINUX_SRC="$linux_src" make -C "$dir"
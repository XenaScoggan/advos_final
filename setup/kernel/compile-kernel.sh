#!/bin/bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)

if [[ -f "$repo/.env" ]]; then
	set -a
	# shellcheck disable=SC1091
	source "$repo/.env"
	set +a
elif [[ -f "$repo/.env.template" ]]; then
	set -a
	# shellcheck disable=SC1091
	source "$repo/.env.template"
	set +a
fi

KERNEL_CONFIG_FILE=${KERNEL_CONFIG_FILE:-"$here/kernel.config"}
LOCALVERSION=${LOCALVERSION:--labx-01}
running="/boot/config-$(uname -r)"

if [[ ! -f "$running" ]]; then
	echo "missing $running" >&2
	exit 1
fi
if [[ ! -f "$KERNEL_CONFIG_FILE" ]]; then
	echo "missing $KERNEL_CONFIG_FILE" >&2
	exit 1
fi

cd "$HOME/code/linux"
cp "$running" .config
# -m only rewrites .config. olddefconfig below drops options this tree removed
# and turns on whatever CONFIG_SCHED_CLASS_EXT depends on.
scripts/kconfig/merge_config.sh -m .config "$KERNEL_CONFIG_FILE"
scripts/config --set-str LOCALVERSION "$LOCALVERSION"
make olddefconfig

if ! grep -q '^CONFIG_SCHED_CLASS_EXT=y$' .config; then
	echo "CONFIG_SCHED_CLASS_EXT did not stay enabled after olddefconfig" >&2
	exit 1
fi
echo "✅ config from $running + $KERNEL_CONFIG_FILE, LOCALVERSION=$LOCALVERSION"

make -j"$(nproc)"
release=$(make -s kernelrelease)
echo "✅ compiled $release"

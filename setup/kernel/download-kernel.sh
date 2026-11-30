#!/bin/bash
set -euo pipefail

cd "$HOME/code"
git clone --depth 1 --branch v7.1 https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git linux
cd ~/code/linux
git switch -c lab1 8cd9520d35a6c38db6567e97dd93b1f11f185dc6

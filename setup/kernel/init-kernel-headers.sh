#!/bin/bash
set -euo pipefail

sudo apt-get update
sudo apt-get install -y \
	build-essential flex bison bc rsync cpio zstd kmod \
	libssl-dev libelf-dev dwarves \
	initramfs-tools \
	"linux-headers-$(uname -r)"

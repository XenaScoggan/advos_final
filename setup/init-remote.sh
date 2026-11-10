#!/bin/bash

# run this on remote machine
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
echo 'export PATH=$PATH:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin' >> ~/.bashrc

chmod 600 ~/.ssh/github
chmod 600 ~/.ssh/github.pub

NAME="$1"
EMAIL="$2"

if [ -z "$NAME" ] || [ -z "$EMAIL" ]; then
  echo "Usage: $0 \"Full Name\" email@example.com"
  exit 1
fi

git config --global user.name "$NAME"
git config --global user.email "$EMAIL"
eval "$(ssh-agent -s)"
ssh-add ~/.ssh/github
ssh -T git@github.com

sudo chmod 666 /dev/kvm

# dependencies
sudo apt update
sudo apt install -y software-properties-common
sudo add-apt-repository -y ppa:deadsnakes/ppa
sudo apt update
sudo apt install -y build-essential git gh python3 python3.12 python3.12-venv python3.12-dev cmake libgtest-dev \
    libncurses-dev bison flex libssl-dev libelf-dev dwarves bc \
    cpio kmod initramfs-tools zstd meson xorriso bear sshpass

# code
mkdir -p ~/code
cd ~/code
git clone git@github.com:XenaScoggan/advos_final.git
cp ~/code/advos_final/setup/config ~/.ssh/config

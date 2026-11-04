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
    cpio kmod initramfs-tools zstd meson xorriso bear

# code
mkdir -p ~/code
cd ~/code
git clone git@github.com:bookpanda/cloudlab-lab-prep.git

cp ~/code/cloudlab-lab-prep/setup/config ~/.ssh/config

# courses
git clone git@github.com:bookpanda/advanced-os.git
git clone git@github.com:bookpanda/advanced-os-labs.git

# vscode extensions
# Add code command to PATH (needed for non-interactive scripts)
# In non-interactive scripts, .bashrc isn't sourced, so code may not be in PATH
if ! command -v code >/dev/null 2>&1; then
    # Try to find code in cursor-server directory
    CODE_DIR=$(find ~/.cursor-server -type d -name "remote-cli" 2>/dev/null | head -1)
    if [ -n "$CODE_DIR" ] && [ -f "$CODE_DIR/code" ]; then
        export PATH="$CODE_DIR:$PATH"
    fi
fi

code --install-extension anysphere.cpptools
code --install-extension anysphere.cursorpyright
code --install-extension llvm-vs-code-extensions.vscode-clangd
code --install-extension mesonbuild.mesonbuild